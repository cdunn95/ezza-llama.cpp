import glob
import os
import shutil
import struct
import tempfile
import threading
import time

import requests

import pytest
from utils import *

server = ServerPreset.tinyllama2()

cache_dir: str = ""

TAG_DISK_LOAD = "__TEST_TAG_PROMPT_CACHE_DISK_LOAD__"

# the token ids fit the small vocab of the test model
PROMPT_A = [10 + i for i in range(200)]
PROMPT_B = [300 + i for i in range(200)]


def read_log() -> str:
    with open(server.log_path) as f:
        return f.read()


def cache_files() -> list[str]:
    return sorted(glob.glob(os.path.join(cache_dir, "*.cache")))


def process_prompt(prompt, srv=None, **kwargs):
    srv = srv or server
    res = srv.make_request("POST", "/completion", data={
        "prompt": prompt,
        "n_predict": 0,
        "cache_prompt": True,
        **kwargs,
    })
    assert res.status_code == 200, res.body
    return res.body["timings"]


def wait_for_cache_files(n, timeout_seconds: float = 10.0) -> bool:
    for _ in range(int(timeout_seconds * 20)):
        if len(cache_files()) >= n:
            return True
        time.sleep(0.05)
    return len(cache_files()) >= n


def wait_for_metric(name: str, threshold: float, srv=None, timeout_seconds: float = 10.0) -> bool:
    for _ in range(int(timeout_seconds * 20)):
        if get_metric(name, srv=srv) >= threshold:
            return True
        time.sleep(0.05)
    return get_metric(name, srv=srv) >= threshold


def get_metric(name: str, srv=None) -> float:
    srv = srv or server
    res = srv.make_request("GET", "/metrics")
    assert res.status_code == 200
    for line in res.body.splitlines():
        if line.startswith(f"llamacpp:prompt_cache_disk_{name} "):
            return float(line.split(" ")[1])
    raise AssertionError(f"metric not found: {name}")


def create_server_preset(preset):
    global server, cache_dir
    cache_dir = tempfile.mkdtemp(prefix="llama_cache_disk_")
    server = preset
    server.n_slots = 1
    server.n_ctx = 512
    server.temperature = 0.0
    server.debug = True
    server.server_metrics = True
    server.cache_disk = cache_dir
    # write immediately, the tests assert file counts without waiting for the idle gate
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0"}
    fd, server.log_path = tempfile.mkstemp(suffix=".log")
    os.close(fd)


@pytest.fixture(autouse=True)
def create_server():
    create_server_preset(ServerPreset.tinyllama2())
    yield
    # stop before the directory is removed, the writers would fail with ENOENT
    for s in list(server_instances):
        s.stop()
    shutil.rmtree(cache_dir, ignore_errors=True)


def test_cache_disk_restart():
    server.start()
    process_prompt(PROMPT_A)
    assert len(cache_files()) == 0

    # the state of the idle slot is saved on shutdown
    server.stop()
    assert len(cache_files()) == 1

    server.start()
    timings = process_prompt(PROMPT_A + [7, 8, 9])
    assert TAG_DISK_LOAD in read_log()
    assert timings["cache_n"] == len(PROMPT_A)
    assert timings["prompt_n"] == 3

    file_size = os.path.getsize(cache_files()[0])
    assert get_metric("loads_total") == 1
    assert get_metric("load_bytes_total") == file_size
    assert get_metric("saves_total") == 0
    assert get_metric("files") == 1
    assert get_metric("bytes") == file_size

    # the longer prompt replaces its prefix on disk
    server.stop()
    assert len(cache_files()) == 1


def test_cache_disk_partial_match():
    server.start()
    process_prompt(PROMPT_A)
    server.stop()

    server.start()
    timings = process_prompt(PROMPT_A[:150] + PROMPT_B[:50])
    assert TAG_DISK_LOAD in read_log()
    assert timings["cache_n"] == 150
    assert timings["prompt_n"] == 50

    server.stop()
    assert len(cache_files()) == 2


