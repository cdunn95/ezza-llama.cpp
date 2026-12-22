#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Regression coverage for the dynamic aggregate RAM-cache resize (39d72f76a4)
plus the local population-integration validation.

Observability: LLAMA_ARG_LOG_VERBOSITY=4 makes the children log their TRC
"prompt cache is enabled, size limit: N MiB" lines, forwarded into the router
log. The log offset is snapshotted after the startup measurement settles so
only instance-spawn caps are counted. Aggregate mode requires every registered
model to agree on the budget, and models without a preset fall back to the
LLAMA_ARG_CACHE_RAM env: the budget therefore goes into both the model preset
and the router env, or the router keeps the static per-spawn division.

Resizes applied after a spawn are not exposed (no metric, no child log line),
so the effective-aggregate invariant is checked through the spawn caps and the
absence of degradation only; the applied-resize delta itself is a gap.

Pins not reachable without new seams (documented, reported):
  - ack-timeout deferral, degraded gate, bounded resends (need a child that
    stalls or loses the kv-resize ack)
  - ignored_stale (needs a stale generation, unreachable without a seam)
"""

import os
import re
import signal
import threading
import time

import pytest

from utils import *

MODEL_A = "ggml-org-dev/tinygemma3-GGUF:Q8_0"

HEADER = "X-Conversation-Id"

STATUS_SLEEPING = 6

DEFAULT_CACHE_RAM = 8192  # the static default every replica spawns with

DUPE_ENV = {
    "sleep_idle_seconds": "LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS",
    "queue_timeout":     "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT",
}


def _router(monkeypatch, tmp_path, models_max=4, budget=None, **dupe):
    server = ServerPreset.router()
    server.models_max = models_max
    server.models_memory_margin = 1  # measurement is margin-gated; keeps cap lines out of the instance spawn log
    server.server_metrics = True
    server.log_path = str(tmp_path / "router.log")
    # trace verbosity: the children's prompt-cache cap lines become visible.
    # the budget env makes every registered model agree, else the router
    # sees a mismatch and keeps the static division
    env = {"LLAMA_ARG_LOG_VERBOSITY": "4"}
    if budget is not None:
        env["LLAMA_ARG_CACHE_RAM"] = str(budget)
    server.extra_env = env
    for key, value in dupe.items():
        monkeypatch.setenv(DUPE_ENV[key], str(value))
    return server


def _preset(tmp_path, budget, dupe_max=2) -> str:
    path = tmp_path / "dupe.ini"
    path.write_text(f"[{MODEL_A}]\ncache-ram = {budget}\nmodel-dupe-max = {dupe_max}\n")
    return str(path)


def _write_preset(tmp_path, name, body) -> str:
    path = tmp_path / name
    path.write_text(body)
    return str(path)


def _chat(server, model=MODEL_A, conv=None, max_tokens=4, prompt="hi"):
    headers = {HEADER: conv} if conv is not None else None
    return server.make_request("POST", "/v1/chat/completions", data={
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "max_tokens": max_tokens,
    }, headers=headers, timeout=120)


def _tokenize(server, conv, timeout=120):
    return server.make_request("POST", "/tokenize", data={
        "model": MODEL_A, "content": "hello world",
    }, headers={HEADER: conv}, timeout=timeout)


def _metrics(server) -> str:
    res = server.make_request("GET", "/metrics")
    assert res.status_code == 200
    assert isinstance(res.body, str)
    return res.body


def _metric_sum(text: str, name: str) -> float:
    prefix = f"llamacpp:{name}"
    total = 0.0
    found = False
    for ln in text.splitlines():
        if ln.startswith(prefix):
            found = True
            total += float(ln.rsplit(" ", 1)[1])
    assert found, f"{name} not present in metrics"
    return total


def _rep_state(server, model_id: str, replica_id: int):
    text = _metrics(server)
    pat = rf'llamacpp:router_replica_state\{{model="{re.escape(model_id)}", replica="{replica_id}", [^}}]*\}} (\d+)'
    m = re.search(pat, text)
    return int(m.group(1)) if m else None


def _wait_until(fn, timeout: float = 30.0, interval: float = 0.2):
    deadline = time.time() + timeout
    while time.time() < deadline:
        val = fn()
        if val:
            return val
        time.sleep(interval)
    return fn()


def _model_memory(server, model_id: str):
    res = server.make_request("GET", "/models")
    assert res.status_code == 200
    for item in res.body.get("data", []):
        if item.get("id") == model_id:
            return item.get("memory") or {}
    raise AssertionError(f"model {model_id} not in /models")


def _wait_memory_settled(server, model_id: str, timeout: float = 120.0) -> dict:
    def poll():
        mem = _model_memory(server, model_id)
        return mem if mem.get("status") in ("measured", "failed") else None
    mem = _wait_until(poll, timeout=timeout, interval=0.5)
    assert mem and mem.get("status") == "measured", f"memory of {model_id} not measured: {mem}"
    return mem


def _snapshot_offset(server):
    # the startup measurement children also log their cap line; everything from
    # here on belongs to instance spawns
    server._kv_log_offset = os.path.getsize(server.log_path)


def _log_at_offset(server) -> str:
    with open(server.log_path) as f:
        f.seek(server._kv_log_offset)
        return f.read()


def _cap_lines(server) -> list[int]:
    # the enabled-cache spawn caps logged by the instance children since the offset
    return [int(m) for m in re.findall(r"prompt cache is enabled, size limit: (\d+) MiB", _log_at_offset(server))]


def _degraded_count(server) -> int:
    return _log_at_offset(server).count("admission deferred")


def _replica_port(server, replica_id: int) -> int:
    m = re.search(rf"spawning server instance with name=\S+ on port (\d+) for replica {replica_id}\b", _log_at_offset(server))
    assert m, f"no spawn log for replica {replica_id}"
    return int(m.group(1))


def _child_pid_for_port(server, port: int):
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat") as f:
                data = f.read()
            ppid = int(data[data.rindex(")") + 2:].split()[1])
        except (OSError, ValueError, IndexError):
            continue
        if ppid != server.process.pid:
            continue
        try:
            with open(f"/proc/{entry}/cmdline") as f:
                cl = f.read()
        except OSError:
            continue
        if f"--port\x00{port}\x00" in cl or f"--port {port}" in cl.replace("\x00", " "):
            return int(entry)
    return None


class _Bg:
    """runs one request in a thread, keeps its result, error and finish time"""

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


# ---------------------------------------------------------------------------
# Pin 8: static-mode parity. No budget configured -> the old live-slot division
# stands and no resize machinery runs. Two concurrent holds spawn two replicas:
# the first takes the full default cap, the second the division of two.

def test_static_mode_parity(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    # dupe on, but no cache-ram anywhere: budget 0 keeps the static division
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    # sequential chats: a new conversation always spawns its own replica
    assert _chat(server, conv="s0").status_code == 200
    assert _chat(server, conv="s1").status_code == 200

    # the unset budget leaves the child defaults untouched: no division, no resize
    assert sorted(_cap_lines(server)) == [DEFAULT_CACHE_RAM, DEFAULT_CACHE_RAM], \
        "static mode must keep the defaults, no aggregate resize"
    assert _degraded_count(server) == 0


# ---------------------------------------------------------------------------
# Pin 4: overlapping admissions converge. Two concurrent spawns under one
# budget: the first takes the full budget, the second's admission reduces the
# first to the share and waits for the applied ack before spawning at the share.

def test_concurrent_admissions_converge(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget)
    server.models_preset = _preset(tmp_path, budget)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    b0 = _Bg(lambda: _chat(server, conv="c0")).start()
    b1 = _Bg(lambda: _chat(server, conv="c1")).start()
    b0.join(timeout=90)
    b1.join(timeout=90)
    b0.assert_ok("concurrent admission 0")
    b1.assert_ok("concurrent admission 1")

    caps = sorted(_cap_lines(server))
    assert caps == [budget // 2, budget], f"converged spawn caps wrong: {caps}"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 2
    assert _degraded_count(server) == 0


# ---------------------------------------------------------------------------
# Pin 6: a sleeping replica keeps its share. The population for the share math
# counts sleeping replicas, so the second spawn reduces the sleeper and spawns
# at half the budget; were the sleeper excluded, the new cap would be the full
# budget.

def test_sleeping_replica_keeps_share(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget, sleep_idle_seconds=1)
    server.models_preset = _preset(tmp_path, budget)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _wait_until(lambda: _rep_state(server, MODEL_A, 0) == STATUS_SLEEPING, timeout=30), \
        "the idle replica never slept"

    assert _chat(server, conv="b").status_code == 200
    caps = sorted(_cap_lines(server))
    assert caps == [budget // 2, budget], \
        f"a sleeping replica must count in the population: caps {caps}"
    assert _degraded_count(server) == 0


# ---------------------------------------------------------------------------
# Pin 9: a share of 0 disables that replica's cache (budget 1 MiB over two
# replicas floors to 0), and a later resize re-enables it: the cap-1 replica is
# killed, the survivor grows back to the 1 MiB share of one, and repeated
# prompts on it start hitting the recreated prompt cache.

def test_share_zero_disables_cache_and_resize_reenables(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4, budget=1, sleep_idle_seconds=3600)
    server.models_preset = _preset(tmp_path, 1)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200   # spawns at the 1 MiB share
    assert _chat(server, conv="b").status_code == 200   # share 0: no cap line, cache disabled
    caps = _cap_lines(server)
    assert caps == [1], f"only the first replica may spawn with an enabled cache: {caps}"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 2

    # kill the cap-1 replica: the population shrinks to one and the survivor
    # grows from the disabled 0 to the 1 MiB share
    port = _replica_port(server, 0)
    pid = _child_pid_for_port(server, port)
    assert pid, "replica 0 child not found"
    os.kill(pid, signal.SIGKILL)

    # the resized cache serves repeated prompts again
    prompt = "the quick brown fox jumps over the lazy dog"
    def hits():
        r1 = _chat(server, conv="b", prompt=prompt)
        if r1.status_code != 200:
            return 0
        r2 = _chat(server, conv="b", prompt=prompt)
        if r2.status_code != 200:
            return 0
        return r2.body["usage"]["prompt_tokens_details"]["cached_tokens"]
    cached = _wait_until(hits, timeout=60)
    assert cached > 0, f"the resized cache is not serving hits: cached_tokens={cached}"
    assert _degraded_count(server) == 0


# ---------------------------------------------------------------------------
# Pins 10 + 5 (proxy): a killed replica's share is re-reserved on respawn. The
# replica exits, the reconcile grows the survivor, and the next spawn reserves
# the share of the new population. (The exact "exit while the admission wait
# is blocked on the ack" race is not constructible without a stall seam; the
# respawn path is its observable proxy.)

def test_killed_replica_respawns_with_recomputed_share(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget, sleep_idle_seconds=3600)
    server.models_preset = _preset(tmp_path, budget)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200   # spawn cap 2048
    assert _chat(server, conv="b").status_code == 200   # resize 0 -> 1024, spawn cap 1024

    port = _replica_port(server, 1)
    pid = _child_pid_for_port(server, port)
    assert pid, "replica 1 child not found"
    os.kill(pid, signal.SIGKILL)
    time.sleep(1.5)  # let the exit, the reconcile and the growth resize land

    # keep replica 0 busy so the new session must respawn the dead replica
    bg = _Bg(lambda: _tokenize(server, conv="a")).start()
    time.sleep(0.3)
    resp = _chat(server, conv="c")
    assert resp.status_code == 200
    bg.join(timeout=60)
    bg.assert_ok("busy holder")

    caps = sorted(_cap_lines(server))
    assert caps == sorted([budget // 2, budget, budget // 2]), \
        f"the respawn must reserve the share of the new population: {caps}"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 3
    assert _degraded_count(server) == 0


# ---------------------------------------------------------------------------
# Pin 11: a /models reload landing while a replica is LOADING must complete
# without crashing or deadlocking the router.

def test_reload_during_loading_completes(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4)
    server.start()

    loading = _Bg(lambda: _chat(server, conv="slow")).start()  # FAKE_TIMING: ~2 s load
    time.sleep(0.5)  # mid-load
    res = server.make_request("GET", "/models?reload=1", timeout=60)
    assert res.status_code == 200, "the reload during LOADING did not complete"

    loading.join(timeout=90)
    loading.assert_ok("the load that overlapped the reload")
    assert _chat(server, conv="after").status_code == 200


# ---------------------------------------------------------------------------
# Part B: population integration. Sequential growth to N=6 under one aggregate
# budget with each replica held busy while the next spawns, then a
# concurrent-creation burst of N=4 on a fresh server. Every spawn cap must
# equal the floor division of the budget over the population at that step.
# The effective-aggregate sum is not observable across applied resizes (no
# metric, no log line), so the invariant is pinned through the spawn shares
# and the absence of degradation.

def test_population_sequential_and_burst(monkeypatch, tmp_path):
    budget = 4096

    server = _router(monkeypatch, tmp_path, models_max=8, budget=budget, sleep_idle_seconds=3600)
    server.models_preset = _preset(tmp_path, budget, dupe_max=6)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    for i in range(6):
        assert _chat(server, conv=f"s{i}").status_code == 200
        expected = sorted(budget // (j + 1) for j in range(i + 1))
        assert sorted(_cap_lines(server)) == expected, \
            f"phase {i + 1}: caps diverged from the population shares"

    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 6
    assert _degraded_count(server) == 0
    server.stop()

    # concurrent-creation burst on a fresh server
    server = _router(monkeypatch, tmp_path, models_max=8, budget=budget, sleep_idle_seconds=3600)
    server.models_preset = _preset(tmp_path, budget, dupe_max=4)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    burst = [_Bg(lambda i=i: _chat(server, conv=f"burst{i}")).start() for i in range(4)]
    for b in burst:
        b.join(timeout=120)
        b.assert_ok("burst member")

    caps = sorted(_cap_lines(server))
    assert caps == sorted(budget // (i + 1) for i in range(4)), \
        f"burst caps diverged from the population shares: {caps}"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 4
    assert _degraded_count(server) == 0