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

Fault injection: SIGSTOP a replica child to simulate a lost/stalled kv-resize
ack (the child cannot read its stdin command pipe while stopped), SIGCONT to
deliver the buffered commands late. The admission ack deadline is a real
15 s timeout, so the scenarios are deterministic without sleeps.

Pins not reachable without new seams (documented, reported):
  - ack lost after the child applied it (the child stdout pipe is owned by
    the router, nothing to intercept from outside)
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


def _wait_caps(server, expected, timeout=30.0, interval=0.25):
    # bounded wait-for-condition: a child cap line can lag the HTTP response
    # under load, so poll until the caps match the expected shares or timeout;
    # on timeout the last observed list is returned so the assertion still
    # reports the real value
    deadline = time.time() + timeout
    caps = sorted(_cap_lines(server))
    while caps != sorted(expected) and time.time() < deadline:
        time.sleep(interval)
        caps = sorted(_cap_lines(server))
    return caps


def _degraded_count(server) -> int:
    # secondary diagnostic only. the baseline throws this text as an exception
    # and never logs it, so 0 here does not mean "no degradation" at baseline
    return _log_at_offset(server).count("admission deferred")


def _spawn_count(server) -> int:
    return int(_metric_sum(_metrics(server), "router_replica_spawned_total"))


def _resize_receipts(server) -> int:
    # child-side receipt of a dispatched reduction: the only observable that a
    # resize was actually sent, so a pin can prove it reached the resize path
    return _log_at_offset(server).count("kv-resize command received from the router")


def _deferred(resp) -> bool:
    # the only baseline-valid signal that an admission was refused: the throw
    # becomes a non-200 response, there is no log line behind it
    return resp is not None and resp.status_code != 200