def test_cache_disk_similar_slot():
    # the gain gate: a disk entry is loaded only if it matches more than the best
    # RAM/slot match by more than LLAMA_PERSISTENT_KV_MIN_TOKENS tokens
    prompt_c = PROMPT_A[:119] + PROMPT_B[:81]

    server.start()
    process_prompt(prompt_c)
    server.stop()
    assert len(cache_files()) == 1

    # the boundary: the slot holds 119 tokens, the disk entry matches all of prompt_c,
    # the gain of 119 on the first request is not over the threshold of 120; the 119
    # token priming state is below the save gate, no second file is written
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "LLAMA_PERSISTENT_KV_MIN_TOKENS": "120"}
    server.start()
    timings = process_prompt(prompt_c[:119])
    assert timings["cache_n"] == 0
    assert TAG_DISK_LOAD not in read_log()
    # the slot match of 119 leaves a gain of 81, below the gate
    timings = process_prompt(prompt_c)
    assert timings["cache_n"] == 119
    assert timings["prompt_n"] == 81
    assert TAG_DISK_LOAD not in read_log()
    server.stop()

    # the same entries are loaded when the gain is over the gate, a full hit reports
    # one token less than the matched length
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "LLAMA_PERSISTENT_KV_MIN_TOKENS": "50"}
    server.start()
    timings = process_prompt(prompt_c)
    assert TAG_DISK_LOAD in read_log()
    assert timings["cache_n"] == 199
    assert timings["prompt_n"] == 1
    server.stop()


def test_cache_disk_min_tokens():
    # the save gate: a prompt shorter than the threshold is not saved
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "LLAMA_PERSISTENT_KV_MIN_TOKENS": str(len(PROMPT_A) + 1)}
    server.start()
    process_prompt(PROMPT_A)
    server.stop()
    assert len(cache_files()) == 0


def test_cache_disk_no_match():
    server.start()
    process_prompt(PROMPT_A)
    server.stop()

    server.start()
    timings = process_prompt(PROMPT_B)
    assert TAG_DISK_LOAD not in read_log()
    assert timings["cache_n"] == 0


def test_cache_disk_ram_first():
    server.start()
    process_prompt(PROMPT_A)

    # PROMPT_A goes to the RAM cache, nothing is written while the server runs
    process_prompt(PROMPT_B)
    assert len(cache_files()) == 0

    timings = process_prompt(PROMPT_A)
    assert TAG_DISK_LOAD not in read_log()
    assert timings["cache_n"] > 0


def test_cache_disk_ram_eviction():
    # the RAM cache has room for one of the two states
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A)
    assert wait_for_metric("saves_total", 1)
    time.sleep(0.5)
    assert len(cache_files()) >= 1
    assert get_metric("saves_total") == len(cache_files())

    # large values are not rounded
    size_saved = sum(os.path.getsize(f) for f in cache_files())
    assert size_saved > 1000000
    assert get_metric("save_bytes_total") == size_saved
    assert get_metric("loads_total") == 0


def test_cache_disk_skip_metrics():
    server.cache_ram = 2
    server.n_ctx = 2048
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "LLAMA_PERSISTENT_KV_MIN_TOKENS": "2048"}
    server.start()
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A)
    assert wait_for_metric('skips_total{reason="min_tokens"}', 1)
    assert get_metric('skips_total{reason="quota"}') == 0
    assert get_metric('skips_total{reason="lora"}') == 0
    assert len(cache_files()) == 0


def test_cache_disk_broken_file():
    server.start()
    process_prompt(PROMPT_A)
    server.stop()

    files = cache_files()
    assert len(files) == 1
    with open(files[0], "r+b") as f:
        f.truncate(os.path.getsize(files[0]) - 16)

    server.start()
    timings = process_prompt(PROMPT_A)
    assert timings["cache_n"] == 0
    assert files[0] not in cache_files()


