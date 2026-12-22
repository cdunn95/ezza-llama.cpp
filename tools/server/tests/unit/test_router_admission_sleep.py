#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Regression coverage for the two router fixes:

  b547d51704 server : never bypass host admission on first spawn
  6b7004d122 server : make router-forced sleep actually sleep

Admission pins 1-5, sleep pins 6-10. Harness patterns from test_router_dupe.py.

Host deficits are steered with per-model preset cache-ram (the divided cache budget is
part of the host charge) and --models-memory-margin; an LD_PRELOAD fopen shim makes
/proc/meminfo unreadable on demand for the deferred-admission pin.
"""

import json
import os
import re
import subprocess
import threading
import time

import pytest

from utils import *

MODEL_A = "ggml-org-dev/tinygemma3-GGUF:Q8_0"
MODEL_B = "ggml-org-dev/test-model-stories260K:F32"

HEADER = "X-Conversation-Id"

# server_model_status enum, as reported by the router_replica_state gauge
STATUS_LOADED   = 5
STATUS_SLEEPING = 6

DUPE_ENV = {
    "sleep_idle_seconds": "LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS",
    "queue_timeout":     "LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT",
}


def _router(monkeypatch, tmp_path, models_max=4, margin=None, **dupe):
    server = ServerPreset.router()
    server.models_max = models_max
    server.server_metrics = True
    server.log_path = str(tmp_path / "router.log")
    if margin is not None:
        server.models_memory_margin = margin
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
    # the per-replica state gauge, None while the replica is not running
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


def _write_preset(tmp_path, name, body) -> str:
    path = tmp_path / name
    path.write_text(body)
    return str(path)


def _mem_available_mib() -> int:
    with open("/proc/meminfo") as f:
        for ln in f:
            if ln.startswith("MemAvailable:"):
                return int(ln.split()[1]) // 1024
    raise AssertionError("MemAvailable not found")


def _proc_rss_anon_mib(pid: int) -> int:
    with open(f"/proc/{pid}/status") as f:
        status = f.read()
    m = re.search(r"RssAnon:\s+(\d+) kB", status) or re.search(r"VmRSS:\s+(\d+) kB", status)
    assert m, f"no RSS for pid {pid}"
    return int(m.group(1)) // 1024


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


def _child_cmdline(pid: int) -> str:
    try:
        with open(f"/proc/{pid}/cmdline") as f:
            return f.read().replace("\x00", " ")
    except OSError:
        return ""


def _model_memory(server, model_id: str):
    res = server.make_request("GET", "/models")
    assert res.status_code == 200
    for item in res.body.get("data", []):
        if item.get("id") == model_id:
            return item.get("memory") or {}
    raise AssertionError(f"model {model_id} not in /models")


def _host_row_mib(mem) -> int:
    # the measured host footprint of one replica, in MiB
    if not mem.get("min"):
        return -1
    for d in mem["min"]["devices"]:
        if d["kind"] == "host":
            return (d["model"] + d["context"] + d["compute"]) // (1024 * 1024)
    return 0


def _wait_memory_settled(server, model_id: str, timeout: float = 120.0) -> dict:
    def poll():
        mem = _model_memory(server, model_id)
        return mem if mem.get("status") in ("measured", "failed") else None
    mem = _wait_until(poll, timeout=timeout, interval=0.5)
    assert mem and mem.get("status") in ("measured", "failed"), \
        f"memory of {model_id} never settled: {mem}"
    assert mem["status"] == "measured", f"memory measurement of {model_id} failed"
    return mem


# ---------------------------------------------------------------------------
# admission pins (b547d51704)


# Pin 1: first spawn with a Host deficit and nothing running is a permanent denial:
# 503, no replica spawned, and the denial leaves no reservation or in-flight charge behind

def test_host_deficit_first_spawn_permanently_denied(monkeypatch, tmp_path):
    v_mib = _mem_available_mib()
    server = _router(monkeypatch, tmp_path, models_max=2, margin=1)
    # the divided cache budget counts in full at live_slots=0: a charge above MemAvailable
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\ncache-ram = {v_mib + 5000}\n\n[{MODEL_B}]\ncache-ram = 0\n")
    server.start()

    res = _chat(server, conv="denied")
    assert res.status_code == 503, f"expected permanent denial, got {res.status_code}"
    assert "host memory" in json.dumps(res.body), f"denial message not about host memory: {res.body}"

    # permanent: a second attempt gets the same verdict, not a queue or a bypass
    res2 = _chat(server, conv="denied2")
    assert res2.status_code == 503
    assert "host memory" in json.dumps(res2.body)
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 0, \
        "denied admission spawned a replica"

    # no device_reservations / host_inflight leak: a zero-cache model still spawns
    assert _chat(server, model=MODEL_B, conv="ok").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1


# Pin 2: a DEVICE-only deficit with nothing running still loads (the bypass is preserved
# for device deficits). Needs a GPU device row to construct, skipped on CPU-only hosts.

def test_device_deficit_first_spawn_bypass(monkeypatch, tmp_path):
    # probe: measure the model to learn its device rows and the host row
    probe = _router(monkeypatch, tmp_path, models_max=2, margin=1)
    probe.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\ncache-ram = 0\n")
    probe.start()
    try:
        mem = _wait_memory_settled(probe, MODEL_A)
        dev_rows = [d for d in mem["min"]["devices"] if d["kind"] == "device"]
        if not dev_rows:
            pytest.skip("no GPU device row, a device-only deficit cannot be constructed")
        h_mib = _host_row_mib(mem)
        v_mib = _mem_available_mib()
        # margin above every device row's self: the device is short by construction,
        # while the host charge (row + the 8192 MiB default cache share) must still fit
        margin = max((d["model"] + d["context"] + d["compute"]) // (1024 * 1024) for d in dev_rows) + 1024
        if h_mib < 0 or h_mib + 8192 > v_mib - margin:
            pytest.skip("host charge does not fit under the device-forced margin, not device-only")
    finally:
        probe.stop()

    server = _router(monkeypatch, tmp_path, models_max=2, margin=margin)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\ncache-ram = 0\n")
    server.start()

    # nothing running + device deficit only: the loading-anyway bypass survives
    assert _chat(server, conv="bypass").status_code == 200
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1


# Pin 3: a Host deficit with a running replica must NOT take the new permanent-denial
# path: it queues and the eviction machinery resolves it. The margin is tuned from a
# probe run so the deficit is real before the eviction; after it, the victim's freed
# RSS covers the charge. With
#   margin = B - h_req - slack  (B = MemAvailable baseline, slack in [0, R_v))
# the deficit at admission is R_v - slack and the post-eviction fit has slack of
# tolerance, so slack = R_v / 2 centers both on zero drift. The tiny cached test
# models leave R_v at single-digit MiB, where that window is narrower than normal
# MemAvailable drift: there the test falls back to the deterministic relaxation and
# pins only the routing (queued, eviction attempted, no permanent host-memory denial),
# flagged as environment-limited resolution.

def test_host_deficit_running_replica_not_denied(monkeypatch, tmp_path):
    # probe: the victim child's anon RSS and the host rows
    probe = _router(monkeypatch, tmp_path, models_max=4, margin=1)
    probe.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\ncache-ram = 0\n\n[{MODEL_B}]\ncache-ram = 0\n")
    probe.start()
    try:
        assert _chat(probe, model=MODEL_B, conv="v").status_code == 200
        mem_victim = _wait_memory_settled(probe, MODEL_B)  # victim: the smaller host row
        mem_req    = _wait_memory_settled(probe, MODEL_A)  # requester: the bigger host row
        h_req = _host_row_mib(mem_req)
        assert h_req >= 0, "host row missing from the measurement"
        victim_pids = [p for p in _child_pids(probe.process.pid) if "stories260K" in _child_cmdline(p)]
        assert victim_pids, "victim child not found"
        r_victim = _proc_rss_anon_mib(victim_pids[0])
    finally:
        probe.stop()

    # read MemAvailable after the probe children exited: their death would otherwise
    # bump it by ~R and erase the deficit the margin is tuned for
    time.sleep(0.5)
    b_mib = _mem_available_mib()

    preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\ncache-ram = 0\n\n[{MODEL_B}]\ncache-ram = 0\n")

    if r_victim < 64:
        # environment-limited: R too small to tune a resolvable deficit. Pin the
        # routing instead: with something running the deficit queues and evicts,
        # it never takes the permanent first-spawn denial path. The requester gets
        # a huge per-model cache-ram so its deficit is deterministic (~GBs); the
        # victim loads under margin=1 first. After the eviction empties the host,
        # the final 503 may be the queue timeout or the (legitimate) post-eviction
        # nothing-running denial; both are fine, the routing is what is pinned.
        server = _router(monkeypatch, tmp_path, models_max=4, margin=1, queue_timeout=5)
        server.models_preset = _write_preset(tmp_path, "dupe2.ini",
            f"[{MODEL_A}]\ncache-ram = 100000\n\n[{MODEL_B}]\ncache-ram = 0\n")
        server.start()

        assert _chat(server, model=MODEL_B, conv="victim").status_code == 200

        queued = _Bg(lambda: _chat(server, model=MODEL_A, conv="req")).start()
        time.sleep(0.5)
        assert queued.done_at == 0.0, "the requester was not queued behind the host deficit"

        queued.join(timeout=60)
        assert queued.error is None
        assert queued.result.status_code == 503
        assert _metric_sum(_metrics(server), "router_replica_evicted_total") == 1, \
            "the host deficit did not reach the eviction path"
        return

    # tunable window: deficit R_v/2 before the eviction, R_v/2 of fit tolerance after
    slack = max(1, r_victim // 2)
    margin = max(1, b_mib - h_req - slack)

    server = _router(monkeypatch, tmp_path, models_max=4, margin=margin)
    server.models_preset = preset
    server.start()

    assert _chat(server, model=MODEL_B, conv="victim").status_code == 200

    queued = _Bg(lambda: _chat(server, model=MODEL_A, conv="req")).start()
    queued.join(timeout=90)
    queued.assert_ok("requester behind the host deficit")

    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_evicted_total") == 1, \
        "the host deficit was not resolved by evicting the LRU replica"
    assert _metric_sum(metrics, "router_replica_spawned_total") == 2

# Pin 4: MemAvailable unreadable + a model with a host charge: new admissions are
# deferred (parked and retried), not denied; the running replica keeps serving;
# the admission recovers once the accounting is readable again.

_MEMINFO_SHIM_C = r"""
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <errno.h>

