#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Router model-duplication + session-affinity acceptance tests.

Acceptance gate for the LLAMA_ARG_MODEL_DUPE_* config surface and the
placement/eviction/ownership behaviors (spec scenarios S2-S26).

Config is injected via the LLAMA_ARG_MODEL_DUPE_* env vars (registered by the arg.cpp
handoff block), so no utils.py change is needed.

Determinism: LLAMA_SERVER_DEBUG_FAKE_TIMING=1 is set in ServerProcess.start() (2 s fake
model load, 2 s request hold while req_count is held). All scenarios below are CPU-only
except the per-replica device assignment case, which is gated on 4 visible ROCm devices.
"""

import glob
import json
import os
import re
import signal
import sys
import threading
import time

import pytest
import requests

from utils import *

MODEL_A = "ggml-org-dev/tinygemma3-GGUF:Q8_0"
MODEL_B = "ggml-org-dev/test-model-stories260K:F32"

HEADER = "X-Conversation-Id"

DUPE_ENV = {
    "max":               "LLAMA_ARG_MODEL_DUPE_MAX",
    "device":            "LLAMA_ARG_MODEL_DUPE_DEVICE",
    "min":               "LLAMA_ARG_MODEL_DUPE_MIN",
    "affinity":          "LLAMA_ARG_MODEL_DUPE_AFFINITY",
    "eviction":          "LLAMA_ARG_MODEL_DUPE_EVICTION",
    "queue_timeout":     "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT",
    "session_header":    "LLAMA_ARG_MODEL_DUPE_SESSION_HEADER",
    "affinity_ttl":      "LLAMA_ARG_MODEL_DUPE_AFFINITY_TTL",
    "sleep_idle_seconds": "LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS",
    "cpu_range":         "LLAMA_ARG_MODEL_DUPE_CPU_RANGE",
    "cpu_range_batch":   "LLAMA_ARG_MODEL_DUPE_CPU_RANGE_BATCH",
}


def _router(monkeypatch, tmp_path, models_max=4, **dupe):
    server = ServerPreset.router()
    server.models_max = models_max
    server.server_metrics = True
    server.log_path = str(tmp_path / "router.log")
    for key, value in dupe.items():
        monkeypatch.setenv(DUPE_ENV[key], str(value))
    return server


def _chat(server, model=MODEL_A, conv=None, max_tokens=4):
    headers = {HEADER: conv} if conv is not None else None
    return server.make_request("POST", "/v1/chat/completions", data={
        "model": model,
        "messages": [{"role": "user", "content": "hi"}],
        "max_tokens": max_tokens,
    }, headers=headers, timeout=120)


def _tokenize(server, model=MODEL_A, conv=None, timeout=DEFAULT_REQUEST_TIMEOUT):
    # FAKE_TIMING holds req_count for ~2 s, this is the "busy replica" primitive
    headers = {HEADER: conv} if conv is not None else None
    return server.make_request("POST", "/tokenize", data={
        "model": model, "content": "hello world",
    }, headers=headers, timeout=timeout)


class _Bg:
    """runs one request in a thread, keeps its result, error and finish time (test_router.py pattern)"""

    def __init__(self, fn):
        self.result = None
        self.error: Exception | None = None
        self.done_at: float = 0.0
        self._thread = threading.Thread(target=self._run, args=(fn,), daemon=True)

    def _run(self, fn):
        try:
            self.result = fn()
        except Exception as e:
            self.error = e
        self.done_at = time.time()

    def start(self):
        self._thread.start()
        return self

    def join(self, timeout: int = 90):
        self._thread.join(timeout)
        assert not self._thread.is_alive(), "background request did not finish in time"
        return self

    def assert_ok(self, what: str):
        assert self.error is None, f"{what} raised {self.error!r}"
        assert self.result is not None and self.result.status_code == 200, \
            f"{what} failed: {self.result.status_code if self.result else None}"


def _metrics(server) -> str:
    res = server.make_request("GET", "/metrics")
    assert res.status_code == 200
    assert isinstance(res.body, str)
    return res.body


def _metric_sum(text: str, name: str) -> float:
    # sums all labeled and unlabeled series of one metric, ignores help/type comments
    prefix = f"llamacpp:{name}"
    total = 0.0
    found = False
    for ln in text.splitlines():
        if ln.startswith(prefix):
            found = True
            total += float(ln.rsplit(" ", 1)[1])
    assert found, f"{name} not present in metrics"
    return total


def _metric_series(text: str, name: str) -> list[str]:
    prefix = f"llamacpp:{name}"
    return [ln for ln in text.splitlines() if ln.startswith(prefix)]


def _status(server, model_id: str) -> str:
    res = server.make_request("GET", "/models")
    assert res.status_code == 200
    for item in res.body.get("data", []):
        if item.get("id") == model_id:
            return item["status"]["value"]
    raise AssertionError(f"model {model_id} not in /models")


def _wait_until(fn, timeout: float = 30.0, interval: float = 0.2):
    deadline = time.time() + timeout
    while time.time() < deadline:
        val = fn()
        if val:
            return val
        time.sleep(interval)
    return fn()


def _log(server) -> str:
    with open(server.log_path) as f:
        return f.read()


def _child_pids(parent_pid: int) -> list[int]:
    # direct children of the router process, via /proc (linux only)
    pids = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat") as f:
                data = f.read()
            ppid = int(data[data.rindex(")") + 2:].split()[1])
        except (OSError, ValueError, IndexError):
            continue
        if ppid == parent_pid:
            pids.append(int(entry))
    return pids


def _rocm_device_count() -> int:
    n = 0
    for path in glob.glob("/sys/class/drm/card*/device/vendor"):
        try:
            with open(path) as f:
                if f.read().strip() == "0x1002":
                    n += 1
        except OSError:
            pass
    return n


requires_4_rocm = pytest.mark.skipif(
    _rocm_device_count() < 4,
    reason="per-replica device assignment needs 4 ROCm devices",
)


# S13/S12/S5: four sessions with distinct headers land on four distinct replicas,
# second round is all affinity hits, no replica ids leak into the public surface

def test_four_sessions_land_on_four_replicas(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 4\n")
    server.start()

    convs = [f"conv-{i}" for i in range(4)]
    for conv in convs:
        assert _chat(server, conv=conv).status_code == 200

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_spawned_total") == 4
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 4
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 0

    for conv in convs:
        assert _chat(server, conv=conv).status_code == 200

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 4
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 4

    res = server.make_request("GET", "/models")
    assert res.status_code == 200
    assert "#" not in json.dumps(res.body), "internal replica key leaked into /models"


# S12/S20: ownership survives idle turns and a router-forced sleep; the wake hits the owner

def test_ownership_persists_across_turns_and_forced_sleep(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2, sleep_idle_seconds=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    assert _chat(server, conv="turns").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1

    slept = _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_sleep_forced_total") >= 1)
    assert slept, "router did not force the idle replica to sleep"

    assert _chat(server, conv="turns").status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 1
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# S7/S14 + spec section 6 ownership handoff: the fifth session takes over the LRU
# idle replica through an ownership swap, the weights stay loaded and no process is
# evicted; the store hook records the handoff metadata child-side.

def test_fifth_session_takes_over_lru_idle_owner(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 4\n")
    server.start()

    for i in range(4):
        assert _chat(server, conv=f"c{i}").status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_spawned_total") == 4
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0

    assert _chat(server, conv="c4").status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_ownership_swap_total") == 1
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_replica_spawned_total") == 4
    assert _log(server).count("ownership swap model=") == 1

    # the handed-out session re-places on its next turn instead of failing
    assert _chat(server, conv="c0").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_ownership_swap_total") == 2


# S15/S26 queueing: with every replica busy a new session queues and nothing busy is evicted

def test_queue_when_all_active(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    b0 = _Bg(lambda: _tokenize(server, conv="a")).start()
    time.sleep(0.5)
    b1 = _Bg(lambda: _tokenize(server, conv="b")).start()
    time.sleep(0.5)

    queued = _Bg(lambda: _tokenize(server, conv="c")).start()
    time.sleep(0.5)
    assert queued.done_at == 0.0, "queued request did not wait for a free slot"

    b0.join()
    b1.join()
    queued.join()
    b0.assert_ok("session a")
    b1.assert_ok("session b")
    queued.assert_ok("queued session c")

    metrics = _metrics(server)
    # c reused a freed slot: no busy replica was evicted, no extra replica was spawned
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_replica_spawned_total") == 2


# D1: the last-resort eviction of place_replica must not victimize an unrelated model:
# with every A replica busy the idle B replica is the global LRU candidate, but its
# eviction cannot resolve the A requester's admission, so the requester queues and B survives

def test_last_resort_eviction_spares_unrelated_model(monkeypatch, tmp_path):
    # models_max leaves global slot headroom: the eviction under test is the place_replica
    # last-resort fallback, not the queue's global slot accounting
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 2\n\n[{MODEL_B}]\nmodel-dupe-max = 1\n")
    server.start()

    # B holds one idle replica before A gets busy, it is the only evictable candidate
    assert _chat(server, model=MODEL_B, conv="b0").status_code == 200

    # FAKE_TIMING holds req_count for ~2 s: both A replicas are busy
    b0 = _Bg(lambda: _tokenize(server, conv="a0")).start()
    time.sleep(0.5)
    b1 = _Bg(lambda: _tokenize(server, conv="a1")).start()
    time.sleep(0.5)

    queued = _Bg(lambda: _tokenize(server, conv="a2")).start()
    time.sleep(0.5)
    assert queued.done_at == 0.0, "queued request did not wait for a free slot"

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0, \
        "unrelated model replica was evicted for a queued requester"

    b0.join()
    b1.join()
    queued.join()
    queued.assert_ok("queued session a2")

    # B still serves after the queue drained
    assert _chat(server, model=MODEL_B, conv="b1").status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_replica_spawned_total") == 3


# D2: a pool request (no session header, rid=-1) that reserves replica X must return X:
# the tail re-pick must not hand back another replica while X holds the reservation,
# or X's req_count is orphaned and excludes X from placement forever

def test_pool_request_reservation_lands_on_returned_replica(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    # s1 (rep0) and b (rep1) load serially, each request holds ~2 s (FAKE_TIMING)
    s1 = _Bg(lambda: _chat(server, conv="s")).start()
    time.sleep(0.5)
    b = _Bg(lambda: _chat(server, model=MODEL_A, conv="b")).start()
    time.sleep(1.6)  # rep0 ready and busy by now, rep1 still loading

    # three waiters queue while rep0 is busy: s2 rejoins s on rep0 (affinity hit,
    # explicit rid), w1/w2 are headerless (legacy, rid=-1)
    s2 = _Bg(lambda: _chat(server, conv="s")).start()
    time.sleep(0.2)
    w1 = _Bg(lambda: _tokenize(server)).start()
    time.sleep(0.2)
    w2 = _Bg(lambda: _tokenize(server)).start()

    # the waiters chain on rep0; b completes inside the second holder's window, so
    # the third waiter reserves rep1 while rep0 is held: the tail re-pick must return
    # the reserved replica, not the busy-fallback one
    for t in (s2, w1, w2, b):
        t.join()
    s2.assert_ok("session rejoin")
    w1.assert_ok("pool request 1")
    w2.assert_ok("pool request 2")
    b.assert_ok("session b")
    time.sleep(1.0)  # let the cleanup threads settle

    def gauge_total() -> float:
        return sum(float(ln.rsplit(" ", 1)[1])
                for ln in _metric_series(_metrics(server), "router_replica_req_count"))

    assert gauge_total() == 0.0, "a req_count reservation was orphaned on a replica"


# S15: the same session firing concurrently queues locally on its owner, no rebalance

def test_same_session_concurrent_requests_keep_ownership(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    first = _Bg(lambda: _tokenize(server, conv="same")).start()
    assert _wait_until(lambda: _status(server, MODEL_A) == "loaded"), "owner replica never loaded"

    second = _Bg(lambda: _tokenize(server, conv="same")).start()
    time.sleep(0.5)
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1, \
        "second same-session request rebalanced to a new replica"

    first.join()
    second.join()
    first.assert_ok("first same-session request")
    second.assert_ok("second same-session request")

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 1
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# S16: a socket drop without DELETE keeps ownership

def test_socket_drop_keeps_ownership(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    conv = "drop-me"
    resp = requests.post(server.make_url("/v1/chat/completions"),
        headers={HEADER: conv}, stream=True, timeout=120,
        json={"model": MODEL_A, "messages": [{"role": "user", "content": "hi"}],
              "max_tokens": 64, "stream": True})
    assert resp.status_code == 200
    got = 0
    for line in resp.iter_lines():
        if line:
            got += 1
            if got >= 2:
                break
    resp.close()  # socket drop, no DELETE
    time.sleep(1.0)

    assert _chat(server, conv=conv).status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# S17: DELETE /v1/stream releases ownership; the next turn re-places on the freed replica

def test_delete_releases_ownership(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    conv = "released"
    assert _chat(server, conv=conv).status_code == 200
    res = server.make_request("DELETE", f"/v1/stream?conv_id={conv}")
    assert res.status_code == 204

    assert _chat(server, conv=conv).status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 2
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 0
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# Cancel-while-queued keeps ownership (spec 4.3: a socket drop with no DELETE leaves the
# tracker entry intact; the queued request is still forwarded once a slot frees, so the
# child does hold the session). Cancel-during-stream keeps it too, same reasoning.

def test_cancel_while_queued_keeps_ownership(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.start()

    busy = _Bg(lambda: _tokenize(server, conv="owner")).start()
    time.sleep(0.5)

    with pytest.raises(requests.exceptions.RequestException):
        _tokenize(server, conv="queued", timeout=1)  # client gives up while queued

    busy.join()
    busy.assert_ok("busy request")

    assert _chat(server, conv="queued").status_code == 200
    metrics = _metrics(server)
    # misses: the busy "owner" request and the queued request; the final chat is a hit
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 2
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# S10/S19: a child crash invalidates only its own ownership; the entry survives and the
# dead session re-places on the next request (restore path with the default no-op store)

@pytest.mark.skipif(sys.platform != "linux", reason="needs /proc child scan")
def test_child_crash_invalidates_ownership_and_replaces(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    assert _chat(server, conv="crash-a").status_code == 200
    assert _chat(server, conv="crash-b").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 2

    pids = _child_pids(server.process.pid)
    assert len(pids) == 2, f"expected 2 child processes, got {pids}"
    os.kill(pids[0], signal.SIGKILL)

    # the dead replica's session re-places on its next turn; poll with traffic until it does
    re_placed = _wait_until(lambda: (
        _chat(server, conv="crash-a").status_code == 200 and
        _chat(server, conv="crash-b").status_code == 200 and
        _metric_sum(_metrics(server), "router_session_affinity_misses_total") >= 3),
        timeout=60)
    assert re_placed, "crashed session did not re-place"

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_misses_total") >= 3
    assert _metric_sum(metrics, "router_replica_spawned_total") == 3

    # the public model entry survived the crash
    assert _status(server, MODEL_A) == "loaded"

    # every reservation released exactly once across the crash + re-place: gauge at baseline
    _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_req_count") == 0, timeout=30)
    assert _metric_sum(_metrics(server), "router_replica_req_count") == 0


# S2: replicas count as N against --models-max; a second model queues while both are busy

def test_models_max_counts_replicas(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    b0 = _Bg(lambda: _tokenize(server, conv="a")).start()
    time.sleep(0.5)
    b1 = _Bg(lambda: _tokenize(server, conv="b")).start()
    time.sleep(0.5)

    other = _Bg(lambda: _tokenize(server, model=MODEL_B)).start()
    time.sleep(0.5)
    assert other.done_at == 0.0, "second model did not queue behind two loaded replicas"

    b0.join()
    b1.join()
    other.join()
    b0.assert_ok("replica a")
    b1.assert_ok("replica b")
    other.assert_ok("model b")

    # the queued model got its slot by giving up one idle replica
    assert _metric_sum(_metrics(server), "router_replica_evicted_total") == 1
    assert _status(server, MODEL_B) == "loaded"


# S4: malformed per-model device pools are rejected at registration

@pytest.mark.parametrize("devices", ["ROCm0,ROCm0", "NoSuchDevice0"])
def test_startup_rejects_bad_device_lists(monkeypatch, tmp_path, devices):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "bad.ini",
        f"[{MODEL_B}]\nmodel-dupe-device = {devices}\n")
    with pytest.raises(RuntimeError):  # rejected while the model list is registered
        server.start(timeout_seconds=30)


# S22: a long untrusted header value is hashed and length-limited; the raw never hits the log

def test_long_header_is_hashed_and_not_logged(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    # 4096: above the 256-byte key truncation, below the 8192-byte per-line header
    # limit of the HTTP layer (CPPHTTPLIB_HEADER_MAX_LENGTH), which rejects longer ones
    raw = "x" * 4096
    assert _chat(server, conv=raw).status_code == 200
    assert raw[:64] not in _log(server), "raw session header leaked into the router log"

    # the key is stable: the same header again is an affinity hit
    assert _chat(server, conv=raw).status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# S26: a queued request fails with 503 after --model-dupe-queue-timeout instead of hanging

def test_queue_timeout_returns_503(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1, queue_timeout=2)
    server.start()

    busy = _Bg(lambda: _tokenize(server, conv="owner")).start()
    time.sleep(0.5)

    res = _tokenize(server, timeout=30)
    assert res.status_code == 503

    busy.join()
    busy.assert_ok("busy request")


# the ini key must take effect per model, like its dupe siblings; pre-fix it is
# silently dropped and the queued request waits for the busy replica instead

def test_queue_timeout_ini_takes_effect(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 1\nmodel-dupe-queue-timeout = 1\n")
    server.start()

    busy = _Bg(lambda: _tokenize(server, conv="owner")).start()
    time.sleep(0.5)

    res = _tokenize(server, timeout=30)
    assert res.status_code == 503
    assert "timeout=1" in _log(server), "the effective queue timeout is not observable"

    busy.join()
    busy.assert_ok("busy request")


def test_queue_timeout_ini_overrides_global(monkeypatch, tmp_path):
    # the per-model ini value wins over the router-global env default
    server = _router(monkeypatch, tmp_path, models_max=1, max=1, queue_timeout=100)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 1\nmodel-dupe-queue-timeout = 1\n")
    server.start()

    busy = _Bg(lambda: _tokenize(server, conv="owner")).start()
    time.sleep(0.5)

    res = _tokenize(server, timeout=30)
    assert res.status_code == 503

    busy.join()
    busy.assert_ok("busy request")


def test_queue_timeout_ini_global_section_cascades(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[*]\nmodel-dupe-queue-timeout = 1\n\n[{MODEL_A}]\nmodel-dupe-max = 1\n")
    server.start()

    busy = _Bg(lambda: _tokenize(server, conv="owner")).start()
    time.sleep(0.5)

    res = _tokenize(server, timeout=30)
    assert res.status_code == 503

    busy.join()
    busy.assert_ok("busy request")


# router-side dupe keys in a model section are ignored: warn instead of silence
def test_router_side_dupe_key_in_model_section_warns(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 1\nmodel-dupe-min = 2\n")
    server.start()

    assert "router-side" in _log(server), "a silently-dropped router-side dupe key went unreported"


# S23: an expired affinity entry re-places the session on its next turn

def test_affinity_ttl_replaces_stale_binding(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2, affinity_ttl=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    assert _chat(server, conv="ttl").status_code == 200
    time.sleep(2.5)
    assert _chat(server, conv="ttl").status_code == 200

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 2
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1


# S24/S25: router metrics surface and the placement log line format

def test_metrics_and_placement_log_format(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    assert _chat(server, conv="fmt").status_code == 200

    log = _log(server)
    m = re.search(
        r"Session \[([0-9a-f]{16})\] -> Model \[[^\]]*\] -> Replica \[\d+\] "
        r"-> Device \[[^\]]*\] at \[\d+\]",
        log)
    assert m, "placement log line not found in router log"

    metrics = _metrics(server)
    for name in (
        "router_session_affinity_hits_total",
        "router_session_affinity_misses_total",
        "router_replica_spawned_total",
        "router_replica_evicted_total",
        "router_replica_sleep_forced_total",
        "router_replica_req_count",
        "router_replica_last_used_ms",
        "router_replica_state",
    ):
        assert f"llamacpp:{name}" in metrics, f"{name} missing from /metrics"


# S3 (multi-GPU): pool replicas pick distinct pool devices at load time

@requires_4_rocm
def test_per_replica_device_assignment(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "pool.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 4\nmodel-dupe-device = ROCm0,ROCm1,ROCm2,ROCm3\n")
    server.start()

    for i in range(4):
        assert _chat(server, conv=f"dev-{i}").status_code == 200

    log = _log(server)
    pool = {"ROCm0", "ROCm1", "ROCm2", "ROCm3"}
    devices = set()
    for i in range(1, 4):  # replica 0 keeps the model device, pool replicas pick from the pool
        m = re.search(rf"spawn_config model=\S+ replica={i} role=instance args_device=(\S+)", log)
        assert m and m.group(1) in pool, f"replica {i} did not pick a pool device: {m.group(1) if m else None}"
        devices.add(m.group(1))
    assert len(devices) == 3, f"expected 3 distinct pool devices, got {devices}"


def test_props_expose_dupe_config(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2, min=0)
    server.start()

    res = server.make_request("GET", "/props")
    assert res.status_code == 200
    props = res.body if isinstance(res.body, dict) else json.loads(res.body)
    assert "model_dupe_max" not in props  # no longer a router-global enabler
    assert props["model_dupe_min"] == 0


def test_metrics_model_param_appends_child_metrics(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.start()

    assert _chat(server, conv="child-metrics").status_code == 200

    res = server.make_request("GET", f"/metrics?model={MODEL_A}")
    assert res.status_code == 200
    body = res.body
    assert "llamacpp:router_session_affinity_misses_total" in body
    assert "prompt_cache_disk_" in body


def _write_preset(tmp_path, name, body) -> str:
    path = tmp_path / name
    path.write_text(body)
    return str(path)


# A startup model's additional replicas pick a pool device at load time

def test_startup_model_pool_placement(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "startup.ini",
        f"[{MODEL_B}]\nload-on-startup = 1\nmodel-dupe-max = 2\nmodel-dupe-device = CPU\n")
    server.start()

    assert _chat(server, model=MODEL_B, conv="pool-a").status_code == 200
    assert _chat(server, model=MODEL_B, conv="pool-b").status_code == 200

    spawned = _wait_until(lambda: re.search(
        rf"spawn_config model={re.escape(MODEL_B)} replica=1 role=instance args_device=CPU\b",
        _log(server)))
    assert spawned, "startup model replica was not spawned on the pool device"


# Per-model INI keys override the router-global defaults; the keys never reach the children

def test_per_model_dupe_overrides(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "per-model.ini",
        f"[{MODEL_B}]\nmodel-dupe-max = 2\nmodel-dupe-sleep-idle-seconds = 1\n")
    server.start()

    b0 = _Bg(lambda: _tokenize(server, model=MODEL_B, conv="pm-a")).start()
    time.sleep(0.5)
    b1 = _Bg(lambda: _tokenize(server, model=MODEL_B, conv="pm-b")).start()
    b0.join()
    b1.join()
    b0.assert_ok("replica a")
    b1.assert_ok("replica b")

    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 2, \
        "per-model dupe-max did not size the replicas"

    slept = _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_sleep_forced_total") >= 1)
    assert slept, "per-model sleep-idle-seconds override did not sleep the idle replica"

    assert not re.search(r"^\s+--model-dupe", _log(server), re.M), \
        "per-model dupe keys leaked into the child args"


# A pool smaller than the configured replicas reports the attainable total, never rejects

def test_pool_capacity_shortfall_warns(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=3)
    server.models_preset = _write_preset(tmp_path, "short.ini",
        f"[{MODEL_B}]\nmodel-dupe-max = 3\nmodel-dupe-device = CPU\n")
    server.start()
    assert re.search(r"the attainable total is 2", _log(server))


# The pool replica renders its assigned device into the child args, the measure
# child renders the model's real config without a device override

def test_duplicate_child_args_carry_designated_device(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2)
    server.models_preset = _write_preset(tmp_path, "device.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 2\nmodel-dupe-device = CPU\n")
    server.start()

    assert _chat(server, model=MODEL_A, conv="first").status_code == 200
    assert _chat(server, model=MODEL_A, conv="second").status_code == 200

    log = _log(server)
    assert re.search(rf"spawn_config model={re.escape(MODEL_A)} replica=1 role=instance args_device=CPU\b", log), \
        "pool replica did not receive the assigned device"
    assert not re.search(rf"spawn_config model={re.escape(MODEL_A)} replica=measure role=measure args_device=\S", log), \
        "measure child must render the model's real config without a device override"


# Ownership swap: a second session hands over a loaded replica without a reload,
# the outgoing session re-places on its next turn

@pytest.mark.skipif(sys.platform != "linux", reason="needs /proc child scan")
def test_ownership_swap_without_reload(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.start()

    assert _chat(server, conv="swap-a").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1
    pids_before = set(_child_pids(server.process.pid))
    assert len(pids_before) == 1

    assert _chat(server, conv="swap-b").status_code == 200

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_ownership_swap_total") == 1
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1, "swap spawned a new child"
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert set(_child_pids(server.process.pid)) == pids_before, "swap reloaded the child process"
    assert "ownership swap model=" in _log(server)

    # the handed-out session re-places on its next turn: its tracker entry was released
    assert _chat(server, conv="swap-a").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_ownership_swap_total") == 2


# A rejoining session that wakes a slept replica sees its persisted state record

def test_sleep_wake_surfaces_restore_record(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1, sleep_idle_seconds=1)
    server.start()

    assert _chat(server, conv="wake").status_code == 200
    slept = _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_sleep_forced_total") >= 1)
    assert slept, "replica was not put to sleep"

    assert _chat(server, conv="wake").status_code == 200
    assert _metric_sum(_metrics(server), "router_session_restore_total") >= 1, \
        "the rejoining session did not surface its persisted state record"


# S3 follow-up: pool replicas take pool devices, first fit in order

@requires_4_rocm
def test_pool_replicas_use_first_fit_device(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "pool.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 2\nmodel-dupe-device = ROCm0,ROCm1\n")
    server.start()

    for conv in ["pos-a", "pos-b"]:
        assert _chat(server, model=MODEL_A, conv=conv).status_code == 200

    log = _log(server)
    assert re.search(r"spawn_config model=\S+ replica=1 role=instance args_device=ROCm0\b", log)


#
# Source-level checks for the pool-exhaustion / draft-placement remediation.
# They assert the C++ source carries the required semantics, no router is run.

_SERVER_DIR = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC_MODELS = os.path.join(_SERVER_DIR, "server-models.cpp")
SRC_SCHED  = os.path.join(_SERVER_DIR, "server-models-sched.cpp")


def _src(path):
    with open(path) as f:
        return f.read()


def test_proxy_post_logs_session_header_presence_only():
    # FIX 1: presence flag only, the header value must never reach the log
    lines = _src(SRC_MODELS).splitlines()
    i = next(i for i, ln in enumerate(lines) if "present=%s" in ln)
    stmt = "\n".join(lines[i:i + 3])  # the SRV_DBG spans a format line and its args line
    assert "conv_id.empty()" in stmt
    assert "conv_id.c_str()" not in stmt
    assert "conv_id.data()" not in stmt


def test_pool_exhaustion_evicts_pool_device_victims_above_floor():
    # FIX 2: victims hold one of the restricted devices and stay above the warm floor,
    # one retry, throw stays. the restriction serves the pool exhaustion and the
    # deficit-device eviction of make_room, both go through pick_victim_devices
    sched = _src(SRC_SCHED)
    fn = sched[sched.index("server_models_sched::pick_victim_devices"):]
    fn = fn[:fn.index("\n}\n")]
    assert "effective_dupe_min" in fn
    assert "n_running <= dupe_min" in fn
    assert "devices.begin()" in fn and "devices.end()" in fn
    assert "rep.is_running()" in fn  # only running holders can free a device
    models = _src(SRC_MODELS)
    assert "sched->pick_victim_devices(lk, inst.meta.dupe_devices)" in models
    assert "attempt > 0" in models
    assert "pick_victim_devices(lk, deficit_devices)" in sched  # P0-2: device-specific deficits


def test_rendered_pool_replica_draft_device_follows_target():
    # P1-4: the draft arg has no env, it is matched by any of its accepted aliases and
    # rendered onto the assigned target device, only for a designated replica: replica 0
    # keeps its configured placement. the diagnostic matches the rendered aliases too
    src = _src(SRC_MODELS)
    seg = src[src.index("is_draft_dev"):][:800]
    assert '"--spec-draft-device"' in seg
    assert "val = device" in seg
    assert "own_only" not in seg  # the old own_device-only erase is replaced
    assert src.index("val = device") > src.index("if (!device.empty())")
    assert '"--spec-draft-device", "-devd", "--device-draft"' in src


def test_failed_spawn_resets_loading_status():
    # FIX 4: both post-LOADING throw sites reset the status and wake waiters
    lines = _src(SRC_MODELS).splitlines()
    n = sum(1 for i in range(len(lines) - 1)
            if "SERVER_MODEL_STATUS_UNLOADED;" in lines[i] and "cv.notify_all();" in lines[i + 1])
    # port failure, update_args failure, spawn failure
    assert n == 3, f"expected 3 LOADING resets, found {n}"


def test_fallback_selection_skips_unprobeable_devices():
    # FIX 5: the memory-ignoring fallback keeps unprobeable devices out of the selection
    models = _src(SRC_MODELS)
    sched = _src(SRC_SCHED)
    assert "sched->device_measurable(dev)" in models
    seg = sched[sched.index("server_models_sched::device_measurable"):]
    seg = seg[:seg.index("\n}\n")]
    assert "device_memory.count(device)" in seg
    assert "probe_available(device)" in seg


SRC_QUEUE_H  = os.path.join(_SERVER_DIR, "server-queue.h")
SRC_QUEUE_CPP = os.path.join(_SERVER_DIR, "server-queue.cpp")
SRC_CONTEXT  = os.path.join(_SERVER_DIR, "server-context.cpp")
SRC_COMMON_H = os.path.join(_SERVER_DIR, "server-common.h")
SRC_TASK     = os.path.join(_SERVER_DIR, "server-task.cpp")


def test_slot_reset_is_timestamp_guarded():
    # F-4: the reset request stamps a local time, the callback skips slots touched after it
    queue_h = _src(SRC_QUEUE_H)
    fn = queue_h[queue_h.index("void request_slot_reset()"):]
    fn = fn[:fn.index("\n    }")]
    assert "req_slot_reset      = true;" in fn
    assert "t_slot_reset_req_us = ggml_time_us();" in fn
    assert "callback_slot_reset(t_slot_reset_req_us);" in _src(SRC_QUEUE_CPP)
    ctx = _src(SRC_CONTEXT)
    seg = ctx[ctx.index("on_slot_reset"):]
    seg = seg[:seg.index("metrics.init();")]
    assert "(int64_t t_reset_us)" in seg
    assert "slot.t_last_used >= t_reset_us" in seg


def test_conflicting_cache_dir_limits_rejected():
    # F-7: a second model with a different positive limit for the same dir fails registration
    models = _src(SRC_MODELS)
    seg = models[models.index("const auto cache = cache_dir_budget"):]
    assert "throw std::runtime_error(string_format(" in seg
    assert "conflicting size limits" in seg
    assert "SRV_WRN(\"models '%s' and '%s' share the disk cache dir" not in models


def test_unbind_owner_guards_unplaced_session():
    # a queued session that times out reaches timeout cleanup with replica_id -1:
    # unbind_owner must bounds-check like release_reserved, before any indexing
    models = _src(SRC_MODELS)
    fn = models[models.index("void server_models::unbind_owner"):]
    fn = fn[:fn.index("\n}\n")]
    guard = fn.index("replica_id >= 0")
    size = fn.index("replica_id < (int) it->second.replicas.size()")
    first_index = fn.index("replicas[replica_id]")
    assert guard < first_index and size < first_index


def test_graph_reuse_metric_counter():
    # D6: the counter is declared, accumulated from llama_perf_context and rendered
    assert "uint64_t n_graph_reused = 0;" in _src(SRC_COMMON_H)
    ctx = _src(SRC_CONTEXT)
    seg = ctx[ctx.index("void metrics_post_decode"):][:400]
    assert "metrics.n_graph_reused = " in seg
    assert "llama_perf_context(ctx_tgt).n_reused" in seg
    task = _src(SRC_TASK)
    seg = task[task.index('"n_graph_reused_total"'):]
    seg = seg[:seg.index("}, {")]
    assert "metrics.n_graph_reused" in seg


# O1 reservation race: deterministic reproduce-first. the admission seam runs a competing
# placement in the bind->handoff window. the freshly bound replica carries a reservation, so
# it stays off the ownership-swap list and the request is admitted. pre-fix the reservation
# is released at bind, the competing placement steals the replica, and the request is rejected.

def test_fresh_bind_not_reclaimable_during_handoff(monkeypatch, tmp_path):
    monkeypatch.setenv("LLAMA_SERVER_DEBUG_ADMISSION_SEAM", "seam-competing-session")
    server = _router(monkeypatch, tmp_path, models_max=1, max=1, min=1)
    server.start()

    # session A warms and owns the single replica, then goes idle (req_count back to 0)
    assert _chat(server, conv="owner-a").status_code == 200
    _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_req_count") == 0, timeout=30)

    # session B swaps A's idle replica; the seam probes the window while B holds its reservation
    res = _chat(server, conv="fresh-b")
    assert res.status_code == 200, \
        f"freshly bound replica reclaimed during handoff: {res.status_code} {res.body}"

    # B's reservation and the seam's competing probe both released: gauge back at baseline
    assert _metric_sum(_metrics(server), "router_replica_req_count") == 0


# O1 exactly-once release under load: repeated high-concurrency arrival churn leaves the
# reservation gauge at baseline, so every request released its reservation exactly once.

def test_arrival_churn_keeps_req_count_at_baseline(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=3, max=3)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 3\n")
    server.start()

    threads = [_Bg(lambda i=i: _chat(server, conv=f"churn-{i % 5}")).start() for i in range(24)]
    for th in threads:
        th.join(timeout=180)

    _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_req_count") == 0, timeout=30)
    assert _metric_sum(_metrics(server), "router_replica_req_count") == 0


# O1 case 6: an explicit client cancel (DELETE /v1/stream ticket kill) lands in the
# bind->handoff window while the reservation is held. the request surfaces the stop-cause
# status (not a reclaim/supersede) and the reservation is released exactly once.

def test_cancel_during_handoff_releases_reservation(monkeypatch, tmp_path):
    monkeypatch.setenv("LLAMA_SERVER_DEBUG_ADMISSION_CANCEL", "1")
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.start()

    res = _chat(server, conv="cancelled-session")
    assert res.status_code == 400, f"expected stop-cause 400, got {res.status_code}"
    assert "cancelled by a stop" in json.dumps(res.body), f"wrong message: {res.body}"

    _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_req_count") == 0, timeout=30)
    assert _metric_sum(_metrics(server), "router_replica_req_count") == 0


# O1 case 7: a connection failure at the proxy handoff. the reservation is released exactly
# once via proxy cleanup (gauge baseline) and no leak/misrouted state is left.

def test_proxy_failure_releases_reservation(monkeypatch, tmp_path):
    monkeypatch.setenv("LLAMA_SERVER_DEBUG_ADMISSION_PROXY_FAIL", "1")
    server = _router(monkeypatch, tmp_path, models_max=1, max=1)
    server.start()

    res = _chat(server, conv="proxy-fail-session")
    assert res.status_code != 200, "expected the proxy connection to fail"

    _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_req_count") == 0, timeout=30)
    assert _metric_sum(_metrics(server), "router_replica_req_count") == 0