def test_cache_disk_crc_error():
    server.start()
    process_prompt(PROMPT_A)
    server.stop()

    files = cache_files()
    assert len(files) == 1

    # a flipped payload byte is caught by the section CRC
    with open(files[0], "r+b") as f:
        f.seek(500)
        b = f.read(1)
        f.seek(500)
        f.write(bytes([b[0] ^ 0xff]))

    server.start()
    timings = process_prompt(PROMPT_A)
    assert timings["cache_n"] == 0
    assert files[0] not in cache_files()
    assert get_metric("crc_errors_total") >= 1


def test_cache_disk_shared_dir():
    # two servers with different models use the same directory
    other = ServerPreset.stories15m_moe()
    other.server_port = server.server_port + 1
    other.n_slots = 1
    other.n_ctx = 512
    other.cache_disk = cache_dir
    other.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0"}

    server.start()
    other.start()
    process_prompt(PROMPT_A)
    process_prompt(PROMPT_B, srv=other)
    other.stop()
    server.stop()
    assert len(cache_files()) == 2

    # each server finds its own prompt
    server.start()
    timings = process_prompt(PROMPT_A)
    assert TAG_DISK_LOAD in read_log()
    assert timings["cache_n"] == len(PROMPT_A) - 1
    assert get_metric("files") == 2


def test_cache_disk_lora():
    create_server_preset(ServerPreset.stories15m_moe())
    server.lora_files = [download_file("https://huggingface.co/ggml-org-dev/stories15M_MOE/resolve/main/moe_shakespeare15M.gguf")]
    server.start()

    # a state made with another lora config is not saved
    process_prompt(PROMPT_A, lora=[{"id": 0, "scale": 0.5}])
    server.stop()
    assert len(cache_files()) == 0

    server.start()
    process_prompt(PROMPT_A)
    server.stop()
    assert len(cache_files()) == 1


def test_cache_disk_async():
    # the writer is idle-gated, the queued writes only land on stop
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "60"}
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    assert len(cache_files()) == 0

    server.stop()
    assert len(cache_files()) >= 1


def test_cache_disk_budget():
    # the size limit is global over the directory, both servers account for all files
    limit_mib = 2

    other = ServerPreset.stories15m_moe()
    other.server_port = server.server_port + 1
    other.n_slots = 1
    other.n_ctx = 2048
    other.cache_ram = 2
    other.server_metrics = True
    other.cache_disk = cache_dir
    other.cache_disk_max_size = limit_mib
    other.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0"}

    server.n_ctx = 2048
    server.cache_ram = 2
    server.cache_disk_max_size = limit_mib

    server.start()
    other.start()
    # each pair of prompts evicts the previous state to disk, the last prompt never saves
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    # stories15M_MOE has n_ctx_train = 256, it only takes the short prompts
    process_prompt(PROMPT_A, srv=other)
    process_prompt(PROMPT_B, srv=other)

    # the janitor evicts once the directory passes the limit, the writes are async
    assert wait_for_metric("evictions_total", 1), "no disk eviction on the main server"

    evictions = get_metric("evictions_total") + get_metric("evictions_total", srv=other)
    assert evictions > 0

    other.stop()
    server.stop()

    # the enforcement is approximate under concurrency, one file of overshoot per process is allowed
    limit = limit_mib * 1024 * 1024
    total = sum(os.path.getsize(f) for f in cache_files())
    assert total <= limit + limit // 2


def test_cache_disk_ttl():
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "LLAMA_PERSISTENT_KV_TTL_SECONDS": "1"}
    # a state is saved to disk only when the next task evicts it from the 2 MiB RAM cache,
    # the last prompt never triggers a save, so one extra prompt is sent
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()

    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9)

    assert wait_for_cache_files(1)
    files_a = set(cache_files())
    assert len(files_a) == 1

    time.sleep(2)

    # the next write wakes the janitor, the aged file is deleted; a distinct prompt
    # avoids overwriting an existing file under the same content hash
    process_prompt(PROMPT_B * 9 + [7])
    for _ in range(200):
        files_now = cache_files()
        if len(files_now) == 1 and files_now[0] not in files_a:
            break
        time.sleep(0.05)

    assert len(cache_files()) == 1
    assert cache_files()[0] not in files_a

    server.stop()


