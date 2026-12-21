#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Session-affinity concentration and queue-demand accounting tests.

Pins the owner-confirmed expectation that affinity concentrates requests on a
replica BY DESIGN, and that the accounting fixes in 60448863a6 / 0a5a404d30 hold:
a landed queue entry is satisfied demand, a pool request is assigned the replica
its load actually placed, and an unplaced load does not consume the queue timeout.

Config is injected via the LLAMA_ARG_MODEL_DUPE_* env vars, as in test_router_dupe.py.
Determinism: LLAMA_SERVER_DEBUG_FAKE_TIMING=1 is set in ServerProcess.start() (2 s fake
model load, 2 s request hold while req_count is held). Every case below is CPU-only and
asserts on scheduler/accounting seams only; no device placement is required.
"""

import json
import re
import threading
import time

from utils import *

MODEL_A = "ggml-org-dev/tinygemma3-GGUF:Q8_0"
MODEL_B = "ggml-org-dev/test-model-stories260K:F32"

HEADER = "X-Conversation-Id"

DUPE_ENV = {
    "max":           "LLAMA_ARG_MODEL_DUPE_MAX",
    "queue_timeout": "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT",
}

SERVED_RE = re.compile(r"served model=(\S+) replica=(-?\d+) reserved=(-?\d+)")


def _router(monkeypatch, tmp_path, models_max=4, **dupe):
    server = ServerPreset.router()
    server.models_max = models_max
    server.server_metrics = True
    server.log_path = str(tmp_path / "router.log")
    for key, value in dupe.items():
        monkeypatch.setenv(DUPE_ENV[key], str(value))
    return server


def _write_preset(tmp_path, name, body) -> str:
    path = tmp_path / name
    path.write_text(body)
    return str(path)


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
    """runs one request in a thread, keeps its result, error and finish time"""

    def __init__(self, fn):
        self.result = None
        self.error = None
        self.done_at = 0.0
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

    def join(self, timeout: int = 120):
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


def _gauge_total(server) -> float:
    return sum(float(ln.rsplit(" ", 1)[1])
            for ln in _metric_series(_metrics(server), "router_replica_req_count"))


def _gauge_drained(server, timeout: float = 30.0) -> bool:
    return bool(_wait_until(lambda: _gauge_total(server) == 0.0, timeout=timeout))


def _served(server, model_id: str) -> list[tuple[int, int]]:
    # (replica, reserved) pairs from the authoritative assignment log line
    return [(int(r), int(res)) for m, r, res in SERVED_RE.findall(_log(server))
            if m == model_id]


# Concentration is the design, not a defect: requests sharing one conversation id
# concentrate on that owner replica, so the wave must not multiply spawn demand.

def test_shared_conversation_concentrates_without_extra_spawns(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 4\n")
    server.start()

    assert _chat(server, conv="shared").status_code == 200
    assert _wait_until(lambda: _status(server, MODEL_A) == "loaded"), "owner replica never loaded"

    wave = [_Bg(lambda: _tokenize(server, conv="shared")).start() for _ in range(4)]
    served_ok = 0
    for th in wave:
        th.join()
        assert th.error is None, f"shared-conversation request raised {th.error!r}"
        # a same-key remember supersedes the prior ticket (O1 contract): the newest
        # request is served, the earlier ones surface 400 superseded
        if th.result.status_code == 200:
            served_ok += 1
        else:
            assert th.result.status_code == 400 and "superseded" in json.dumps(th.result.body), \
                f"unexpected wave outcome {th.result.status_code}: {th.result.body}"
    assert served_ok >= 1, "no wave request was served"

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_spawned_total") == 1, \
        "a shared conversation spawned extra replicas"
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 1
    assert _gauge_drained(server), "a req_count reservation outlived the wave"
    # the fast path skips the served log, so only the count of full-path requests is
    # observable: every line that exists must sit on the owner replica
    served = _served(server, MODEL_A)
    assert served, "no served line for the shared conversation"
    assert {rid for rid, _ in served} == {0}, f"the wave left the owner replica: {served}"


# The mirror case: distinct conversation ids are distinct sessions, so each one places
# its own replica and none of them is an affinity hit.

def test_distinct_conversations_place_separate_replicas(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 4\n")
    server.start()

    convs = [f"conv-{i}" for i in range(4)]
    for conv in convs:
        assert _chat(server, conv=conv).status_code == 200

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_spawned_total") == 4
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 4
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 0

    served = _served(server, MODEL_A)
    assert len(served) == 4, f"expected 4 served lines, got {served}"
    assert len({rid for rid, _ in served}) == 4, \
        f"distinct conversations shared a replica: {served}"
    assert all(reserved >= 0 for _, reserved in served), \
        f"a placed session was served without a reservation: {served}"
    assert _gauge_drained(server), "a req_count reservation outlived the sessions"


# A headerless request is not affine: it is assigned whatever replica its own load
# placed, and that replica is the one handed back (placed-id authority, F6).

def test_headerless_request_is_served_on_the_replica_it_placed(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    # both fire while the first replica is still loading: each claims its own spawn
    holder = _Bg(lambda: _chat(server, conv="holder")).start()
    time.sleep(0.1)  # rep0 is unambiguously LOADING before the pool request picks
    pool = _Bg(lambda: _tokenize(server)).start()
    pool.join()
    pool.assert_ok("headerless request")
    holder.join()
    holder.assert_ok("holding session")

    served = _served(server, MODEL_A)
    assert len(served) == 2, f"expected 2 served lines, got {served}"
    owner_rid, holder_reserved = served[0]
    pool_rid, pool_reserved = served[1]
    assert pool_rid != owner_rid, \
        f"the headerless request was served on the session owner replica {owner_rid}"
    assert pool_rid == pool_reserved, \
        f"served replica {pool_rid} differs from the reserved {pool_reserved}"
    assert holder_reserved >= 0, "the owning session lost its reservation"
    assert _gauge_drained(server), "a req_count reservation outlived the requests"


# F4: a merged queue entry whose load landed is satisfied demand. Pre-fix it re-entered
# tick() as slot demand once its replica was running and evicted the idle bystander to
# make room that was not needed.

def test_landed_queue_entry_does_not_create_slot_demand(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\nmodel-dupe-max = 3\n\n[{MODEL_B}]\nmodel-dupe-max = 1\n")
    server.start()

    # B holds the only evictable idle replica before A goes busy
    assert _chat(server, model=MODEL_B, conv="bystander").status_code == 200

    a0 = _Bg(lambda: _tokenize(server, conv="a0")).start()
    time.sleep(0.5)
    a1 = _Bg(lambda: _tokenize(server, conv="a1")).start()
    time.sleep(0.5)
    # headerless waiters: the first claims the third A replica behind the busy pair,
    # the second merges onto the same entry and waits for a freed slot
    w1 = _Bg(lambda: _tokenize(server)).start()
    time.sleep(0.2)
    w2 = _Bg(lambda: _tokenize(server)).start()

    for th in (a0, a1, w1, w2):
        th.join()
        th.assert_ok("wave request")

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0, \
        "a landed queue entry still counted as slot demand and evicted a replica"
    assert _metric_sum(metrics, "router_replica_spawned_total") == 4, \
        "B plus the three A replicas, no phantom demand spawns"
    # the bystander kept its replica, so its session is still an affinity hit
    assert _chat(server, model=MODEL_B, conv="bystander").status_code == 200
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _gauge_drained(server), "a req_count reservation outlived the wave"


# F5: a load that placed nothing must not mark the waiter as loaded, or it both
# suppresses the retry and eats the queue-timeout budget that ends in the 503.

def test_unplaced_load_keeps_the_queue_timeout_contract(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=1, max=1, queue_timeout=2)
    server.start()

    busy = _Bg(lambda: _tokenize(server, conv="owner")).start()
    time.sleep(0.5)

    started = time.time()
    res = _tokenize(server, timeout=60)
    elapsed = time.time() - started
    assert res.status_code == 503, f"expected the queue timeout 503, got {res.status_code}"
    assert elapsed < 30, f"the waiter did not reach the queue timeout, waited {elapsed:.1f}s"

    busy.join()
    busy.assert_ok("busy request")
    assert _gauge_drained(server), "the timed-out waiter left a reservation behind"


# F2: a pool request whose picked target is a busy loaded replica claims its own spawn
# instead of waiting the busy one out. The busy-claim branch is gated on rid < 0, so a
# session-bound request still waits on its owner and never steals another spawn.

def test_pool_request_behind_busy_target_claims_its_own_spawn(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=3)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    # the pool request claims its own spawn while rep0 is still loading; the bound
    # rejoin arrives once rep0 is ready and busy, and must wait on rep0, not claim
    s1 = _Bg(lambda: _chat(server, conv="s")).start()
    time.sleep(0.1)
    pool = _Bg(lambda: _tokenize(server)).start()
    assert _wait_until(lambda: _status(server, MODEL_A) == "loaded"), "owner replica never loaded"
    bound = _Bg(lambda: _tokenize(server, conv="s")).start()

    for th in (s1, pool, bound):
        th.join()
        th.assert_ok("wave request")

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_spawned_total") == 2, \
        "the pool request behind the busy replica did not claim its own spawn"
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0
    assert _metric_sum(metrics, "router_session_affinity_hits_total") == 1
    assert _metric_sum(metrics, "router_session_affinity_misses_total") == 1
    served = _served(server, MODEL_A)
    assert len(served) == 3, f"expected 3 served lines, got {served}"
    pool_lines = [(rid, res) for rid, res in served if rid == 1]
    assert len(pool_lines) == 1 and pool_lines[0][1] == 1, \
        f"the pool request was not served on its reserved spawn: {served}"
    assert _gauge_drained(server), "a req_count reservation outlived the wave"