typedef FILE *(*fopen_t)(const char *, const char *);

FILE *fopen(const char *path, const char *mode) {
    static fopen_t real_fopen = NULL;
    if (real_fopen == NULL) {
        real_fopen = (fopen_t) dlsym(RTLD_NEXT, "fopen");
    }
    if (path != NULL && strstr(path, "/proc/meminfo") != NULL) {
        const char *flag = getenv("MEMINFO_DOWN_FLAG");
        if (flag != NULL && access(flag, F_OK) == 0) {
            errno = ENOENT;
            return NULL;
        }
    }
    return real_fopen(path, mode);
}
"""


def _build_meminfo_shim(tmp_path):
    src = tmp_path / "meminfo_shim.c"
    so  = tmp_path / "meminfo_shim.so"
    src.write_text(_MEMINFO_SHIM_C)
    r = subprocess.run(["gcc", "-shared", "-fPIC", "-O1", "-o", str(so), str(src)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        pytest.skip(f"no usable gcc for the meminfo shim: {r.stderr}")
    return str(so)


def test_host_accounting_unreadable_defers_and_recovers(monkeypatch, tmp_path):
    shim = _build_meminfo_shim(tmp_path)
    flag = tmp_path / "meminfo_down"
    server = _router(monkeypatch, tmp_path, models_max=2, margin=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini",
        f"[{MODEL_A}]\ncache-ram = 0\n\n[{MODEL_B}]\ncache-ram = 0\n")
    server.extra_env = {"LD_PRELOAD": shim, "MEMINFO_DOWN_FLAG": str(flag)}
    server.start()

    assert _chat(server, conv="a").status_code == 200  # accounting readable: loads
    _wait_memory_settled(server, MODEL_B)

    flag.write_text("down")
    try:
        parked = _Bg(lambda: _chat(server, model=MODEL_B, conv="b")).start()
        time.sleep(4)
        assert parked.done_at == 0.0, \
            "the admission completed while host accounting was unreadable (not deferred): " \
            + (f"{parked.result.status_code} {json.dumps(parked.result.body)[:300]}" if parked.result is not None else repr(parked.error))
        assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1, \
            "a deferred admission spawned a replica"
        assert _metric_sum(_metrics(server), "router_replica_evicted_total") == 0, \
            "eviction ran while host accounting was unreadable"

        # the running replica keeps serving
        assert _chat(server, conv="a2").status_code == 200
    finally:
        flag.unlink(missing_ok=True)

    parked.join(timeout=60)
    parked.assert_ok("deferred admission after recovery")
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_spawned_total") == 2
    assert _metric_sum(metrics, "router_replica_evicted_total") == 0


# Pin 5 (zero host charge unaffected by an accounting failure) is not pinnable on a
# CPU-only host: every measured model pays a positive host row, and the zero-charge case
# (failed measurement) cannot be forced without also breaking the instance load. Needs a
# debug seam (e.g. force host charge 0 or fail the measurement for one model). Reported
# as a seam request instead.


# ---------------------------------------------------------------------------
# sleep pins (6b7004d122)


# Pin 6: a router-forced sleep reaches SLEEPING in the child even though the
# child's autonomous sleep is disabled (the default, -1)

def test_forced_sleep_reaches_sleeping(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2, sleep_idle_seconds=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 1\n")
    server.start()

    assert _chat(server, conv="idle").status_code == 200
    state = _wait_until(lambda: _rep_state(server, MODEL_A, 0) == STATUS_SLEEPING, timeout=30)
    assert state, "the child never reached SLEEPING on the router command"
    assert _metric_sum(_metrics(server), "router_replica_spawned_total") == 1


# Pin 7: the episode closes on the SLEEPING status, not on the command receipt:
# after SLEEPING no further command is sent, not even one retry window later.
# (Receipt-vs-status closure is not separately observable without a child that
# acks the command but never sleeps; see the report.)

def test_no_more_sends_after_sleeping(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=2, sleep_idle_seconds=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 1\n")
    server.start()

    assert _chat(server, conv="idle").status_code == 200
    assert _wait_until(lambda: _rep_state(server, MODEL_A, 0) == STATUS_SLEEPING, timeout=30), \
        "the child never reached SLEEPING"
    sent = _metric_sum(_metrics(server), "router_replica_sleep_forced_total")
    assert sent == 1, f"expected one command per episode, sent {sent}"

    # more than one retry window (SLEEP_RETRY_MS = 10 s) after completion
    time.sleep(12)
    metrics = _metrics(server)
    assert _metric_sum(metrics, "router_replica_sleep_forced_total") == sent, \
        "the episode kept sending after the SLEEPING status closed it"
    assert _rep_state(server, MODEL_A, 0) == STATUS_SLEEPING


# Pin 8: new work cancels a pending router-forced sleep and the router episode
# reopens on the new idle period: one send per idle period, and no global
# cooldown suppresses the second send (the pre-fix 30 s cooldown would)

def test_new_work_cancels_pending_sleep_and_episode_reopens(monkeypatch, tmp_path):
    # idle 3 s: after the second request completes, a stale un-cancelled
    # req_sleep_now would sleep within ~1 s, the router's next send is ~3 s out
    server = _router(monkeypatch, tmp_path, models_max=2, sleep_idle_seconds=3)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 1\n")
    server.start()

    assert _chat(server, conv="x").status_code == 200
    assert _wait_until(lambda: _metric_sum(_metrics(server), "router_replica_sleep_forced_total") >= 1,
                       timeout=30), "the router never sent the forced sleep"

    # land new work right on the pending command
    second = _Bg(lambda: _tokenize(server, conv="x", timeout=120)).start()
    second.join(timeout=60)
    second.assert_ok("request during the pending sleep")

    # the served replica stays awake: a stale req_sleep_now would have slept it
    # within ~1 s of completion, while the router's next send is ~3 s out
    time.sleep(max(0.0, second.done_at + 2.0 - time.time()))
    assert _rep_state(server, MODEL_A, 0) == STATUS_LOADED, \
        "the replica slept on a stale sleep request instead of staying awake after new work"

    # the episode reopens on the new idle period: a second send, well within the
    # pre-fix 30 s cooldown of the first one
    assert _wait_until(lambda: (
        _metric_sum(_metrics(server), "router_replica_sleep_forced_total") >= 2
        and _rep_state(server, MODEL_A, 0) == STATUS_SLEEPING), timeout=30), \
        "the router did not reopen the sleep episode on the new idle period"


# Pin 9 (stale-ack rejection; the 3-send / 10 s bounded retry) is not pinnable
# here: it needs a child that receives the command but never acks it, and no
# debug seam for that exists. Reported as a seam request instead.


# Pin 10: a busy replica is not slept (req_count != 0 skip): the idle sibling
# sleeps while the busy one serves, and the busy one is not destroyed mid-request

def test_busy_replica_is_not_slept(monkeypatch, tmp_path):
    server = _router(monkeypatch, tmp_path, models_max=4, sleep_idle_seconds=1)
    server.models_preset = _write_preset(tmp_path, "dupe.ini", f"[{MODEL_A}]\nmodel-dupe-max = 2\n")
    server.start()

    # both replicas load in parallel
    b0 = _Bg(lambda: _chat(server, conv="a")).start()
    b1 = _Bg(lambda: _chat(server, conv="b")).start()
    b0.join(timeout=60)
    b0.assert_ok("session a")

    # start the busy window within 1 s of replica 0 going idle, so the router's
    # next forced-sleep send lands while req_count > 0 and must be skipped
    busy = _Bg(lambda: _tokenize(server, conv="a", timeout=120)).start()
    time.sleep(0.5)
    assert _rep_state(server, MODEL_A, 0) == STATUS_LOADED, \
        "the busy replica was slept or destroyed mid-request"

    b1.join(timeout=60)
    b1.assert_ok("session b")
    busy.join(timeout=60)
    busy.assert_ok("request on the busy replica")

    # the idle sibling sleeps, and once idle the previously busy replica sleeps too:
    # the skip was the busy state, not a permanent exclusion
    assert _wait_until(lambda: _rep_state(server, MODEL_A, 1) == STATUS_SLEEPING, timeout=15), \
        "the idle replica was not slept"
    assert _wait_until(lambda: _rep_state(server, MODEL_A, 0) == STATUS_SLEEPING, timeout=20), \
        "the replica never slept once idle"