def test_cache_disk_sweep_identity_same_shape():
    # two prompts of the same shape (same token count, no checkpoints) must both be
    # saved: the sweep signature is the token hash, not the shape
    server.start()

    process_prompt(PROMPT_A)
    assert wait_for_cache_files(1, timeout_seconds=30)

    process_prompt(PROMPT_B)
    assert wait_for_cache_files(2, timeout_seconds=30)

    server.stop()


def test_cache_disk_dropped_save_retried():
    # a save over the staging budget is dropped and the sweep retries it: the drop
    # counter grows while the state stays in the RAM cache, no file is committed
    server.extra_env = {**server.extra_env, "LLAMA_PERSISTENT_KV_RAM_MB": "1"}
    server.n_ctx = 2048
    server.cache_ram = 2
    server.start()

    process_prompt(PROMPT_A * 9)

    # the sweep that retries the dropped save runs on the serving loop's idle tick;
    # dense /metrics polling would starve it, so wait idle and sample once
    time.sleep(3)
    assert get_metric("drops_total") >= 1
    drops_before = get_metric("drops_total")

    time.sleep(12)  # at least two more sweeps

    assert get_metric("drops_total") > drops_before
    assert len(cache_files()) == 0

    server.stop()


def scrape_hammer(stop: threading.Event) -> threading.Thread:
    # dense /metrics polling: keeps the queue loop busy so the idle tick never fires
    def hammer():
        url = server.make_url("/metrics")
        while not stop.is_set():
            try:
                requests.get(url, timeout=5)
            except requests.RequestException:
                pass

    th = threading.Thread(target=hammer, daemon=True)
    th.start()
    return th


def test_cache_disk_kv_sweep_under_continuous_load():
    # the new-KV sweep trigger is keyed on inference activity, not the idle tick:
    # dense /metrics polling must not starve it, deferrals are not drops
    server.extra_env = {**server.extra_env, "KV_THREADS": "2"}
    server.start()

    process_prompt(PROMPT_A)

    stop = threading.Event()
    th = scrape_hammer(stop)
    try:
        assert wait_for_cache_files(1, timeout_seconds=30)
        assert get_metric("drops_total") == 0
    finally:
        stop.set()
        th.join()

    server.stop()


def test_cache_disk_kv_sweep_starvation_legacy_control():
    # control: without the new-KV vars the sweep runs on the idle tick only, dense
    # /metrics polling starves it; the saves resume once the polling stops
    server.start()

    process_prompt(PROMPT_A)

    stop = threading.Event()
    th = scrape_hammer(stop)
    try:
        time.sleep(6)
        assert len(cache_files()) == 0
    finally:
        stop.set()
        th.join()

    assert wait_for_cache_files(1, timeout_seconds=30)

    server.stop()


# the writer names its tmp files "{name}.cache.{pid}.{serial}.tmp": an aged one from a
# killed writer must be recognized as a tmp and cleaned by the next refresh

def test_cache_disk_stale_serial_tmp_cleaned():
    server.start()
    process_prompt(PROMPT_A)
    assert wait_for_cache_files(1)

    stale = os.path.join(cache_dir,
        "0123456789abcdef-0123456789abcdef0123456789abcdef.cache.999999.0.tmp")
    with open(stale, "wb") as f:
        f.write(b"x")
    old = time.time() - 30
    os.utime(stale, (old, old))

    process_prompt(PROMPT_B)  # a write wakes the batch, the refresh scans the directory
    for _ in range(200):
        if not os.path.exists(stale):
            break
        time.sleep(0.05)

    assert not os.path.exists(stale), "the aged .{pid}.{serial}.tmp survived the refresh"

    server.stop()


# the TTL eviction must also fire from the dedup-skip path, it must not starve
# under a dedup-heavy churn workload