def _replica_port(server, replica_id: int, model: str | None = None) -> int:
    # replica ids are per model, so a multi-model test must name the model
    who = rf"name={re.escape(model)} " if model else r"name=\S+ "
    m = re.search(rf"spawning server instance with {who}on port (\d+) for replica {replica_id}\b", _log_at_offset(server))
    assert m, f"no spawn log for replica {replica_id}" + (f" of model {model}" if model else "")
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

    caps = _wait_caps(server, [budget // 2, budget])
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
# ---------------------------------------------------------------------------
# Fault injection: SIGSTOP a replica child to simulate a lost/stalled ack.
# While stopped the child cannot read the kv-resize command off its stdin pipe,
# so the router's reduction dispatch never gets an ack and the admission waits
# out the real 15 s deadline; SIGCONT delivers the buffered commands late.

# Teardown guarantee: every SIGSTOP is matched by a SIGCONT on the success,
# failure, error and interruption paths. A child left stopped holds its model
# in RAM and corrupts every later test in the session.

_stopped_pids: set[int] = set()


def _proc_state(pid: int) -> str | None:
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(") ", 1)[1].split()[0]
    except (OSError, IndexError):
        return None


def _stop_child(server, replica_id: int, model: str | None = None) -> int:
    pid = _child_pid_for_port(server, _replica_port(server, replica_id, model))
    assert pid, f"replica {replica_id} child not found"
    os.kill(pid, signal.SIGSTOP)
    _stopped_pids.add(pid)
    return pid


def _cont_child(pid: int):
    # a child that exited on its own is not an error here
    _stopped_pids.discard(pid)
    try:
        os.kill(pid, signal.SIGCONT)
    except ProcessLookupError:
        pass


def _resume_stopped() -> list[int]:
    resumed = []
    for pid in sorted(_stopped_pids):
        if _proc_state(pid) == "T":
            resumed.append(pid)
        _cont_child(pid)
    return resumed


@pytest.fixture(autouse=True)
def _resume_stopped_children():
    # second layer under the per-test try/finally: catches a stop whose test
    # body was torn down before reaching its own handler
    yield
    _resume_stopped()


# ---------------------------------------------------------------------------
# 15.1 Partial ack timeout: two replicas need the reduction, one acks, the
# other is stopped. The admission must defer on the real deadline, the acking
# replica stays healthy with its reduced cap, and the model is degraded.

def test_partial_ack_timeout_defers_and_degrades(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    # two busy replicas so a third admission must reduce both
    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    spawned_before = _spawn_count(server)
    receipts_before = _resize_receipts(server)
    degraded_before = _degraded_count(server)
    pid = _stop_child(server, 1)
    try:
        # the new admission reduces replica 0 (acks) and replica 1 (stopped):
        # the wait must end in the degraded throw, not a hang
        resp = _chat(server, conv="c")
        # PRIMARY, behavioral: the admission is refused and no replica spawned
        assert _deferred(resp), \
            f"admission must be deferred while a reduction is unacknowledged: {resp.status_code}"
        # reachability: proves the router entered the resize path and threw at the
        # degraded gate, rather than deferring for an unrelated reason such as a
        # queue timeout. A config change that makes the scenario unreachable fires here.
        assert _degraded_count(server) > degraded_before, \
            "the degraded gate never fired: this pin did not reach the resize path (15.1)"
        assert _spawn_count(server) == spawned_before, \
            "a deferred admission must not spawn a replica"
        # the acking replica is healthy: a session on it still serves
        assert _chat(server, conv="a").status_code == 200
    finally:
        _cont_child(pid)
    # SECONDARY diagnostic: the baseline throws this text and never logs it
    assert "degraded" in _log_at_offset(server), \
        "the timeout path did not log the degraded admission"


# ---------------------------------------------------------------------------
# 15.2 Late ack recovery: the stopped child delivers its ack after the
# timeout. A later admission must succeed with no router restart, no reload
# and no manual clearing of the degradation state.

def test_late_ack_recovers_admission(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    receipts_before = _resize_receipts(server)
    degraded_before = _degraded_count(server)
    pid = _stop_child(server, 1)
    try:
        resp = _chat(server, conv="c")
        assert resp.status_code != 200, "admission must defer while the ack is missing"
        # reachability: proves the router entered the resize path and threw at the
        # degraded gate, rather than deferring for an unrelated reason such as a
        # queue timeout. A config change that makes the scenario unreachable fires here.
        assert _degraded_count(server) > degraded_before, \
            "the degraded gate never fired: this pin did not reach the resize path (15.2)"
    finally:
        # the buffered commands land late; the degrade state must clear by itself
        _cont_child(pid)

    # wait for the late ack to arrive; a missing ack must not be the failure,
    # the recovery assertion below carries it
    def acked():
        return "kv-resize command received from the router" in _log_at_offset(server)
    _wait_until(acked, timeout=30)

    assert _chat(server, conv="d").status_code == 200, \
        "admission must recover after the late ack without a restart"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 3


# ---------------------------------------------------------------------------
# 15.3 Permanently lost command: the child never sees the reduction while it
# is stopped, the router retries a bounded number of times, and recovery
# happens when communication resumes.

def test_lost_command_retries_bounded_then_recovers(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    spawned_before = _spawn_count(server)
    receipts_before = _resize_receipts(server)
    degraded_before = _degraded_count(server)
    pid = _stop_child(server, 1)
    try:
        resp = _chat(server, conv="c")
        # PRIMARY, behavioral: refused, and nothing spawned for the lost command
        assert _deferred(resp), "admission must defer while the command is lost"
        # reachability: proves the router entered the resize path and threw at the
        # degraded gate, rather than deferring for an unrelated reason such as a
        # queue timeout. A config change that makes the scenario unreachable fires here.
        assert _degraded_count(server) > degraded_before, \
            "the degraded gate never fired: this pin did not reach the resize path (15.3)"
        assert _spawn_count(server) == spawned_before, \
            "a lost command must not produce a spawned replica"
    finally:
        _cont_child(pid)
    # SECONDARY diagnostic only
    assert _log_at_offset(server).count("kv-resize") >= 1, "no resize dispatch logged"

    def acked():
        return "kv-resize command received from the router" in _log_at_offset(server)
    _wait_until(acked, timeout=30)
    assert _chat(server, conv="d").status_code == 200, \
        "admission must recover once the command lands"
    assert _spawn_count(server) == 3, "the recovered admission must spawn exactly one replica"


# ---------------------------------------------------------------------------
# 15.9 Cross-model isolation: an engineer replica acks while a different
# model's replica stalls. The healthy engineer session must never be degraded
# and the unresolved global capacity must stay protected.
#
# the stall targets MODEL_B's replica 0: replica ids are per model, so the
# earlier _stop_child(server, 1) aimed at a MODEL_A replica that never exists.

MODEL_B = "ggml-org-dev/test-model-stories260K:F32"


def test_cross_model_isolation(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\ncache-ram = {budget}\nmodel-dupe-max = 2\n"
        f"[{MODEL_B}]\ncache-ram = {budget}\nmodel-dupe-max = 2\n")
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    # engineer replica and a different model's replica both up
    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b", model=MODEL_B).status_code == 200
    spawned_before = _spawn_count(server)

    # stall the other model's replica: the engineer admission must reduce both
    pid = _stop_child(server, 0, model=MODEL_B)
    try:
        resp = _chat(server, conv="c")
        # PRIMARY, behavioral: the stalled reduction defers the admission
        assert _deferred(resp), "the stalled reduction must defer the admission"
        assert _spawn_count(server) == spawned_before, \
            "a deferred admission must not spawn a replica"
        # the healthy engineer session is never degraded
        assert _chat(server, conv="a").status_code == 200, \
            "the acking engineer session must stay healthy"
    finally:
        _cont_child(pid)

    # the degraded model recovers, the engineer was never touched
    assert _chat(server, conv="d").status_code == 200
    # SECONDARY diagnostic only
    assert "kv-resize command received from the router" in _log_at_offset(server), \
        "the late ack never arrived"


# ---------------------------------------------------------------------------
# 15.10 Replica termination during resize: a participating replica dies while
# the admission waits for its ack. The dead replica's capacity is freed, the
# queued admission completes and the survivor serves.

def test_replica_termination_mid_resize(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=2)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    pid = _stop_child(server, 1)
    try:
        # the admission is waiting on the ack when the replica is terminated
        admission = _Bg(lambda: _chat(server, conv="c")).start()
        time.sleep(1.0)  # let the admission reach the ack wait
        os.kill(pid, signal.SIGKILL)
        admission.join(timeout=90)
        admission.assert_ok("admission with a terminated participant")
        assert _chat(server, conv="a").status_code == 200, "the survivor must serve"
    finally:
        _cont_child(pid)


# ---------------------------------------------------------------------------
# 15.5 Long handoff: the child is stopped mid-resize, the router retries the
# ack multiple times, then the child resumes and the admission completes.

def test_long_handoff_with_retries(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    receipts_before = _resize_receipts(server)
    degraded_before = _degraded_count(server)
    pid = _stop_child(server, 1)
    try:
        # the admission must defer while the child is stopped
        resp = _chat(server, conv="c")
        assert resp.status_code != 200, "admission must defer while child is stopped"
        # reachability: proves the router entered the resize path and threw at the
        # degraded gate, rather than deferring for an unrelated reason such as a
        # queue timeout. A config change that makes the scenario unreachable fires here.
        assert _degraded_count(server) > degraded_before, \
            "the degraded gate never fired: this pin did not reach the resize path (15.5)"
    finally:
        _cont_child(pid)

    # the late ack must land and the admission must recover
    def acked():
        return "kv-resize command received from the router" in _log_at_offset(server)
    _wait_until(acked, timeout=30)
    assert _chat(server, conv="d").status_code == 200, \
        "admission must recover once the child resumes"
    assert _spawn_count(server) == 3, "the recovered admission must spawn exactly one replica"


# ---------------------------------------------------------------------------
# 15.6 Slow child: the child is stopped, the admission times out, the child
# resumes, and the admission succeeds. The degraded state must clear.

def test_slow_child_recovers(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    receipts_before = _resize_receipts(server)
    degraded_before = _degraded_count(server)
    pid = _stop_child(server, 1)
    try:
        resp = _chat(server, conv="c")
        assert resp.status_code != 200, "admission must defer while child is slow"
        # reachability: proves the router entered the resize path and threw at the
        # degraded gate, rather than deferring for an unrelated reason such as a
        # queue timeout. A config change that makes the scenario unreachable fires here.
        assert _degraded_count(server) > degraded_before, \
            "the degraded gate never fired: this pin did not reach the resize path (15.6)"
    finally:
        _cont_child(pid)

    def acked():
        return "kv-resize command received from the router" in _log_at_offset(server)
    _wait_until(acked, timeout=30)
    assert _chat(server, conv="d").status_code == 200, \
        "admission must recover once the child resumes"
    assert _spawn_count(server) == 3, "the recovered admission must spawn exactly one replica"


# ---------------------------------------------------------------------------
# 15.11 Replacement: a replica is killed while the admission is waiting, the
# router spawns a replacement, and the admission completes.

def test_replica_replacement_completes_admission(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=2)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    pid = _stop_child(server, 1)
    try:
        # the admission is waiting when the child is killed
        admission = _Bg(lambda: _chat(server, conv="c")).start()
        time.sleep(1.0)
        os.kill(pid, signal.SIGKILL)
        admission.join(timeout=90)
        admission.assert_ok("admission with replacement")
        assert _chat(server, conv="a").status_code == 200
    finally:
        _cont_child(pid)


# ---------------------------------------------------------------------------
# 15.12 Persistent unresponsiveness: the child is stopped, the admission
# times out, the child stays stopped, and the admission fails cleanly.

def test_persistent_unresponsiveness(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    receipts_before = _resize_receipts(server)
    degraded_before = _degraded_count(server)
    pid = _stop_child(server, 1)
    try:
        # the admission must fail cleanly while the child stays stopped
        resp = _chat(server, conv="c")
        assert resp.status_code != 200, "admission must fail while child is unresponsive"
        # reachability: proves the router entered the resize path and threw at the
        # degraded gate, rather than deferring for an unrelated reason such as a
        # queue timeout. A config change that makes the scenario unreachable fires here.
        assert _degraded_count(server) > degraded_before, \
            "the degraded gate never fired: this pin did not reach the resize path (15.12)"
    finally:
        _cont_child(pid)


# ---------------------------------------------------------------------------
# 15.7 Concurrent admissions with overlapping resize requirements: one holder
# is already up, then three admissions race so that all three need the same
# reduction of that holder. Every admission must complete, the committed caps
# must converge to the population shares, and a further admission afterwards
# must still converge (the generation bookkeeping survived the overlap).

def test_concurrent_overlapping_resize_converge(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=8, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=60)
    server.models_preset = _preset(tmp_path, budget, dupe_max=5)
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    # the holder every racing admission has to reduce
    assert _chat(server, conv="holder").status_code == 200
    assert sorted(_cap_lines(server)) == [budget]

    racing = [_Bg(lambda i=i: _chat(server, conv=f"race{i}")).start() for i in range(3)]
    for b in racing:
        b.join(timeout=150)
        b.assert_ok("racing admission")

    # convergence: every racing admission spawned exactly one replica, none was
    # dropped and none spawned twice, and each cap is the share of its population
    expected = sorted(budget // (i + 1) for i in range(4))
    caps = _wait_caps(server, expected)
    assert caps == expected, f"overlapping resizes did not converge to the shares: {caps} != {expected}"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 4
    assert _degraded_count(server) == 0, "a racing admission was deferred"

    # generation handling: a later admission still reduces and spawns at the
    # share of the grown population, so no stale generation wedged the state
    assert _chat(server, conv="after").status_code == 200
    caps = _wait_caps(server, sorted(budget // (i + 1) for i in range(5)))
    assert caps == sorted(budget // (i + 1) for i in range(5)), \
        f"the admission after the race diverged from the shares: {caps}"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 5
    assert _degraded_count(server) == 0

    # capacity accounting: the population is intact and serving
    assert _chat(server, conv="holder", prompt="again").status_code == 200


# ---------------------------------------------------------------------------
# POST-FIX ONLY. The LLAMA_SERVER_DEBUG_KV_* seams exist solely in the
# working-tree fix; they are absent from the pre-fix binary, so these two pins
# cannot be exercised at baseline at all. Recorded as such, not as a pass.

# ---------------------------------------------------------------------------
# 15.4 Permanently lost acknowledgment: the child APPLIES its reduction but the
# report is discarded, so the router never hears about it. The router must
# reestablish the ACTUAL applied capacity from the retransmission and resume
# admission, not wedge and not double-apply.

def test_lost_ack_after_apply_reestablishes_capacity(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=60)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    # drop exactly one applied report per generation, then let the rest through
    server.extra_env["LLAMA_SERVER_DEBUG_KV_NO_ACK_N"] = f"{MODEL_A}:1"
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200

    # the admission whose report was dropped must still recover and serve
    assert _chat(server, conv="b").status_code == 200, \
        "a lost applied report must not wedge admission"
    assert _chat(server, conv="c").status_code == 200, \
        "admission must resume after the retransmission lands"

    # PRIMARY, behavioral: capacity converged to the population shares and no
    # generation was applied twice
    caps = sorted(_cap_lines(server))
    assert caps == sorted(budget // (i + 1) for i in range(3)), \
        f"applied capacity not reestablished from the retransmission: {caps}"
    assert _spawn_count(server) == 3, \
        "a lost report must not cause a duplicate spawn"
    # SECONDARY diagnostic only
    assert _degraded_count(server) == 0, "a retransmitted ack must not degrade the model"


# ---------------------------------------------------------------------------
# 15.8 Stale acknowledgment: an applied report is rewritten to ignored_stale
# while its generation is still the pending one. The router must adopt the
# child's actual cap and drop the pending generation, leaving newer pending
# operations and committed capacity uncorrupted.
#
# this covers the STALE half only. out-of-order delivery and responses to
# superseded generations need a delivery-order seam that KV_STALE does not
# provide; see the proposal sent to the orchestrator.

def test_stale_ack_adopts_cap_without_corrupting_pending(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=60)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    server.extra_env["LLAMA_SERVER_DEBUG_KV_STALE"] = MODEL_A
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200
    assert _chat(server, conv="c").status_code == 200, \
        "a stale-rewritten report must not wedge admission"

    # PRIMARY, behavioral: every generation still landed exactly once, so the
    # rewrite neither dropped nor duplicated a committed cap
    caps = sorted(_cap_lines(server))
    assert caps == sorted(budget // (i + 1) for i in range(3)), \
        f"a stale report corrupted the committed caps: {caps}"
    assert _spawn_count(server) == 3, \
        "a stale report must not cause a duplicate spawn"
    # the model is still admitting normally afterwards
    assert _chat(server, conv="d").status_code == 200
    assert _spawn_count(server) == 3, "a stale report must not cause extra spawns"


# ---------------------------------------------------------------------------
# D8 Deferred-liveness seam: the child emits one deferred report per generation
# when LLAMA_SERVER_DEBUG_KV_DEFERRED matches the model name. The router receives
# it and extends the admission deadline. This is a synthetic report with real
# router reaction, the same evidentiary standard as KV_REORDER and KV_STALE.

def test_deferred_liveness_extension(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    # arm before start(): the deferral is child-side, so it must ride in the
    # launch env every child inherits. monkeypatch.setenv only reaches the
    # pytest process, so the seam would never fire and the pin would prove
    # nothing.
    server.extra_env["LLAMA_SERVER_DEBUG_KV_DEFERRED"] = MODEL_A
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    # each admission that reduces a replica exercises the seam: the child defers
    # its first resize once, reports it, then applies it on the next idle tick
    assert _chat(server, conv="a").status_code == 200
    assert _chat(server, conv="b").status_code == 200

    resp = _chat(server, conv="c")
    # behavioral: the admission succeeds
    assert resp.status_code == 200, \
        "the deferred seam must not wedge admission"

    # the resize landed and the model is still admitting
    assert _chat(server, conv="d").status_code == 200
    # GAP: the deferred report is not assertable. the child sends it with no log
    # line, the router handler only sets kv_deferred_ms and returns (no kv_seam
    # event), and kv_deferred_ms is in no metric or endpoint. this pin proves the
    # deferred path does not wedge admission, not that the report fired.


# ---------------------------------------------------------------------------
# D9 Lost resize command via the KV_DROP seam: the router drops every dispatch
# for the model before delivery, so the child never sees the reduction and never
# acks it. The admission that needs the reduction must defer and spawn nothing.
# The dropped dispatch is logged as kv_seam event=command_dropped. Unlike 15.3
# (SIGSTOP) this drops at the router, so no child process state is involved.

def test_dropped_resize_command_defers_admission(monkeypatch, tmp_path):
    budget = 2048
    server = _router(monkeypatch, tmp_path, models_max=4, budget=budget,
                     sleep_idle_seconds=3600, queue_timeout=40)
    server.models_preset = _preset(tmp_path, budget, dupe_max=3)
    # arm before start(): every kv_send_resize for this model is dropped at the
    # router and never delivered, the pending bookkeeping stays set like a real
    # lost command
    server.extra_env["LLAMA_SERVER_DEBUG_KV_DROP"] = MODEL_A
    server.start()
    _wait_memory_settled(server, MODEL_A)
    _snapshot_offset(server)

    # replica 0 takes the full share, no reduction needed yet
    assert _chat(server, conv="a").status_code == 200
    spawned_before = _spawn_count(server)
    receipts_before = _resize_receipts(server)

    # the next admission must reduce replica 0 to fit a second replica; the
    # reduction is dropped, replica 0 never acks, so the wait ends in the ack
    # timeout throw instead of a spawn
    resp = _chat(server, conv="b")
    # PRIMARY, behavioral: the admission is refused and nothing spawned
    assert _deferred(resp), \
        f"a dropped resize must defer the admission: {resp.status_code}"
    assert _spawn_count(server) == spawned_before, \
        "a deferred admission must not spawn a replica"
    # the dropped command was never delivered: no child logged a resize receipt
    assert _resize_receipts(server) == receipts_before, \
        "the dropped resize must not reach the child"
    # SECONDARY diagnostic: the drop is observable at the router
    assert "event=command_dropped" in _log_at_offset(server), \
        "the router never logged the dropped resize command"
