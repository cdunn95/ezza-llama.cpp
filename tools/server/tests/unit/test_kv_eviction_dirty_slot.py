#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Dirty-slot fall-through under the M7 KV handoff config.

The invariant pinned as a deferred comment in tests/test-server-component.cpp:
a slot reset that skips the save while a handoff claim is active must not
discard the dirty slot's state, the fall-through is the dispatch save, the
slot's next dispatch runs update_prompt_cache -> prompt_save, and under RAM
pressure the alloc evicts the previous state to disk (pop_oldest move-save).

Pinned here: under the new-KV config (KV_THREADS=2, handoff sweep active)
with a tight RAM budget, a dirty slot's state is move-saved by the next
dispatch's alloc overflow, the file lands, and no save is dropped.

Impractical sub-case, documented not pinned: the reset itself cannot be
triggered deterministically at the integration level. on_slot_reset fires only
from the router's slot-reset command (CMD_ROUTER_TO_CHILD_SLOT_RESET), and
landing it inside the handoff claim window is a millisecond-scale race with no
deterministic window extender (the handoff runs to completion in milliseconds
and no permit/job configuration reliably holds it longer). The reset-skip
losslessness (sig-tracked slots covered by the handoff) is pinned at the
component level by test_kv_handoff_claim; the fall-through leg is what this
file pins.
"""

import glob
import os
import shutil
import tempfile
import time

import pytest

from utils import *

server = ServerPreset.tinyllama2()
cache_dir = ""

PROMPT_A = [10 + i for i in range(200)]
PROMPT_B = [300 + i for i in range(200)]


def cache_files():
    return sorted(glob.glob(os.path.join(cache_dir, "*.cache")))


def process_prompt(prompt):
    res = server.make_request("POST", "/completion", data={
        "prompt": prompt,
        "n_predict": 0,
        "cache_prompt": True,
    })
    assert res.status_code == 200, res.body


def get_metric(name):
    res = server.make_request("GET", "/metrics")
    assert res.status_code == 200
    for line in res.body.splitlines():
        if line.startswith(f"llamacpp:prompt_cache_disk_{name} "):
            return float(line.split(" ")[1])
    raise AssertionError(f"metric not found: {name}")


def wait_for_files(n, timeout_seconds):
    for _ in range(int(timeout_seconds * 20)):
        if len(cache_files()) >= n:
            return True
        time.sleep(0.05)
    return len(cache_files()) >= n


@pytest.fixture(autouse=True)
def create_server():
    global server, cache_dir
    server = ServerPreset.tinyllama2()
    cache_dir = tempfile.mkdtemp(prefix="llama_cache_disk_kv_dirty_")
    server.n_slots = 1
    server.n_ctx = 2048
    server.temperature = 0.0
    server.server_metrics = True
    server.cache_disk = cache_dir
    # the 2 MiB RAM budget fits one 1800-token state but not two
    server.cache_ram = 2
    # write immediately, the new-KV sweep handoff path is the config under test
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "KV_THREADS": "2"}
    yield
    # stop before the directory is removed, the writers would fail with ENOENT
    for s in list(server_instances):
        s.stop()
    shutil.rmtree(cache_dir, ignore_errors=True)


def test_kv_dirty_slot_eviction_move_save():
    server.start()
    process_prompt(PROMPT_A * 9)  # the slot goes dirty with A
    process_prompt(PROMPT_B * 9)  # the dispatch saves A to the RAM cache
    process_prompt(PROMPT_A * 9)  # B's alloc overflows the 2 MiB budget, A is move-saved

    # the last prompt never saves on its own, a third dispatch is required to
    # evict the previous state to disk (see test_cache_disk_ttl)
    assert wait_for_files(1, 10.0), "the dirty slot state was not move-saved"
    assert get_metric("drops_total") == 0