def test_cache_disk_ttl_fires_when_writes_dedup():
    server.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0", "LLAMA_PERSISTENT_KV_TTL_SECONDS": "1"}
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()

    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9)  # the evicted A is saved
    assert wait_for_cache_files(1)
    files_a = set(cache_files())

    time.sleep(2)  # age the file past the TTL

    # the churn may dedup-skip some rewrites; the dedup-skip path still runs the
    # janitor, the aged file is evicted
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9)
    for _ in range(200):
        if not (files_a & set(cache_files())):
            break
        time.sleep(0.05)

    assert not (files_a & set(cache_files())), "the TTL eviction starved under dedup-skipped writes"

    server.stop()


# a fresh process indexes the fingerprint CRCs from the file header: saving the same
# state again dedup-skips the rewrite instead of amplifying the writes

def test_cache_disk_cross_process_dedup():
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()

    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9)  # the evicted A is saved
    assert wait_for_cache_files(2)  # both saves land before the restart
    server.stop()

    server.start()  # a fresh process: no in-memory fingerprint, the header is indexed at the refresh
    process_prompt(PROMPT_A * 9)  # loaded from disk
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9)

    # sparse polling: dense /metrics scraping starves the sweep that runs the saves
    deadline = time.time() + 20
    while time.time() < deadline and get_metric("writes_dedup_total") < 1:
        time.sleep(1)

    assert get_metric("writes_dedup_total") >= 1, \
        "the identical cross-process save was not dedup-skipped"

    server.stop()


# a failed restore leaves no reusable entry behind: the second hit is a clean miss
# and the server keeps serving

def test_cache_disk_broken_restore_no_reuse():
    server.start()
    process_prompt(PROMPT_A)
    server.stop()

    files = cache_files()
    assert len(files) == 1
    with open(files[0], "r+b") as f:
        f.truncate(os.path.getsize(files[0]) - 16)

    server.start()
    timings = process_prompt(PROMPT_A)
    assert timings["cache_n"] == 0
    assert files[0] not in cache_files()

    # the second hit must not crash: the state refilled the RAM cache, nothing is
    # restored from the broken entry
    timings = process_prompt(PROMPT_A)
    assert timings["cache_n"] > 0
    assert TAG_DISK_LOAD not in read_log()

    # the server stays usable
    process_prompt(PROMPT_B)
    server.stop()


# a state saved with a draft model must not restore without a draft ctx: the entry
# is skipped cleanly, no crash, and the server stays usable

def test_cache_disk_draft_not_restored_without_draft():
    create_server_preset(ServerPreset.stories15m_moe())
    server.model_draft = download_file("https://huggingface.co/ggml-org-dev/tiny-llamas/resolve/main/stories15M-q4_0.gguf")
    server.spec_type = "draft-simple"
    server.fa = "off"
    server.start()
    process_prompt(PROMPT_A)
    server.stop()
    assert len(cache_files()) == 1

    server.model_draft = None
    server.spec_type = None
    server.start()
    timings = process_prompt(PROMPT_A)
    assert timings["cache_n"] == 0
    assert TAG_DISK_LOAD not in read_log()

    # the server stays usable
    timings = process_prompt(PROMPT_B)
    assert timings["cache_n"] == 0
    server.stop()


# a job dropped from the full write queue must not block future saves of the same
# prompt: the queue-full path frees the identity of the evicted job

def test_cache_disk_queue_eviction_still_savable():
    server.extra_env = {
        "LLAMA_PERSISTENT_KV_IDLE_SECONDS": "60",
        "LLAMA_PERSISTENT_KV_RAM_MB": "2",
    }
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()

    # the states (about 1.1 MiB each) do not fit the 2 MiB staging budget together,
    # the oldest job is evicted
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9 + [7])

    # the evicted prompt is savable again
    process_prompt(PROMPT_A * 9)
    server.stop()

    assert len(cache_files()) >= 1


# a failed write evicts nothing: the janitor runs before the rename for the TTL only,
# the quota eviction happens after a successful rename

def test_cache_disk_failed_write_keeps_entries():
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    server.stop()
    assert len(cache_files()) == 2

    # every write fails: the free disk space is below the minimum
    server.extra_env = {
        "LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0",
        "LLAMA_PERSISTENT_KV_MIN_FREE_MB": "10000000",
    }
    # the limit stays above one state (about 1.1 MiB) so the job passes the quota
    # check, the two committed files (about 2.2 MiB) keep the directory over quota
    server.cache_disk_max_size = 2
    server.start()
    # the third prompt evicts a state and queues a save that cannot write
    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    process_prompt(PROMPT_A * 9 + [7])

    assert wait_for_metric("drops_total", 1)
    assert get_metric("evictions_total") == 0
    assert len(cache_files()) == 2

    # the server stays usable
    process_prompt(PROMPT_A)
    server.stop()


# a write-idle server finds an entry committed by another server within one request,
# the miss re-scans the directory

def test_cache_disk_refresh_on_miss():
    other = ServerPreset.tinyllama2()
    other.server_port = server.server_port + 1
    other.n_slots = 1
    other.n_ctx = 512
    other.temperature = 0.0
    other.debug = True
    other.cache_disk = cache_dir
    other.extra_env = {"LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0"}
    fd, other.log_path = tempfile.mkstemp(suffix=".log")
    os.close(fd)

    server.start()
    other.start()
    process_prompt(PROMPT_A)
    server.stop()  # the entry is committed while other stays running and write-idle
    assert len(cache_files()) == 1

    res = other.make_request("POST", "/completion", data={"prompt": PROMPT_A, "n_predict": 0, "cache_prompt": True})
    assert res.status_code == 200
    # a full hit reports one token less than the matched length
    assert res.body["timings"]["cache_n"] == len(PROMPT_A) - 1
    with open(other.log_path) as f:
        assert TAG_DISK_LOAD in f.read()

    other.stop()


# a transient write failure is retried and dropped, the final drop clears the sweep
# signature so the next sweep re-extracts the state and the drop counter grows again

def test_cache_disk_write_failure_retry_then_drop():
    server.extra_env = {
        "LLAMA_PERSISTENT_KV_IDLE_SECONDS": "0",
        "LLAMA_PERSISTENT_KV_MIN_FREE_MB": "10000000",
    }
    server.cache_ram = 2
    server.n_ctx = 2048
    server.start()

    process_prompt(PROMPT_A * 9)
    process_prompt(PROMPT_B * 9)
    # the third prompt evicts a state and queues a save that cannot write
    process_prompt(PROMPT_A * 9 + [7])

    assert wait_for_metric("drops_total", 1)
    drops_before = get_metric("drops_total")

    # the inference activity drives the sweep, each round re-extracts and re-drops
    for _ in range(6):
        process_prompt(PROMPT_A)
        time.sleep(2)

    assert get_metric("drops_total") > drops_before
    assert len(cache_files()) == 0

    # the server stays usable
    process_prompt(PROMPT_A)
    server.stop()


def read_cache_header(path) -> tuple:
    with open(path, "rb") as f:
        head = f.read(72)
    return struct.unpack_from("<IIQQQQQQ", head)


# the saved file keeps only the filtered checkpoint subset (the current task and the
# user-message checkpoints), not every checkpoint of the processing

def test_cache_disk_checkpoint_filter():
    create_server_preset(ServerPreset.small_test())
    server.kv_unified = True
    server.no_mmproj = True
    server.n_ubatch = 128
    server.n_ctx = 1024

    prompt = [100 + i for i in range(512)]
    server.start()
    process_prompt(prompt)
    server.stop()

    files = cache_files()
    assert len(files) == 1
    magic, version, n_tokens, n_checkpoints = read_cache_header(files[0])[:4]
    assert magic == 0x48434143
    assert n_tokens == len(prompt)
    # 512 tokens over 128-token ubatches would save every checkpoint unfiltered,
    # the filter keeps a small subset
    assert 1 <= n_checkpoints <= 2

    # the filtered subset is enough for a near-exact reload: the last few tokens
    # are recomputed, the rest comes from the disk state
    server.start()
    timings = process_prompt(prompt)
    assert TAG_DISK_LOAD in read_log()
    assert timings["cache_n"] >= 500
    server.stop()
