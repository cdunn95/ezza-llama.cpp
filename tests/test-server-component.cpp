#include "testing.h"

#include "../common/file-lock.h"
#include "../tools/server/server-cache-disk.h"
#include "../tools/server/server-chat.h"
#include "../tools/server/server-common.h"
#include "../tools/server/server-decision.h"
#include "../tools/server/server-models-sched.h"
#include "../tools/server/server-models.h"
#include "../tools/server/server-kv-permit.h"
#include "../tools/server/server-schema.h"
#include "../tools/server/server-slot-sched.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <regex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <cstdio>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// unit tests for server internal components, no model required
// NOTE: end-to-end tests live in tools/server/tests
// see skills/code-review/SKILL.md for more

//
// server_tokens (text only, has_mtmd = false)
//

static void test_server_tokens_basic(testing & t) {
    server_tokens st(llama_tokens{1, 2, 3}, false);
    t.assert_equal("size", (size_t) 3, st.size());
    t.assert_true("not empty", !st.empty());
    t.assert_equal("operator[]", 2, st[1]);

    st.push_back(4);
    t.assert_equal("push_back", (size_t) 4, st.size());
    t.assert_true("get_tokens", st.get_tokens() == llama_tokens({1, 2, 3, 4}));

    st.insert({5, 6});
    t.assert_true("insert appends", st.get_tokens() == llama_tokens({1, 2, 3, 4, 5, 6}));

    st.set_token(0, 9);
    t.assert_equal("set_token", 9, st[0]);

    bool thrown = false;
    try {
        st.push_back(LLAMA_TOKEN_NULL);
    } catch (const std::exception &) {
        thrown = true;
    }
    t.assert_true("push_back(LLAMA_TOKEN_NULL) throws", thrown);
    t.assert_equal("size unchanged after throw", (size_t) 6, st.size());

    st.clear();
    t.assert_true("clear", st.empty());
}

static void test_server_tokens_pos(testing & t) {
    server_tokens st(llama_tokens{1, 2, 3, 4, 5}, false);
    t.assert_equal("pos_next()", (llama_pos) 5, st.pos_next());
    t.assert_equal("pos_next(0)", (llama_pos) 0, st.pos_next(0));
    t.assert_equal("pos_next(3)", (llama_pos) 3, st.pos_next(3));

    t.assert_equal("size_up_to_pos(0)", (size_t) 0, st.size_up_to_pos(0));
    t.assert_equal("size_up_to_pos(3)", (size_t) 3, st.size_up_to_pos(3));
    t.assert_equal("size_up_to_pos clamps", (size_t) 5, st.size_up_to_pos(100));
}

static void test_server_tokens_keep_first(testing & t) {
    server_tokens st(llama_tokens{1, 2, 3, 4, 5}, false);
    st.keep_first(5);
    t.assert_equal("keep all", (size_t) 5, st.size());
    st.keep_first(2);
    t.assert_true("keep 2", st.get_tokens() == llama_tokens({1, 2}));
    st.keep_first(0);
    t.assert_true("keep 0", st.empty());
}

static void test_server_tokens_common_prefix(testing & t) {
    server_tokens a(llama_tokens{1, 2, 3, 4}, false);
    server_tokens empty(llama_tokens{}, false);

    t.assert_equal("both empty",  (size_t) 0, empty.get_common_prefix(empty));
    t.assert_equal("one empty",   (size_t) 0, a.get_common_prefix(empty));
    t.assert_equal("identical",   (size_t) 4, a.get_common_prefix(a));
    t.assert_equal("diverge at 2", (size_t) 2, a.get_common_prefix(server_tokens(llama_tokens{1, 2, 9, 4}, false)));
    t.assert_equal("diverge at 0", (size_t) 0, a.get_common_prefix(server_tokens(llama_tokens{9, 2, 3, 4}, false)));
    t.assert_equal("b is prefix",  (size_t) 2, a.get_common_prefix(server_tokens(llama_tokens{1, 2}, false)));
    t.assert_equal("a is prefix",  (size_t) 4, a.get_common_prefix(server_tokens(llama_tokens{1, 2, 3, 4, 5, 6}, false)));
}

static void test_server_tokens_serialize(testing & t) {
    // same packing as slot save/restore in server-context.cpp
    auto pack = [](const std::vector<char> & data) {
        llama_tokens packed(data.size() / sizeof(llama_token));
        memcpy(packed.data(), data.data(), data.size());
        return packed;
    };

    t.test("roundtrip", [&](testing & t) {
        server_tokens st(llama_tokens{10, 20, 30}, false);
        std::vector<char> data = st.serialize();
        t.assert_equal("aligned to llama_token", (size_t) 0, data.size() % sizeof(llama_token));

        server_tokens restored = server_tokens::deserialize(pack(data), false);
        t.assert_true("tokens", restored.get_tokens() == st.get_tokens());
    });

    t.test("roundtrip empty", [&](testing & t) {
        server_tokens st(llama_tokens{}, false);
        server_tokens restored = server_tokens::deserialize(pack(st.serialize()), false);
        t.assert_true("empty", restored.empty());
    });

    t.test("legacy plain token list", [&](testing & t) {
        server_tokens restored = server_tokens::deserialize(llama_tokens{7, 8, 9}, false);
        t.assert_true("tokens", restored.get_tokens() == llama_tokens({7, 8, 9}));
    });

    auto expect_throw = [](testing & t, const std::string & msg, const llama_tokens & packed) {
        bool thrown = false;
        try {
            server_tokens::deserialize(packed, false);
        } catch (const std::exception &) {
            thrown = true;
        }
        t.assert_true(msg, thrown);
    };

    t.test("corrupted", [&](testing & t) {
        llama_tokens good = pack(server_tokens(llama_tokens{10, 20, 30}, false).serialize());

        llama_tokens bad_version = good;
        bad_version[1] = 999;
        expect_throw(t, "bad version", bad_version);

        llama_tokens truncated = good;
        truncated.pop_back();
        expect_throw(t, "truncated", truncated);

        llama_tokens trailing = good;
        trailing.push_back(42);
        expect_throw(t, "trailing data", trailing);

        llama_tokens huge_count = good;
        huge_count[2] = 0x7fffffff;
        expect_throw(t, "huge token count", huge_count);

        expect_throw(t, "marker only", llama_tokens{LLAMA_TOKEN_NULL});
    });
}

static void test_server_tokens_clone(testing & t) {
    server_tokens st(llama_tokens{1, 2, 3}, false);
    server_tokens cl = st.clone();
    cl.push_back(4);
    t.assert_equal("original untouched", (size_t) 3, st.size());
    t.assert_equal("clone grew", (size_t) 4, cl.size());
    t.assert_true("get_text_tokens", cl.get_text_tokens() == llama_tokens({1, 2, 3, 4}));
}

static void test_server_tokens_prefix_hashes(testing & t) {
    const size_t n_blk = server_tokens::hash_block_size;

    auto make_tokens = [](size_t n) {
        llama_tokens res(n);
        for (size_t i = 0; i < n; i++) {
            res[i] = 100 + (llama_token) i;
        }
        return res;
    };

    {
        server_tokens a(make_tokens(3 * n_blk + 10), false);
        t.assert_equal("full blocks only", (size_t) 3, a.get_prefix_hashes().size());
        t.assert_equal("same tokens", 3 * n_blk, a.get_common_prefix_lower(a.clone().get_prefix_hashes()));
        t.assert_equal("no hashes",   (size_t) 0, a.get_common_prefix_lower({}));

        // the exact value is 2 * n_blk + 5
        llama_tokens toks = make_tokens(3 * n_blk + 10);
        toks[2 * n_blk + 5] = 7;
        server_tokens b(toks, false);
        t.assert_equal("diverge in block 2", 2 * n_blk, a.get_common_prefix_lower(b.get_prefix_hashes()));
        t.assert_equal("exact, diverge in block 2", 2 * n_blk + 5, a.get_common_prefix(b));
        t.assert_equal("exact, same tokens",        3 * n_blk + 10, a.get_common_prefix(a.clone()));
        t.assert_equal("b is shorter",       1 * n_blk, a.get_common_prefix_lower(server_tokens(make_tokens(n_blk + 3), false).get_prefix_hashes()));

        toks[0] = 7;
        t.assert_equal("diverge in block 0", (size_t) 0, a.get_common_prefix_lower(server_tokens(toks, false).get_prefix_hashes()));
    }

    {
        server_tokens a(make_tokens(3 * n_blk), false);
        const auto hashes = a.get_prefix_hashes();

        server_tokens b = a.clone();
        b.set_token(n_blk + 1, 7);
        t.assert_equal("set_token", n_blk, b.get_common_prefix_lower(hashes));

        b = a.clone();
        b.keep_first(n_blk + 1);
        for (size_t i = n_blk + 1; i < 3 * n_blk; i++) {
            b.push_back(7);
        }
        t.assert_equal("keep_first + push_back", n_blk, b.get_common_prefix_lower(hashes));

        b.clear();
        t.assert_equal("clear", (size_t) 0, b.get_prefix_hashes().size());
    }

    {
        // the image chunk starts in block 0 and ends in a later block
        mtmd::input_chunks chunks(mtmd_test_create_input_chunks());
        const mtmd_input_chunk * image = chunks[1];
        const size_t n_image = mtmd_input_chunk_get_n_tokens(image);
        const size_t i_image = n_blk - 4;

        auto make_mtmd = [&](bool with_image, llama_token last) {
            server_tokens res(make_tokens(i_image), true);
            if (with_image) {
                res.push_back(image);
            }
            while (res.size() < i_image + n_image) {
                res.push_back(5);
            }
            res.push_back(last);
            return res;
        };

        server_tokens a = make_mtmd(true, 1);
        t.assert_true("image is longer than a block", n_image > n_blk);
        t.assert_equal("exact value", i_image + n_image, a.get_common_prefix(make_mtmd(true, 2)));
        t.assert_equal("block ends inside the image", i_image, a.get_common_prefix_lower(make_mtmd(true, 2).get_prefix_hashes()));
        t.assert_equal("text in place of the image",  (size_t) 0, a.get_common_prefix_lower(make_mtmd(false, 1).get_prefix_hashes()));
    }
}


static void test_server_tokens_get_hash(testing & t) {
    auto make_tokens = [](size_t n) {
        llama_tokens res(n);
        for (size_t i = 0; i < n; i++) {
            res[i] = 100 + (llama_token) i;
        }
        return res;
    };

    {
        server_tokens a(make_tokens(200), false);
        t.assert_true("same tokens", a.get_hash() == a.clone().get_hash());

        llama_tokens toks = make_tokens(200);
        toks.back() = 7;
        t.assert_true("other last token", a.get_hash() != server_tokens(toks, false).get_hash());
        t.assert_true("prefix", a.get_hash() != server_tokens(make_tokens(199), false).get_hash());
        t.assert_equal("common prefix, other last token", (size_t) 199, a.get_common_prefix(server_tokens(toks, false)));
    }

    {
        mtmd::input_chunks chunks(mtmd_test_create_input_chunks());
        const mtmd_input_chunk * image = chunks[1];
        const size_t n_image = mtmd_input_chunk_get_n_tokens(image);
        const size_t i_image = 10;

        auto make_mtmd = [&](bool with_image, llama_token last) {
            server_tokens res(make_tokens(i_image), true);
            if (with_image) {
                res.push_back(image);
            }
            while (res.size() < i_image + n_image) {
                res.push_back(5);
            }
            res.push_back(last);
            return res;
        };

        server_tokens a = make_mtmd(true, 1);
        t.assert_true("image, same tokens", a.get_hash() == make_mtmd(true, 1).get_hash());
        t.assert_true("text in place of the image", a.get_hash() != make_mtmd(false, 1).get_hash());
        t.assert_equal("common prefix, image", i_image + n_image, a.get_common_prefix(make_mtmd(true, 2)));
        t.assert_equal("common prefix, text in place of the image", i_image, a.get_common_prefix(make_mtmd(false, 1)));
    }
}

//
// server_prompt_cache_disk
//

// the prompts share the first n_tokens - 1 tokens when only "last" differs
static server_prompt_cache_state make_cache_state(size_t n_tokens, llama_token last, size_t size_main) {
    llama_tokens toks(n_tokens);
    for (size_t i = 0; i < n_tokens; i++) {
        toks[i] = 100 + (llama_token) i;
    }
    toks.back() = last;

    server_prompt_cache_state res;
    res.prompt.tokens = server_tokens(toks, false);
    res.data.main = std::make_shared<common_state_data>(size_main, (uint8_t) last);
    res.data.drft = std::make_shared<common_state_data>(3, 7);

    auto ckpt = std::make_shared<common_prompt_checkpoint>();
    ckpt->n_tokens  = n_tokens / 2;
    ckpt->pos_min   = 1;
    ckpt->pos_max   = (llama_pos) n_tokens / 2;
    ckpt->data_tgt  = { 1, 2, 3, 4 };
    ckpt->data_spec = { 5 };
    res.prompt.checkpoints.push_back(std::move(ckpt));

    return res;
}

static server_prompt_cache_disk_params make_disk_params(const std::filesystem::path & dir, const std::string & compat, size_t limit_size) {
    server_prompt_cache_disk_params params;
    params.dir          = dir.string();
    params.compat       = compat;
    params.limit_size   = limit_size;
    params.min_tokens   = 0;
    params.idle_seconds = 0;
    return params;
}

// flip one byte in the middle of the file
static void flip_byte(const std::filesystem::path & path, size_t offset) {
    std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
    f.seekg(offset);
    char c = 0;
    f.get(c);
    f.seekp(offset);
    f.put((char) ~c);
}

static void test_server_prompt_cache_disk(testing & t) {
    namespace fs = std::filesystem;

    const size_t n_tok = 138;

    const fs::path dir = fs::temp_directory_path() / ("test-server-cache-disk-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string compat   = "0123456789abcdef";
    auto             state     = make_cache_state(n_tok, 1, 1000);
    const auto &      tokens   = state.prompt.tokens;

    {
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        t.assert_equal("empty dir", (size_t) 0, disk.get_entries().size());
        t.assert_true("save", disk.save(state));
        disk.flush();
        t.assert_true("save again", disk.save(state));
        disk.flush();
        t.assert_equal("one file", (size_t) 1, disk.get_entries().size());
        t.assert_equal("size", (size_t) fs::file_size(dir / disk.get_entries().front().name), disk.size());
        // the identical second save is skipped, the write counts quantify the dedup
        t.assert_equal("one file written", (uint64_t) 1, disk.get_stats().n_saves);
        t.assert_equal("duplicate write skipped", (uint64_t) 1, disk.get_stats().n_writes_dedup);
    }

    {
        // the files are found again after a restart
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        t.assert_equal("scan", (size_t) 1, disk.get_entries().size());

        const auto & entry = disk.get_entries().front();
        t.assert_equal("n_tokens", n_tok, entry.tokens.size());
        t.assert_equal("tokens in the index", n_tok, entry.tokens.get_common_prefix(tokens));

        const auto other = make_cache_state(n_tok + 50, 2, 10);
        t.assert_equal("lookup", n_tok - 1, other.prompt.tokens.get_common_prefix(entry.tokens));

        const size_t n_max = 100000;

        server_prompt_cache_state loaded;
        t.assert_true("load, not enough shared",  !disk.load(other.prompt.tokens, n_tok - 1, n_max, loaded));
        t.assert_true("load, prompt is too long", !disk.load(other.prompt.tokens, 0, n_tok - 1, loaded));
        t.assert_true("load", disk.load(other.prompt.tokens, n_tok - 2, n_max, loaded));
        t.assert_equal("tokens", n_tok, loaded.prompt.tokens.get_common_prefix(tokens));
        t.assert_equal("tokens size", n_tok, loaded.prompt.tokens.size());
        t.assert_true("state", loaded.data.main && *loaded.data.main == *state.data.main);
        t.assert_true("draft state", loaded.data.drft && *loaded.data.drft == *state.data.drft);
        t.assert_equal("checkpoints", (size_t) 1, loaded.prompt.checkpoints.size());

        const auto & ckpt     = *loaded.prompt.checkpoints.front();
        const auto & ckpt_ref = *state.prompt.checkpoints.front();
        t.assert_equal("checkpoint n_tokens", ckpt_ref.n_tokens, ckpt.n_tokens);
        t.assert_equal("checkpoint pos_min", ckpt_ref.pos_min, ckpt.pos_min);
        t.assert_equal("checkpoint pos_max", ckpt_ref.pos_max, ckpt.pos_max);
        t.assert_true("checkpoint data", ckpt.data_tgt == ckpt_ref.data_tgt && ckpt.data_dft.empty() && ckpt.data_spec == ckpt_ref.data_spec);

        // same length, other last token: both are kept
        t.assert_true("save other", disk.save(make_cache_state(n_tok, 2, 1000)));
        disk.flush();
        t.assert_equal("two files", (size_t) 2, disk.get_entries().size());

        // a longer prompt replaces the prompts that are its prefix
        auto longer = make_cache_state(n_tok, 1, 1000);
        longer.prompt.tokens.push_back(3);
        t.assert_true("save longer", disk.save(longer));
        disk.flush();
        t.assert_equal("prefix removed", (size_t) 2, disk.get_entries().size());
        t.assert_equal("longer is the newest", n_tok + 1, disk.get_entries().back().tokens.size());
    }

    {
        // a file that is not a cache file is left alone
        const fs::path path_other = dir / "notes.cache";
        std::ofstream(path_other) << "not a cache file";

        // another model sees the files but cannot use them
        server_prompt_cache_disk disk(make_disk_params(dir, "fedcba9876543210", 0));
        t.assert_equal("other compat, files", (size_t) 2, disk.get_entries().size());
        t.assert_equal("other compat, n_tokens", (size_t) 0, disk.get_entries().front().tokens.size());
        t.assert_true("other compat, size", disk.size() > 2000);
        t.assert_true("file name", string_starts_with(disk.get_entries().front().name, "0123456789abcdef-") && string_ends_with(disk.get_entries().front().name, ".cache"));
    }

    {
        // room for two files of this size
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 4000));
        const std::string oldest = disk.get_entries().front().name;

        t.assert_true("save over the limit", disk.save(make_cache_state(n_tok, 4, 1000)));
        disk.flush();
        t.assert_equal("oldest removed", (size_t) 2, disk.get_entries().size());
        t.assert_true("oldest file removed", !fs::exists(dir / oldest));
        t.assert_true("too large", !disk.save(make_cache_state(n_tok, 5, 5000)));
    }

    t.assert_true("other file is kept", fs::exists(dir / "notes.cache"));

    {
        // a truncated file is removed and the other match is loaded in its place
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        const auto & entry = disk.get_entries().front();
        const fs::path path = dir / entry.name;
        fs::resize_file(path, fs::file_size(path) - 1);

        server_prompt_cache_state loaded;
        t.assert_true("load with a broken file", disk.load(tokens, 0, 100000, loaded));
        t.assert_equal("broken file removed", (size_t) 1, disk.get_entries().size());
        t.assert_true("broken file deleted", !fs::exists(path));

        const fs::path path_last = dir / disk.get_entries().front().name;
        fs::resize_file(path_last, fs::file_size(path_last) - 1);
        server_prompt_cache_disk disk_new(make_disk_params(dir, compat, 0));
        t.assert_equal("broken file removed by the scan", (size_t) 0, disk_new.get_entries().size());
    }

    {
        // a flipped payload byte fails the CRC check
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        t.assert_true("save for crc", disk.save(make_cache_state(n_tok, 9, 1000)));
        disk.flush();

        const fs::path path_crc = dir / disk.get_entries().front().name;
        flip_byte(path_crc, sizeof(server_cache_disk_header) + n_tok * sizeof(llama_token) + 64);

        server_prompt_cache_state loaded;
        t.assert_true("load with a crc error", !disk.load(tokens, 0, 100000, loaded));
        t.assert_true("crc file deleted", !fs::exists(path_crc));
        t.assert_true("crc error counted", disk.get_stats().n_crc_errors == 1);
    }

    {
        // a version 2 file is rejected and removed
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        t.assert_true("save for version", disk.save(make_cache_state(n_tok, 8, 1000)));
        disk.flush();

        const fs::path path_v = dir / disk.get_entries().front().name;
        {
            std::fstream f(path_v, std::ios::in | std::ios::out | std::ios::binary);
            f.seekp(4);
            const uint32_t version = 2;
            f.write((const char *) &version, sizeof(version));
        }

        server_prompt_cache_state loaded;
        t.assert_true("load version 2", !disk.load(tokens, 0, 100000, loaded));
        t.assert_true("version 2 file deleted", !fs::exists(path_v));
    }

    {
        // the write queue budget is smaller than one job
        auto params = make_disk_params(dir, compat, 0);
        params.ram_mib = 0;

        server_prompt_cache_disk disk(params);
        t.assert_true("over the staging budget", !disk.save(make_cache_state(n_tok, 6, 1000)));
        t.assert_true("drop counted", disk.get_stats().n_writes_dropped == 1);
    }

    {
        // two servers with different models share the directory, both started on an empty directory
        fs::remove_all(dir);
        fs::create_directories(dir);

        server_prompt_cache_disk disk_a(make_disk_params(dir, compat, 0));
        server_prompt_cache_disk disk_b(make_disk_params(dir, "fedcba9876543210", 4000));

        t.assert_true("shared, save a", disk_a.save(make_cache_state(n_tok, 1, 1000)));
        disk_a.flush();
        t.assert_true("shared, save a again", disk_a.save(make_cache_state(n_tok, 2, 1000)));
        disk_a.flush();
        const std::string oldest = disk_a.get_entries().front().name;

        // b sees the files of a and removes the oldest one to stay under its limit
        t.assert_true("shared, save b", disk_b.save(make_cache_state(n_tok, 3, 1000)));
        disk_b.flush();
        t.assert_equal("shared, b sees all files", (size_t) 2, disk_b.get_entries().size());
        t.assert_true("shared, oldest file removed", !fs::exists(dir / oldest));

        // a finds out when it looks for the removed prompt, the other one is still there
        const auto state_1 = make_cache_state(n_tok, 1, 1000);
        const auto state_2 = make_cache_state(n_tok, 2, 1000);
        server_prompt_cache_state loaded;
        t.assert_true("shared, removed prompt", !disk_a.load(state_1.prompt.tokens, n_tok - 1, 100000, loaded));
        t.assert_equal("shared, a sees all files", (size_t) 2, disk_a.get_entries().size());
        t.assert_true("shared, kept prompt", disk_a.load(state_2.prompt.tokens, 0, 100000, loaded));
        t.assert_equal("shared, kept prompt tokens", n_tok, loaded.prompt.tokens.get_common_prefix(state_2.prompt.tokens));

        // a tmp file left by a killed server is removed once it is aged
        const fs::path path_tmp = dir / (oldest + ".tmp");
        std::ofstream(path_tmp) << "partial";
        fs::last_write_time(path_tmp, fs::file_time_type::clock::now() - std::chrono::hours(1));
        t.assert_true("shared, save a after tmp", disk_a.save(make_cache_state(n_tok, 4, 1000)));
        disk_a.flush();
        t.assert_true("shared, tmp file removed", !fs::exists(path_tmp));
    }

    fs::remove_all(dir);
}

//
// common_file_lock: the disk cache writer threads share one instance, concurrent
// acquire/close from several threads must stay safe
//

static void test_file_lock_concurrent(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-file-lock-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    constexpr int n_threads = 8;
    constexpr int n_iters   = 50;

    common_file_lock lock((dir / ".lock").string());

    std::atomic<int>  n_acquired { 0 };
    std::atomic<bool> violation  { false };
    std::atomic<bool> held       { false };

    std::vector<std::thread> threads;
    for (int i = 0; i < n_threads; i++) {
        threads.emplace_back([&]() {
            for (int j = 0; j < n_iters; j++) {
                if (!lock.acquire()) {
                    violation = true;
                    return;
                }
                // the internal mutex serializes the instance: nobody else may be inside
                if (held.exchange(true)) {
                    violation = true;
                }
                held = false;
                n_acquired++;
                lock.close();
            }
        });
    }
    for (auto & th : threads) {
        th.join();
    }

    t.assert_true("no violation", !violation.load());
    t.assert_equal("all acquisitions", (size_t) n_threads * n_iters, (size_t) n_acquired.load());

    fs::remove_all(dir);
}

//
// server_prompt_cache_disk: shared snapshot ownership and writer exclusion
//

static void test_cache_disk_shared_ownership(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-cache-shared-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    auto params = make_disk_params(dir, "0123456789abcdef", 0);
    params.idle_seconds = 0;
    server_prompt_cache_disk disk(params);

    auto state = make_cache_state(138, 9, 4096);
    t.assert_true("save", disk.save(state));

    // the RAM entry drops its references while the writer is still working,
    // the job keeps the snapshot alive
    state.data.main = nullptr;
    state.data.drft = nullptr;

    disk.flush();

    server_prompt_cache_state loaded;
    t.assert_true("load after release", disk.load(state.prompt.tokens, 0, 100000, loaded));
    t.assert_true("size intact", loaded.data.main && loaded.data.main->size() == 4096);

    bool bytes_ok = true;
    for (const uint8_t b : *loaded.data.main) {
        bytes_ok = bytes_ok && b == 9;
    }
    t.assert_true("bytes intact", bytes_ok);

    fs::remove_all(dir);
}

static void test_cache_disk_writer_exclusion(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-cache-excl-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    auto params = make_disk_params(dir, "0123456789abcdef", 0);
    params.idle_seconds = 0;
    params.io_threads   = 2;
    server_prompt_cache_disk disk(params);

    // one identity, a different payload per thread. the exclusion admits one job per
    // identity at a time, so duplicate saves are rejected while one is in flight:
    // without it save() would never reject and both counters would stay 0
    // a large payload keeps the in-flight write window long compared to the save
    // spacing, so duplicate saves reliably land while the identity is in flight
    constexpr size_t size_main = 8u * 1024u * 1024u;

    // the deterministic identity tokens, as make_cache_state builds them
    llama_tokens toks(138);
    for (size_t i = 0; i < toks.size(); i++) {
        toks[i] = 100 + (llama_token) i;
    }
    toks.back() = 10;
    const server_tokens loaded_tokens(toks, false);

    std::atomic<int> n_saves_rejected { 0 };

    std::vector<std::thread> threads;
    for (int i = 0; i < 8; i++) {
        threads.emplace_back([&, i]() {
            // fresh state per thread, the tokens are deterministic: one identity,
            // a different payload buffer each time
            auto state = make_cache_state(138, 10, size_main);
            state.data.main = std::make_shared<common_state_data>(size_main, (uint8_t) (10 + i));

            // the writer picks the batch up on a ~1s cycle, keep saving past it so the
            // duplicates land while the identity is in flight
            const auto t_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
            while (std::chrono::steady_clock::now() < t_end) {
                if (!disk.save(state)) {
                    n_saves_rejected++;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    for (auto & th : threads) {
        th.join();
    }
    disk.flush();

    t.assert_true("duplicate saves rejected", n_saves_rejected.load() > 0);
    t.assert_true("drop counter grew", disk.get_stats().n_writes_dropped > 0);

    t.assert_equal("one committed file", (size_t) 1, disk.get_entries().size());

    size_t n_tmp = 0;
    for (const auto & entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() == ".tmp") {
            n_tmp++;
        }
    }
    t.assert_equal("no tmp leftovers", (size_t) 0, n_tmp);

    server_prompt_cache_state loaded;
    t.assert_true("load committed", disk.load(loaded_tokens, 0, 100000, loaded));
    t.assert_true("committed content valid", loaded.data.main && loaded.data.main->size() == size_main);

    // the committed file is one writer's payload, the bytes must not be mixed
    bool coherent = loaded.data.main && !loaded.data.main->empty();
    if (coherent) {
        const uint8_t first = loaded.data.main->front();
        coherent = first >= 10 && first <= 17; // one of the thread payloads
        if (coherent) {
            for (const uint8_t b : *loaded.data.main) {
                if (b != first) {
                    coherent = false;
                    break;
                }
            }
        }
    }
    t.assert_true("committed payload is a single writer", coherent);

    fs::remove_all(dir);
}

static void test_server_tokens(testing & t) {
    t.test("basic",         test_server_tokens_basic);
    t.test("pos",           test_server_tokens_pos);
    t.test("keep_first",    test_server_tokens_keep_first);
    t.test("common_prefix", test_server_tokens_common_prefix);
    t.test("serialize",     test_server_tokens_serialize);
    t.test("clone",         test_server_tokens_clone);
    t.test("prefix_hashes", test_server_tokens_prefix_hashes);
    t.test("get_hash",      test_server_tokens_get_hash);
}

//
// string / json helpers
//

static void test_utf8(testing & t) {
    t.test("validate_utf8", [](testing & t) {
        t.assert_equal("empty",            (size_t) 0, validate_utf8(""));
        t.assert_equal("ascii",            (size_t) 3, validate_utf8("abc"));
        t.assert_equal("full 2-byte",      (size_t) 3, validate_utf8("a\xC3\xA9"));
        t.assert_equal("full 3-byte",      (size_t) 4, validate_utf8("a\xE2\x82\xAC"));
        t.assert_equal("full 4-byte",      (size_t) 5, validate_utf8("a\xF0\x9F\x98\x80"));
        t.assert_equal("cut 2-byte (1/2)", (size_t) 1, validate_utf8("a\xC3"));
        t.assert_equal("cut 3-byte (1/3)", (size_t) 1, validate_utf8("a\xE2"));
        t.assert_equal("cut 3-byte (2/3)", (size_t) 1, validate_utf8("a\xE2\x82"));
        t.assert_equal("cut 4-byte (1/4)", (size_t) 1, validate_utf8("a\xF0"));
        t.assert_equal("cut 4-byte (2/4)", (size_t) 1, validate_utf8("a\xF0\x9F"));
        t.assert_equal("cut 4-byte (3/4)", (size_t) 1, validate_utf8("a\xF0\x9F\x98"));
        t.assert_equal("cut only",         (size_t) 0, validate_utf8("\xF0\x9F\x98"));
        t.assert_equal("full then cut",    (size_t) 4, validate_utf8("\xF0\x9F\x98\x80\xC3"));
    });

    t.test("is_valid_utf8", [](testing & t) {
        t.assert_true("empty",          is_valid_utf8(""));
        t.assert_true("ascii",          is_valid_utf8("hello"));
        t.assert_true("multi-byte",     is_valid_utf8("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"));
        t.assert_true("truncated",      !is_valid_utf8("\xE2\x82"));
        t.assert_true("bad cont. byte", !is_valid_utf8("\xC3\x41"));
        t.assert_true("lone cont. byte", !is_valid_utf8("\x80"));
        t.assert_true("invalid lead",   !is_valid_utf8("\xFF"));
    });
}

static void test_sse(testing & t) {
    t.test("oai", [](testing & t) {
        t.assert_equal("single", std::string("data: {\"a\":1}\n\n"), format_oai_sse(json{{"a", 1}}));
        t.assert_equal("array",  std::string("data: {\"a\":1}\n\ndata: {\"b\":2}\n\n"),
                format_oai_sse(json::array({json{{"a", 1}}, json{{"b", 2}}})));
        t.assert_equal("invalid utf8 replaced", std::string("data: \"x\xEF\xBF\xBD\"\n\n"), format_oai_sse(json("x\xC3")));
    });

    t.test("oai_resp", [](testing & t) {
        json ev = {{"event", "response.created"}, {"data", {{"id", "r1"}}}};
        t.assert_equal("single", std::string("event: response.created\ndata: {\"id\":\"r1\"}\n\n"), format_oai_resp_sse(ev));
        t.assert_equal("array",  std::string("event: response.created\ndata: {\"id\":\"r1\"}\n\nevent: response.created\ndata: {\"id\":\"r1\"}\n\n"),
                format_oai_resp_sse(json::array({ev, ev})));
    });

    t.test("anthropic", [](testing & t) {
        json ev = {{"event", "message_start"}, {"data", {{"type", "message_start"}}}};
        t.assert_equal("with event", std::string("event: message_start\ndata: {\"type\":\"message_start\"}\n\n"), format_anthropic_sse(ev));
        t.assert_equal("data only",  std::string("data: {\"type\":\"ping\"}\n\n"), format_anthropic_sse(json{{"type", "ping"}}));
    });
}

static void test_json_helpers(testing & t) {
    t.test("json_is_array_of_numbers", [](testing & t) {
        t.assert_true("ints",         json_is_array_of_numbers(json::array({1, 2, 3})));
        t.assert_true("empty array",  json_is_array_of_numbers(json::array()));
        t.assert_true("float",        !json_is_array_of_numbers(json::array({1, 2.5})));
        t.assert_true("string",       !json_is_array_of_numbers(json::array({1, "a"})));
        t.assert_true("not an array", !json_is_array_of_numbers(json(1)));
    });

    t.test("json_is_array_of_mixed_numbers_strings", [](testing & t) {
        t.assert_true("mixed",        json_is_array_of_mixed_numbers_strings(json::array({"a", 1})));
        t.assert_true("numbers only", !json_is_array_of_mixed_numbers_strings(json::array({1, 2})));
        t.assert_true("strings only", !json_is_array_of_mixed_numbers_strings(json::array({"a", "b"})));
        t.assert_true("empty",        !json_is_array_of_mixed_numbers_strings(json::array()));
    });

    t.test("json_is_array_and_contains_numbers", [](testing & t) {
        t.assert_true("contains",     json_is_array_and_contains_numbers(json::array({"a", 1})));
        t.assert_true("strings only", !json_is_array_and_contains_numbers(json::array({"a"})));
        t.assert_true("not an array", !json_is_array_and_contains_numbers(json(1)));
    });

    t.test("json_get_nested_values", [](testing & t) {
        json js = {{"a", {{"b", {{"c", 1}}}}}, {"x", 2}};
        json res = json_get_nested_values({"a/b/c", "x", "a/b", "a/missing", "x/y"}, js);
        t.assert_equal("nested",  1, res.at("a/b/c").get<int>());
        t.assert_equal("top",     2, res.at("x").get<int>());
        t.assert_true("object",   res.at("a/b") == json{{"c", 1}});
        t.assert_true("missing",  !res.contains("a/missing"));
        t.assert_true("not obj",  !res.contains("x/y"));
        t.assert_equal("count", (size_t) 3, res.size());
    });
}

//
// server_prompt
//

static void test_server_prompt_reuse(testing & t) {
    // 110 text tokens, the position of a token is its index
    auto make_prompt = [](std::vector<std::array<llama_pos, 2>> checkpoints) {
        llama_tokens toks(110);
        for (size_t i = 0; i < toks.size(); i++) {
            toks[i] = 100 + (llama_token) i;
        }

        server_prompt res;
        res.tokens = server_tokens(toks, false);
        for (const auto & range : checkpoints) {
            auto ckpt = std::make_shared<common_prompt_checkpoint>();
            ckpt->pos_min  = range[0];
            ckpt->pos_max  = range[1];
            ckpt->n_tokens = range[1] + 1;
            res.checkpoints.push_back(std::move(ckpt));
        }
        return res;
    };

    t.test("recurrent", [&](testing & t) {
        // a recurrent state holds one position: the live state is at 109, n_swa is 0
        const auto prompt = make_prompt({{95, 95}, {99, 99}, {105, 105}});
        const llama_pos pos_min = 109;

        auto res = prompt.get_reuse(110, true, 0, pos_min);
        t.assert_true("new tokens after the prompt, no checkpoint", res.ckpt == nullptr);
        t.assert_equal("new tokens after the prompt, n_past", 110, res.n_past);

        res = prompt.get_reuse(110, false, 0, pos_min);
        t.assert_true("same prompt, last checkpoint", res.ckpt && res.ckpt->pos_max == 105);
        t.assert_equal("same prompt, n_past", 106, res.n_past);
        t.assert_equal("same prompt, pos_next", 106, res.pos_next);

        // the closest checkpoint before the new tokens is used, the one after them is not
        res = prompt.get_reuse(104, true, 0, pos_min);
        t.assert_true("cut at 104, checkpoint", res.ckpt && res.ckpt->pos_max == 99);
        t.assert_equal("cut at 104, n_past", 100, res.n_past);
        t.assert_equal("cut at 104, pos_next", 100, res.pos_next);

        // the state at 99 already holds the token at 99, it cannot be used to process it again
        res = prompt.get_reuse(99, true, 0, pos_min);
        t.assert_true("cut at 99, checkpoint", res.ckpt && res.ckpt->pos_max == 95);
        t.assert_equal("cut at 99, n_past", 96, res.n_past);

        res = prompt.get_reuse(50, true, 0, pos_min);
        t.assert_true("cut at 50, no checkpoint", res.ckpt == nullptr);
        t.assert_equal("cut at 50, n_past", 0, res.n_past);
        t.assert_equal("cut at 50, pos_next", 0, res.pos_next);
    });

    t.test("swa", [&](testing & t) {
        // n_swa is 8: the live state starts at 102, the checkpoint holds the positions 92 to 99
        const auto prompt = make_prompt({{92, 99}});
        const llama_pos pos_min = 102;

        auto res = prompt.get_reuse(110, true, 8, pos_min);
        t.assert_true("new tokens after the prompt, no checkpoint", res.ckpt == nullptr);
        t.assert_equal("new tokens after the prompt, n_past", 110, res.n_past);

        // the token at 104 needs the positions 97 to 103, the live state starts too late for a cut at 104
        res = prompt.get_reuse(104, true, 8, pos_min);
        t.assert_true("cut at 104, checkpoint", res.ckpt != nullptr);
        t.assert_equal("cut at 104, n_past", 99, res.n_past);
        t.assert_equal("cut at 104, pos_next", 99, res.pos_next);

        res = prompt.get_reuse(95, true, 8, pos_min);
        t.assert_true("cut at 95, no checkpoint", res.ckpt == nullptr);
        t.assert_equal("cut at 95, n_past", 0, res.n_past);
    });
}

static void test_lora_helpers(testing & t) {
    // only pointer identity is used, never dereferenced
    auto * p0 = reinterpret_cast<llama_adapter_lora *>(0x10);
    auto * p1 = reinterpret_cast<llama_adapter_lora *>(0x20);

    auto make = [](llama_adapter_lora * ptr, float scale) {
        common_adapter_lora_info info;
        info.scale = scale;
        info.ptr   = ptr;
        return info;
    };

    t.test("parse_lora_request", [](testing & t) {
        auto res = parse_lora_request(json::array({
            json{{"id", 0}, {"scale", 0.5}},
            json{{"id", 2}, {"scale", 1.0}},
            json{{"id", 0}, {"scale", 0.25}}, // last one wins
        }));
        t.assert_equal("count", (size_t) 2, res.size());
        t.assert_equal("id 0", 0.25f, res.at(0));
        t.assert_equal("id 2", 1.0f,  res.at(2));

        auto defaults = parse_lora_request(json::array({json::object()}));
        t.assert_equal("default id/scale", 0.0f, defaults.at(-1));
    });

    t.test("are_lora_equal", [&](testing & t) {
        t.assert_true("both empty",   are_lora_equal({}, {}));
        t.assert_true("same",         are_lora_equal({make(p0, 1.0f)}, {make(p0, 1.0f)}));
        t.assert_true("diff scale",   !are_lora_equal({make(p0, 1.0f)}, {make(p0, 0.5f)}));
        t.assert_true("diff ptr",     !are_lora_equal({make(p0, 1.0f)}, {make(p1, 1.0f)}));
        t.assert_true("diff size",    !are_lora_equal({make(p0, 1.0f)}, {}));
    });

    t.test("lora_should_clear_cache", [&](testing & t) {
        // the adapter pointer is only read when the configs differ
        t.assert_true("both empty", !lora_should_clear_cache({}, {}));
        t.assert_true("same",       !lora_should_clear_cache({make(p0, 1.0f)}, {make(p0, 1.0f)}));
        t.assert_true("to no lora", lora_should_clear_cache({make(p0, 0.0f)}, {}));
    });

    t.test("lora_get_enabled_ids", [&](testing & t) {
        auto ids = lora_get_enabled_ids({make(p0, 0.0f), make(p1, 0.5f), make(p0, -1.0f), make(p1, 2.0f)});
        t.assert_true("ids", ids == std::vector<size_t>({1, 3}));
    });
}

//
// server_pipe
//

static void test_server_pipe(testing & t) {
    auto stop_now = []() { return true; };

    t.test("drain then eof", [](testing & t) {
        server_pipe<int> p;
        t.assert_true("write 1", p.write(1));
        t.assert_true("write 2", p.write(2));
        p.close_write();

        int v = 0;
        t.assert_true("read 1", p.read(v, nullptr) && v == 1);
        t.assert_true("read 2", p.read(v, nullptr) && v == 2);
        t.assert_true("eof", !p.read(v, nullptr));
    });

    t.test("broken pipe", [](testing & t) {
        server_pipe<int> p;
        p.close_read();
        t.assert_true("write fails", !p.write(1));
    });

    t.test("max_size drops oldest", [](testing & t) {
        server_pipe<int> p;
        p.max_size = 2;
        p.write(1);
        p.write(2);
        p.write(3);
        p.close_write();

        int v = 0;
        t.assert_true("read 2", p.read(v, nullptr) && v == 2);
        t.assert_true("read 3", p.read(v, nullptr) && v == 3);
        t.assert_true("eof", !p.read(v, nullptr));
    });

    t.test("queued data wins over should_stop", [&](testing & t) {
        server_pipe<int> p;
        p.write(1);
        int v = 0;
        t.assert_true("read", p.read(v, stop_now) && v == 1);
    });

    t.test("should_stop closes the pipe", [&](testing & t) {
        server_pipe<int> p;
        int v = 0;
        t.assert_true("read stopped", !p.read(v, stop_now));
        t.assert_true("write fails", !p.write(1));
    });

    t.test("should_stop as deadline keeps the pipe open", [&](testing & t) {
        server_pipe<int> p;
        int v = 0;
        t.assert_true("read stopped", !p.read(v, stop_now, /* close_on_stop */ false));
        t.assert_true("write ok", p.write(1));
        t.assert_true("read again", p.read(v, nullptr) && v == 1);
    });

    t.test("cross thread", [](testing & t) {
        constexpr int n = 1000;
        server_pipe<int> p;
        std::thread producer([&]() {
            for (int i = 0; i < n; i++) {
                p.write(int(i));
            }
            p.close_write();
        });

        int v = 0;
        int count = 0;
        bool in_order = true;
        while (p.read(v, nullptr)) {
            in_order &= v == count;
            count++;
        }
        producer.join();

        t.assert_equal("count", n, count);
        t.assert_true("in order", in_order);
    });
}

//
// server_decision_escape_special_tokens
//

// "<|name|>" with U+00A6 in place of "|"
static std::string escaped(const std::string & name) {
    return "<\xC2\xA6" + name + "\xC2\xA6>";
}

static void test_decision_escape(testing & t) {
    t.test("cases", [](testing & t) {
        const std::vector<std::pair<std::string, std::string>> cases = {
            { "",                 ""                               },
            { "no tokens",        "no tokens"                      },
            { "<|im_start|>user", escaped("im_start") + "user"     },
            { "<|a_1|><|B|>",     escaped("a_1") + escaped("B")    },
            { "<|<|a|>",          "<|" + escaped("a")              },
            { "<|a|>|>",          escaped("a") + "|>"              },
            { "<||>",             "<||>"                           },
            { "<|a b|>",          "<|a b|>"                        },
            { "<|a|b|>",          "<|a|b|>"                        },
            { "<|caf\xC3\xA9|>",  "<|caf\xC3\xA9|>"                },
            { "<|abc",            "<|abc"                          },
        };
        for (const auto & [text, expected] : cases) {
            t.assert_equal(text, expected, server_decision_escape_special_tokens(text));
        }
    });

    // every string of up to 6 chars from "<|>a-" gives the text of the regex
    t.test("same as std::regex", [](testing & t) {
        static const std::regex re_special("<\\|([A-Za-z0-9_]+)\\|>");
        const std::string chars = "<|>a-";
        size_t n_strings = 0;
        size_t n_diff    = 0;
        for (size_t len = 0; len <= 6; len++) {
            size_t n = 1;
            for (size_t k = 0; k < len; k++) {
                n *= chars.size();
            }
            for (size_t idx = 0; idx < n; idx++) {
                std::string text;
                for (size_t k = 0, v = idx; k < len; k++, v /= chars.size()) {
                    text += chars[v % chars.size()];
                }
                if (server_decision_escape_special_tokens(text) != std::regex_replace(text, re_special, "<\xC2\xA6$1\xC2\xA6>")) {
                    n_diff++;
                }
                n_strings++;
            }
        }
        t.assert_equal("strings that differ, of " + std::to_string(n_strings), (size_t) 0, n_diff);
    });

    // std::regex overflowed the stack on these
    t.test("long input", [](testing & t) {
        const std::string name(1000000, 'a');
        t.assert_true("not closed", server_decision_escape_special_tokens("<|" + name) == "<|" + name);
        t.assert_true("closed", server_decision_escape_special_tokens("<|" + name + "|>") == escaped(name));
    });
}

static void test_rerank_template(testing & t) {
    struct test_case {
        const char * name;
        std::string tmpl;
        std::string query;
        std::string doc;
        std::string expected;
    };
    const test_case cases[] = {
        {"plain inputs", "Q: {query}\nD: {document}", "query", "doc", "Q: query\nD: doc"},
        {"document placeholder in query", "Q: {query}\nD: {document}", "Explain {document}.", "doc", "Q: Explain {document}.\nD: doc"},
        {"query placeholder in query", "{query}|{document}", "{query}", "doc", "{query}|doc"},
        {"placeholders in both inputs", "{query}|{document}", "{query} {document}", "{query} {document}", "{query} {document}|{query} {document}"},
        {"repeated placeholders", "{query}|{document}|{query}|{document}", "{document}", "doc", "{document}|doc|{document}|doc"},
        {"adjacent reversed placeholders", "{document}{query}", "query", "doc", "docquery"},
        {"query only", "{query}", "{document}", "doc", "{document}"},
        {"document only", "{document}", "query", "{query}", "{query}"},
        {"no placeholders", "fixed", "{document}", "{query}", "fixed"},
        {"unknown and incomplete placeholders", "{unknown}|{query}|{document}|{query", "query", "doc", "{unknown}|query|doc|{query"},
        {"nested braces", "{{query}}|{{document}}", "query", "doc", "{query}|{doc}"},
        {"placeholder formed at boundary", "{query}ument}", "{doc", "doc", "{document}"},
        {"empty inputs", "Q: {query}\nD: {document}", "", "", "Q: \nD: "},
        {"empty template", "", "query", "doc", ""},
    };
    for (const auto & test : cases) {
        t.assert_equal(test.name, test.expected, format_rerank_template(test.tmpl, test.query, test.doc));
    }
}

//
// server_decision_context::format_answer, 2 class scores (minicpm-ocr-jev)
//

static void test_decision_class_scores(testing & t) {
    server_decision_context ctx;
    ctx.type = COMMON_DECISION_TYPE_MINICPM_OCR_JEV;

    const server_decision_question choice = {"q", SERVER_DECISION_QUESTION_CHOICE, json(), {{"0", json()}, {"1", json()}}};
    const server_decision_question noul   = {"q", SERVER_DECISION_QUESTION_NOUL,   json(), {{"false", json()}, {"true", json()}}};

    const std::vector<std::pair<float, float>> cases = {
        {0.0f, 0.0f}, {-1.5f, 2.25f}, {3.0f, -0.5f}, {80.0f, -80.0f}, {1000.0f, 1001.0f},
    };
    for (const auto & [z0, z1] : cases) {
        const double p1  = 1.0 / (1.0 + std::exp((double) z0 - (double) z1));
        const json   a   = ctx.format_answer(choice, {{z0, z1}});
        const double ap0 = a.at("probabilities").at("0").get<double>();
        const double ap1 = a.at("probabilities").at("1").get<double>();
        t.assert_true("p1", std::fabs(ap1 - p1) <= 1e-6);
        t.assert_true("sum", std::fabs(ap0 + ap1 - 1.0) <= 1e-9);
        // a tie picks the first class
        t.assert_equal("choice", std::string(z1 > z0 ? "1" : "0"), a.at("choice").get<std::string>());
        t.assert_true("confidence", std::fabs(a.at("confidence").get<double>() - (2.0 * std::max(ap0, ap1) - 1.0)) <= 1e-9);

        const json n = ctx.format_answer(noul, {{z0, z1}});
        t.assert_true("noul is p1", n.at("noul").get<double>() == ap1);
    }

    for (const float bad : {std::nanf(""), INFINITY}) {
        bool thrown = false;
        try {
            ctx.format_answer(choice, {{bad, 0.0f}});
        } catch (const std::exception &) {
            thrown = true;
        }
        t.assert_true("nan or +inf", thrown);
    }
}

//
// server_decision_context::parse_questions / parse_state, the request checks of minicpm-ocr-jev
//

static void test_decision_ocr_jev_validation(testing & t) {
    server_decision_context ctx;
    ctx.type = COMMON_DECISION_TYPE_MINICPM_OCR_JEV;

    // only base64-decoded, the image itself is not parsed here
    const std::string image = "data:image/png;base64,AAAA";

    const json choice = {
        {"type",     "choice"},
        {"criteria", json{{"0", nullptr}, {"1", nullptr}}},
    };
    const auto questions_of = [](const json & question) {
        return json{{"state", "some OCR text"}, {"questions", json{{"q", question}}}};
    };
    const auto files_of = [&](size_t n) {
        json files = json::array();
        for (size_t i = 0; i < n; i++) {
            files.push_back(image);
        }
        return json{{"state", "some OCR text"}, {"files", files}};
    };

    const auto reject_questions = [&](const char * name, const json & body, const std::string & expected) {
        std::string error;
        try {
            ctx.parse_questions(body);
        } catch (const std::invalid_argument & e) {
            error = e.what();
        }
        t.assert_true(std::string(name) + ": " + error, error.find(expected) != std::string::npos);
    };
    const auto reject_state = [&](const char * name, const json & body, const std::string & expected) {
        std::vector<raw_buffer> files;
        std::string error;
        try {
            ctx.parse_state(body, files);
        } catch (const std::invalid_argument & e) {
            error = e.what();
        }
        t.assert_true(std::string(name) + ": " + error, error.find(expected) != std::string::npos);
    };

    reject_state("state is text", {{"state", 42}}, "\"state\" must be the OCR text");

    // one fixed question, no instructions
    reject_questions("one question", {{"state", "x"}, {"questions", json{{"a", choice}, {"b", choice}}}},
        "answers exactly one question");
    reject_questions("no instructions",
        questions_of(json{{"type", "choice"}, {"instructions", "judge it"}, {"criteria", json{{"0", nullptr}, {"1", nullptr}}}}),
        "\"instructions\" is not used by this model");

    // the classes are fixed, so are the criteria
    reject_questions("criteria are the classes",
        questions_of(json{{"type", "choice"}, {"criteria", json{{"yes", nullptr}, {"no", nullptr}}}}),
        "\"criteria\" must be {\"0\": null, \"1\": null}");
    reject_questions("noul without criteria",
        questions_of(json{{"type", "noul"}, {"criteria", json{{"false", "no"}, {"true", "yes"}}}}),
        "\"criteria\" is not supported for a noul question");
    reject_questions("choice or noul only",
        questions_of(json{{"type", "score"}, {"criteria", json::array({"low", "high"})}}),
        "only choice and noul questions are supported");

    // the prompt has the original image, then the one rendered from the OCR text
    reject_state("two images", files_of(1), "this model needs exactly 2 images");
    reject_state("two images, three given", files_of(3), "this model needs exactly 2 images");
}

// server_decision_context: the recursive functions stop at RECURSIVE_LIMIT
//

static void test_decision_depth(testing & t) {
    const auto prepare = [](size_t depth) {
        server_decision_context ctx;
        ctx.type = COMMON_DECISION_TYPE_H2O_LIGHTNING; // the state goes through decision_py_dump
        std::string error;
        try {
            ctx.prepare_state(json::parse(std::string(depth, '[') + std::string(depth, ']')));
        } catch (const std::invalid_argument & e) {
            error = e.what();
        }
        return error;
    };
    t.test("state at the limit", [&](testing & t) {
        const std::string error = prepare(128);
        t.assert_true("accepted: " + error, error.empty());
    });
    t.test("deep state", [&](testing & t) {
        const std::string error = prepare(1000);
        t.assert_true("rejected as nested: " + error, error.find("nested more than 128 levels deep") != std::string::npos);
    });
}

// DRY sequence breakers
//

static void test_dry_sequence_breakers(testing & t) {
    common_params params_base;

    const auto eval = [&](const json & data) {
        return server_schema::eval_llama_cmpl_schema(nullptr, params_base, {}, data);
    };

    {
        json data;
        data["dry_sequence_breakers"] = json::array({"ab", "ab", "cd", "ab"});
        const auto params = eval(data);
        const std::vector<std::string> expected = {"ab", "cd"};
        t.assert_true("duplicates removed, order kept", params.sampling.dry_sequence_breakers == expected);
    }

    {
        std::vector<std::string> many;
        for (int i = 0; i <= LLAMA_DRY_MAX_SEQ_BREAKERS; ++i) {
            many.push_back("b" + std::to_string(i));
        }
        json data;
        data["dry_sequence_breakers"] = many;

        bool thrown = false;
        try {
            eval(data);
        } catch (const std::exception &) {
            thrown = true;
        }
        t.assert_true("more than the cap is rejected", thrown);
    }
}

static void test_stop_strings(testing & t) {
    common_params params_base;

    const auto eval = [&](const json & data) {
        return server_schema::eval_llama_cmpl_schema(nullptr, params_base, {}, data);
    };

    {
        json data;
        data["stop"] = "";
        t.assert_true("empty string is ignored", eval(data).antiprompt.empty());
    }

    {
        json data;
        data["stop"] = json::array({""});
        t.assert_true("empty string in array is ignored", eval(data).antiprompt.empty());
    }

    {
        json data;
        data["stop"] = json::array({"", "zzz"});
        const std::vector<std::string> expected = {"zzz"};
        t.assert_true("only non-empty strings are kept", eval(data).antiprompt == expected);
    }

    {
        params_base.antiprompt = {"User:"};
        json data;
        data["stop"] = json::array({""});
        const std::vector<std::string> expected = {"User:"};
        t.assert_true("falls back to CLI defaults", eval(data).antiprompt == expected);
    }
}

//
// glob_match
//

static void test_glob_match(testing & t) {
    t.test("patterns", [](testing & t) {
        t.assert_true("literal", glob_match("src/main.cpp", "src/main.cpp"));
        t.assert_true("star", glob_match("src/*.cpp", "src/main.cpp"));
        t.assert_true("star stops at /", !glob_match("*.cpp", "src/main.cpp"));
        t.assert_true("double star", glob_match("**/*.cpp", "a/b/c/main.cpp"));
        t.assert_true("double star at end", glob_match("src/**", "src/a/b"));
        t.assert_true("question mark", glob_match("ma?n.cpp", "main.cpp"));
        t.assert_true("question mark not /", !glob_match("a?b", "a/b"));
        t.assert_true("class", glob_match("[a-c]x", "bx"));
        t.assert_true("negated class", !glob_match("[!a-c]x", "bx"));
        t.assert_true("unclosed class", glob_match("[ab", "[ab"));
        t.assert_true("mismatch", !glob_match("main.cpp", "main.c"));
    });
    t.test("long input", [](testing & t) {
        const std::string path(100000, 'a');
        t.assert_true("long literal", glob_match(path, path));
        t.assert_true("long path", glob_match("**", path));
        t.assert_true("too many wildcards", !glob_match(std::string(1000, '*'), "a"));
    });
}

//
// OpenAI speech API
//

static void test_speech_convert(testing & t) {
    const json base = {{"model", "tts"}, {"input", "Hello"}, {"voice", "alba"}};

    auto with = [&](const char * key, const json & value) {
        json body = base;
        body[key] = value;
        return body;
    };
    auto rejected = [&](const char * key, const json & value) {
        try {
            convert_speech_to_tts(with(key, value));
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };

    // defaults
    json out = convert_speech_to_tts(base);
    t.assert_equal("input kept",        std::string("Hello"), out.at("input").get<std::string>());
    t.assert_equal("voice kept",        std::string("alba"),  out.at("voice").get<std::string>());
    t.assert_equal("default format",    std::string("wav"),   out.at("response_format").get<std::string>());
    t.assert_true ("no stream",         !out.contains("stream"));

    // response_format
    out = convert_speech_to_tts(with("response_format", "wav"));
    t.assert_equal("wav",               std::string("wav"),   out.at("response_format").get<std::string>());
    out = convert_speech_to_tts(with("response_format", "pcm"));
    t.assert_equal("pcm is 16-bit",     std::string("pcm16"), out.at("response_format").get<std::string>());
    for (const char * format : {"mp3", "opus", "aac", "flac", "pcm16"}) {
        t.assert_true(std::string("rejects ") + format, rejected("response_format", format));
    }

    // custom voice
    out = convert_speech_to_tts(with("voice", json{{"id", "voice_1234"}}));
    t.assert_equal("voice object",      std::string("voice_1234"), out.at("voice").get<std::string>());

    // stream_format
    out = convert_speech_to_tts(with("stream_format", "audio"));
    t.assert_true ("audio streams",     out.at("stream").get<bool>());
    t.assert_true ("rejects sse",       rejected("stream_format", "sse"));

    // speed is forwarded, the model decides whether it is supported
    out = convert_speech_to_tts(with("speed", 1.5));
    t.assert_equal("speed forwarded",   1.5, out.at("speed").get<double>());

    // instructions are ignored
    t.assert_true ("instructions",      !rejected("instructions", "whisper"));
}

static void test_pcm_f32_to_s16(testing & t) {
    auto sample = [](const std::string & bytes, size_t i) {
        int16_t v;
        memcpy(&v, bytes.data() + i * sizeof(v), sizeof(v));
        return (int) v;
    };

    const std::vector<float> samples = {0.0f, 1.0f, -1.0f, 0.5f, 2.0f, -2.0f};
    const std::string bytes = pcm_f32_to_s16(samples.data(), samples.size());
    t.assert_equal("size",           (size_t) 12, bytes.size());
    t.assert_equal("zero",           0,      sample(bytes, 0));
    t.assert_equal("max",            32767,  sample(bytes, 1));
    t.assert_equal("min",            -32767, sample(bytes, 2));
    t.assert_equal("rounds",         16384,  sample(bytes, 3));
    t.assert_equal("clamps above",   32767,  sample(bytes, 4));
    t.assert_equal("clamps below",   -32767, sample(bytes, 5));
    t.assert_true ("empty",          pcm_f32_to_s16(nullptr, 0).empty());
}

//
// router dupe: victim order, placement, session keys, tracker
//

static void test_router_victim_order(testing & t) {
    // busy / not-ready / stopping / queued are never picked
    victim_candidate_t busy   { "m#0", 100, true,  1, false, false, true  };
    victim_candidate_t ready_a{ "m#1", 300, true,  0, false, false, false }; // class A, older
    victim_candidate_t ready_b{ "m#2", 200, true,  0, false, false, true  }; // queued, skip
    victim_candidate_t ready_c{ "m#3", 400, true,  0, false, false, false }; // class A, newer
    victim_candidate_t owned  { "m#4", 150, true,  0, false, false, true  }; // class B
    std::vector<victim_candidate_t> c = { busy, ready_a, ready_b, ready_c, owned };
    int idx = server_pick_victim_order(c);
    t.assert_equal("class A before class B, LRU first", 1, idx);

    // only a busy one left: no victim
    std::vector<victim_candidate_t> only_busy = { busy };
    t.assert_equal("no victim when busy", server_pick_victim_order(only_busy), -1);
}

static void test_router_place_replica(testing & t) {
    replica_t r0; r0.id = 0; r0.device = "D0";
    replica_t r1; r1.id = 1; r1.device = "D1";
    std::vector<replica_t> reps = { r0, r1 };

    // nothing loaded: spawn on a free device, r0 first
    t.assert_equal("spawn first free", server_place_replica(reps, {}, 2, 0), 0);

    // both loaded, r0 owned elsewhere: reuse the unassigned idle r1
    reps[0].status = SERVER_MODEL_STATUS_LOADED;
    reps[1].status = SERVER_MODEL_STATUS_LOADED;
    reps[0].owner_hash = "owner0";
    t.assert_equal("unassigned idle first", server_place_replica(reps, { "D0", "D1" }, 2, 2), 1);

    // r1 also owned: spawn blocked by dupe_max
    reps[1].owner_hash = "abc";
    t.assert_equal("dupe_max reached", server_place_replica(reps, { "D0", "D1" }, 2, 2), -1);
}

static void test_router_place_replica_device_priority(testing & t) {
    // replica 0 is the device card (own_device); replica 1+ are pool replicas
    replica_t r0; r0.id = 0; r0.device = "ANCHOR";
    replica_t r1; r1.id = 1; r1.device = "POOL1";
    replica_t r2; r2.id = 2; r2.device = "POOL2";
    std::vector<replica_t> reps = { r0, r1, r2 };

    // no instance yet: the device card is preferred while free
    t.assert_equal("device card preferred first", server_place_replica(reps, {}, 3, 0, {}, "ANCHOR"), 0);

    // an instance exists: the device card is skipped, an unoccupied pool device is taken
    t.assert_equal("pool over device card when instance exists", server_place_replica(reps, {}, 3, 1, {}, "ANCHOR"), 1);

    // device card held by another model with no instance: fall through to the pool
    t.assert_equal("occupied device card falls to pool", server_place_replica(reps, { "ANCHOR" }, 3, 0, {}, "ANCHOR"), 1);

    // no own_device: no device-card priority, first free replica in id order
    t.assert_equal("no own_device keeps id order", server_place_replica(reps, {}, 3, 1, {}, ""), 0);
}

static void test_router_dupe_effective_max(testing & t) {
    // resolve_dupe_settings is private and its pool validation needs live backends, so the
    // wiring is not test-reachable; the anchor falls back to the preset's --device when empty
    // effective set: the model device is the implicit first entry, then the pool, deduped in order
    std::vector<std::string> eff = server_effective_dupe_devices("ROCm1", { "ROCm2", "ROCm3", "ROCm4", "ROCm5", "ROCm6", "ROCm7" });
    t.assert_equal("owner example effective size", (size_t) 7, eff.size());
    t.assert_equal("device is implicit first", std::string("ROCm1"), eff[0]);
    t.assert_equal("pool tail preserved", std::string("ROCm7"), eff[6]);

    // a device repeated in the pool is not duplicated
    t.assert_equal("device deduped with pool", (size_t) 2, server_effective_dupe_devices("ROCm1", { "ROCm1", "ROCm2" }).size());

    // no device and no pool -> empty set
    t.assert_equal("empty effective set", (size_t) 0, server_effective_dupe_devices("", {}).size());

    // rule-(a): no explicit max -> one instance per effective device
    t.assert_equal("rule-a owner example -> 7", 7, server_resolve_dupe_max(false, 1, eff, true, 1, "m"));
    t.assert_equal("rule-a empty set -> 1", 1, server_resolve_dupe_max(false, 1, {}, true, 1, "m"));

    // rule-(b): explicit max above the effective set with a pool throws at n_parallel<=1
    bool thrown = false;
    try { server_resolve_dupe_max(true, 8, eff, true, 1, "m"); } catch (const std::exception &) { thrown = true; }
    t.assert_true("rule-b over capacity throws", thrown);

    // rule-(b): max equal to the effective set is allowed
    thrown = false;
    try { server_resolve_dupe_max(true, 7, eff, true, 1, "m"); } catch (const std::exception &) { thrown = true; }
    t.assert_true("rule-b at capacity allowed", !thrown);

    // rule-(b): n_parallel>1 exempts the throw
    thrown = false;
    try { server_resolve_dupe_max(true, 8, eff, true, 2, "m"); } catch (const std::exception &) { thrown = true; }
    t.assert_true("rule-b parallel exempts throw", !thrown);

    // rule-(b): without a pool a max-only config keeps its value, never throws
    thrown = false;
    int kept = server_resolve_dupe_max(true, 3, {}, false, 1, "m");
    t.assert_true("rule-b no pool no throw", !thrown);
    t.assert_equal("rule-b no pool keeps max", 3, kept);
}

// the device-ref swap (update_args) needs an initialized common_preset_context with the
// registered server args, and the deviating-ref warning needs a live server_models: both
// are above component-test reach
// the dupe claim hold (claim_done keeps an entry loading until tick sees its child ready or
// terminally down) lives in server_models_sched, which needs a server_models reference

static void test_router_queue_protected(testing & t) {
    // an exact (model, replica) entry protects only that replica
    std::vector<server_queue_entry_ref> q1 = { { "A", 2 } };
    t.assert_true ("exact entry protects its replica",  server_queue_protected(q1, "A", 2));
    t.assert_true("other replica of the model is evictable", !server_queue_protected(q1, "A", 0));
    t.assert_true("other replica 3 is evictable",       !server_queue_protected(q1, "A", 3));
    t.assert_true("another model is not protected",     !server_queue_protected(q1, "B", 0));

    // the legacy any-replica (-1) entry protects every replica of the model
    std::vector<server_queue_entry_ref> q2 = { { "A", -1 } };
    t.assert_true("legacy entry protects replica 0", server_queue_protected(q2, "A", 0));
    t.assert_true("legacy entry protects replica 3", server_queue_protected(q2, "A", 3));
    t.assert_true("legacy entry does not protect another model", !server_queue_protected(q2, "B", 0));

    // a queued waiter of one model does not exclude the replicas of another one:
    // the defect was find_any() marking every replica of a model queued whenever ANY
    // request of it is queued, which could empty the victim set and stall admission
    std::vector<server_queue_entry_ref> q3 = { { "A", 2 }, { "B", 0 } };
    t.assert_true ("B#0 protected by its own entry", server_queue_protected(q3, "B", 0));
    t.assert_true("B#1 not protected by A's waiter", !server_queue_protected(q3, "B", 1));
    t.assert_true("A#0 not protected by B's waiter", !server_queue_protected(q3, "A", 0));

    t.assert_true("empty queue protects nothing", !server_queue_protected({}, "A", 0));
}

static void test_router_pool_device_select(testing & t) {
    // the deployed failure shape: original on D1, replicas on D3-D5, pool D3-D7
    const std::vector<std::string> pool   = { "D3", "D4", "D5", "D6", "D7" };
    const std::vector<std::string> occupied = { "D0", "D1", "D3", "D4", "D5" };
    const auto yes = [](const std::string &) { return true; };
    const auto no  = [](const std::string &) { return false; };

    // the free eligible device is picked, in pool order
    t.assert_equal("free pool device selected", std::string("D6"),
            server_pool_device_select(pool, occupied, "", yes, yes));

    // pool order is the preference rule: D6 before D7
    t.assert_equal("pool order preserved", std::string("D6"),
            server_pool_device_select(pool, occupied, "", yes, yes));

    // the previous device of this replica wins when free and in the pool
    t.assert_equal("preferred free device wins", std::string("D7"),
            server_pool_device_select(pool, occupied, "D7", yes, yes));

    // a preferred device that is occupied or off-pool falls back to the pool scan
    t.assert_equal("occupied preferred falls back", std::string("D6"),
            server_pool_device_select(pool, occupied, "D4", yes, yes));
    t.assert_equal("off-pool preferred falls back", std::string("D6"),
            server_pool_device_select(pool, occupied, "D2", yes, yes));

    // a device that does not accommodate the model is skipped, order kept
    const auto accomm = [](const std::string & d) { return d != "D6"; };
    t.assert_equal("non-accommodating device skipped", std::string("D7"),
            server_pool_device_select(pool, occupied, "", accomm, yes));

    // the measurable fallback ignores memory, an unmeasurable device is kept out
    const auto measurable = [](const std::string & d) { return d == "D7"; };
    t.assert_equal("measurable fallback", std::string("D7"),
            server_pool_device_select(pool, occupied, "", no, measurable));
    t.assert_equal("unmeasurable fallback excluded", std::string(""),
            server_pool_device_select(pool, occupied, "", no, no));

    // a fully occupied pool has no destination
    t.assert_equal("exhausted pool", std::string(""),
            server_pool_device_select(pool, { "D0", "D1", "D3", "D4", "D5", "D6", "D7" }, "", yes, yes));
}

static void test_router_memory_deficit(testing & t) {
    // the deployed failure shape, in MiB: footprint 25 GiB, 32 GiB devices, 32 MiB margin.
    // the model's measurement has one device row (the replica-0 device D1), replicas 0-3
    // hold ~25 GiB on D1, D3, D4, D5, so ~7 GiB are free on the occupied devices
    const size_t GiB = 1024ull * 1024ull * 1024ull;
    const size_t footprint = 25 * GiB;
    const int64_t margin = 32ll * 1024ll * 1024ll;
    const std::vector<std::pair<std::string, size_t>> rows = { { "D1", footprint } };
    const int64_t tight = (int64_t) (7 * GiB);

    // no designated device: the measured row is evaluated against its own device.
    // this is the old evaluation order: the unplaced replica is checked on D1, a device it
    // will never load on, which triggered the eviction of unrelated models and the stall
    const auto avail_occupied = [&tight](const std::string & d) -> int64_t {
        return d == "D1" || d == "D3" || d == "D4" || d == "D5" ? tight : INT64_MAX;
    };
    const auto no_probe = [](const std::string &) -> int64_t { return INT64_MAX; };
    auto res = server_memory_deficit(rows, "", avail_occupied, no_probe, margin);
    t.assert_equal("unplaced: deficit on the replica-0 device", (size_t) 1, res.count("D1"));
    t.assert_equal("unplaced: deficit size", footprint - (size_t) tight + (size_t) margin, res.at("D1"));

    // designated destination D6, free with the full device capacity: it fits, no deficit.
    // admission now follows the destination, the occupied devices above no longer decide it
    const auto avail_dest = [&avail_occupied](const std::string & d) -> int64_t {
        return d == "D6" ? (int64_t) (32 * GiB) : avail_occupied(d);
    };
    const auto probe_32 = [](const std::string & d) -> int64_t {
        return d == "D6" ? (int64_t) (32 * GiB) : INT64_MAX;
    };
    res = server_memory_deficit(rows, "D6", avail_dest, probe_32, margin);
    t.assert_true("destination D6 fits", res.empty());

    // destination probed (never reported): same result through the probe path
    res = server_memory_deficit(rows, "D6", no_probe, probe_32, margin);
    t.assert_true("destination D6 fits via probe", res.empty());

    // genuine device-memory exhaustion on the destination: the deficit is reported
    const auto avail_tight_dest = [&tight](const std::string & d) -> int64_t {
        return d == "D6" ? tight : INT64_MAX;
    };
    res = server_memory_deficit(rows, "D6", avail_tight_dest, no_probe, margin);
    t.assert_equal("destination short: deficit reported", (size_t) 1, res.count("D6"));
    t.assert_equal("destination short: deficit size", footprint - (size_t) tight + (size_t) margin, res.at("D6"));

    // an unprobeable destination stays unchecked, as before
    res = server_memory_deficit(rows, "D9", no_probe, no_probe, margin);
    t.assert_true("unprobeable destination unchecked", res.empty());

    // a destination that accommodates the footprint exactly at the margin boundary fits
    const int64_t exact = (int64_t) footprint + margin;
    const auto avail_exact = [&exact](const std::string & d) -> int64_t {
        return d == "D6" ? exact : INT64_MAX;
    };
    res = server_memory_deficit(rows, "D6", avail_exact, no_probe, margin);
    t.assert_true("footprint at the margin boundary fits", res.empty());
}

static void test_router_session_key(testing & t) {
    t.assert_true("empty in, empty out", server_session_key_of("").empty());

    const std::string k1 = server_session_key_of("conv-1");
    t.assert_equal("16 lowercase hex", (size_t) 16, k1.size());
    t.assert_true("hex chars", k1.find_first_not_of("0123456789abcdef") == std::string::npos);
    t.assert_true("stable", k1 == server_session_key_of("conv-1"));
    t.assert_true("distinct", k1 != server_session_key_of("conv-2"));

    // beyond the 256-byte limit the key does not depend on the tail
    t.assert_true("length limited",
            server_session_key_of(std::string(256, 'a') + std::string(44, 'x'))
         == server_session_key_of(std::string(256, 'a') + std::string(44, 'y')));
}

static void test_router_tracker(testing & t) {
    server_models::conv_model_tracker tracker;
    const int64_t base = ggml_time_ms();
    uint64_t tk = tracker.remember("k1", "m", 0);
    t.assert_true("remember returns ticket", tk != 0);
    t.assert_true("alive", tracker.alive("k1", tk));

    auto e = tracker.lookup_at("k1", base + 5000);
    t.assert_true("lookup", e.has_value() && e->model == "m" && e->replica_id == 0);

    // ttl expiry, timestamps are relative to the remember()
    tracker.ttl_ms = 100;
    t.assert_true("within ttl", tracker.lookup_at("k1", base + 50).has_value());
    t.assert_true("expired", !tracker.lookup_at("k1", base + 5000).has_value());
    t.assert_true("ticket dead after expiry", !tracker.alive("k1", tk));

    // forget_replica keeps other replicas
    tracker.ttl_ms = -1;
    uint64_t tk0 = tracker.remember("a", "m", 0);
    tracker.remember("b", "m", 1);
    tracker.remember("c", "m2", 0);
    tracker.forget_replica("m", 0);
    t.assert_true("replica 0 forgotten", !tracker.alive("a", tk0));
    t.assert_true("replica 1 kept", tracker.lookup("b").has_value());
    t.assert_true("other model kept", tracker.lookup("c").has_value());
}

static void test_kv_coordination_validation(testing & t) {
    auto expect_err = [&t](const char * name, common_params p, std::vector<kv_affinity_surface> s, const std::string & msg) {
        std::string got; bool threw = false;
        try { server_validate_kv_config(p, s); } catch (const std::invalid_argument & e) { threw = true; got = e.what(); }
        t.assert_true(std::string(name) + " throws", threw);
        t.assert_true(std::string(name) + " exact", got == msg);
    };
    common_params base;
    server_validate_kv_config(base, {});
    t.assert_true("compat no-op", true);
    { auto p = base; p.kv_cpu_range = "7-0"; expect_err("malformed", p, {}, "KV_CPU_RANGE is malformed or reversed: '7-0'"); }
    { auto p = base; p.kv_cpu_range = "400-405"; expect_err("unavail", p, {}, "KV_CPU_RANGE references unavailable CPU(s): 400-405"); }
    { auto p = base; p.kv_cpu_range = "24-27"; expect_err("24-27", p, {}, "KV_CPU_RANGE references unavailable CPU(s): 24-27"); }
    { auto p = base; p.kv_cpu_strict = "2"; expect_err("strict", p, {}, "KV_CPU_STRICT must be 0 or 1"); }
    { auto p = base; p.kv_cpu_strict = "1"; expect_err("strict-norange", p, {}, "KV_CPU_STRICT requires KV_CPU_RANGE (strict needs a range to bind)"); }
    { auto p = base; p.kv_threads = "0"; expect_err("threads", p, {}, "KV_THREADS must be positive"); }
    { auto p = base; p.kv_cpu_range = "0-3"; p.kv_threads = "5"; expect_err("over-popcount", p, {}, "KV_THREADS (5) exceeds the CPU count of KV_CPU_RANGE (4)"); }
    { auto p = base; p.kv_cpu_range = "10-15"; expect_err("tmplA", p, {{"router definition \"engineer\"", "CPU_RANGE", "6-11"}}, "ERROR: CPU affinity overlap detected in router definition \"engineer\": CPU_RANGE=6-11 conflicts with KV_CPU_RANGE=10-15. Overlapping logical CPUs: 10-11. Inference and persistent KV cache CPU ranges must not overlap."); }
    { auto p = base; p.kv_cpu_range = "12-19"; expect_err("tmplB", p, {{".env", "CPU_RANGE", "0-15"}}, "ERROR: CPU affinity overlap detected in .env: CPU_RANGE=0-15 conflicts with KV_CPU_RANGE=12-19. Overlapping logical CPUs: 12-15. Inference and persistent KV cache CPU ranges must not overlap."); }
    { auto p = base; p.kv_cpu_range = "18-19"; expect_err("tmplC", p, {{"router definition \"orchestrator\"", "CPU_RANGE_BATCH", "16-19"}}, "ERROR: CPU affinity overlap detected in router definition \"orchestrator\": CPU_RANGE_BATCH=16-19 conflicts with KV_CPU_RANGE=18-19. Overlapping logical CPUs: 18-19. Batch inference and persistent KV cache CPU ranges must not overlap."); }
    { auto p = base; p.kv_cpu_range = "10-15"; expect_err("mask", p, {{".env", "CPU_MASK", "0xC00"}}, "ERROR: CPU affinity overlap detected in .env: CPU_MASK=0xC00 conflicts with KV_CPU_RANGE=10-15. Overlapping logical CPUs: 10-11. Inference and persistent KV cache CPU ranges must not overlap."); }
    { auto p = base; p.kv_cpu_range = "16-19"; server_validate_kv_config(p, {}); t.assert_true("warn-noop", true); }
}

static void test_kv_new_config_activation(testing & t) {
    // the inference-priority scheduling activates when any new-KV var is set,
    // all-unset stays on the byte-for-byte legacy path
    common_params base;
    t.assert_true("all unset", !server_kv_new_config(base));
    { auto p = base; p.kv_cpu_range = "0-3";                                t.assert_true("range", server_kv_new_config(p)); }
    { auto p = base; p.kv_cpu_strict = "0";                                 t.assert_true("strict 0", server_kv_new_config(p)); }
    { auto p = base; p.kv_cpu_strict = "1";                                 t.assert_true("strict 1", server_kv_new_config(p)); }
    { auto p = base; p.kv_threads = "2";                                    t.assert_true("threads", server_kv_new_config(p)); }
    { auto p = base; p.kv_cpu_range = "0-3"; p.kv_threads = "2";            t.assert_true("range+threads", server_kv_new_config(p)); }
    { auto p = base; p.kv_cpu_strict = "1"; p.kv_threads = "2";             t.assert_true("strict+threads", server_kv_new_config(p)); }
    { auto p = base; p.kv_cpu_range = "0-3"; p.kv_cpu_strict = "1";         t.assert_true("range+strict", server_kv_new_config(p)); }
    { auto p = base; p.kv_cpu_range = "0-3"; p.kv_cpu_strict = "1"; p.kv_threads = "2"; t.assert_true("all set", server_kv_new_config(p)); }
}

#if defined(__linux__)
static void test_kv_permit_pool(testing & t) {
    const std::string tmp = (std::filesystem::temp_directory_path() / "kv_permit_component_test").string();
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp);

    {
        server_kv_permit_pool pool(tmp, {}, false, 2);
        t.assert_true("two slots", pool.n_slots() == 2);
        t.assert_true("acquire 0", pool.acquire(0));
        t.assert_true("cap: held slot try fails", !pool.try_acquire(0));
        t.assert_true("acquire 1", pool.acquire(1));
        t.assert_true("cap: both held try fails", !pool.try_acquire(0) && !pool.try_acquire(1));
        pool.release(0);
        t.assert_true("re-acquire after release", pool.acquire(0));
        pool.release(0);
        pool.release(1);
        t.assert_true("acquired counted", pool.n_acquired() == 3);
    }

    {
        server_kv_permit_pool pool(tmp, {3, 7}, true, 2);
        t.assert_true("cpu 0 bound", pool.cpu(0) == 3);
        t.assert_true("cpu 1 bound", pool.cpu(1) == 7);
        t.assert_true("strict flag", pool.strict());
    }

    {
        server_kv_permit_pool pool(tmp, {}, false, 1);
        pool.shutdown();
        t.assert_true("shutdown defers acquire", !pool.acquire(0));
        t.assert_true("deferred counted", pool.n_deferred() == 1);
    }

    std::filesystem::remove_all(tmp);
}
#endif

// polls until f() is true, false on timeout
template <typename F>
static bool kv_wait_for(F f, int timeout_ms) {
    const auto t_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!f()) {
        if (std::chrono::steady_clock::now() >= t_end) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

// M7 handoff claim lifecycle: the claim is taken at enqueue (the reset-skip and the
// dispatch-defer predicate), handoffs are serialized, and what a handoff stages is
// committed while the claim is active. The sig-tracked reset losslessness: the state
// the reset would have saved is already committed. The dirty-slot fall-through to the
// eviction path is server-context dispatch logic, left to the 5c battery.
static void test_kv_handoff_claim(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir1 = fs::temp_directory_path() / ("test-kv-handoff-1-" + std::to_string(std::random_device{}()));
    const fs::path dir2 = fs::temp_directory_path() / ("test-kv-handoff-2-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir1);
    fs::create_directories(dir2);
    const std::string compat = "0123456789abcdef";

    {
        // no permit pool: the handoff still runs
        server_prompt_cache_disk disk(make_disk_params(dir1.string(), compat, 0));
        server_prompt_cache_state state = make_cache_state(138, 1, 1000);
        std::atomic<bool> gate{false};
        bool ran = false;

        t.assert_true("queue", disk.queue_handoff([&] {
            while (!gate.load()) { std::this_thread::yield(); }
            disk.save(state);
            ran = true;
        }));
        t.assert_true("claim at enqueue", disk.handoffs_in_flight() == 1);

        gate.store(true);
        t.assert_true("join", kv_wait_for([&] { return disk.handoffs_in_flight() == 0; }, 5000));
        t.assert_true("handoff ran", ran);
        disk.flush();
        t.assert_true("staged by the handoff", disk.is_committed(state.prompt.tokens));
        disk.drain();
    }

    {
        // serialized handoffs, the claim counts the queued and the running one
        server_prompt_cache_disk disk(make_disk_params(dir2.string(), compat, 0));
        server_prompt_cache_state a = make_cache_state(138, 1, 1000);
        server_prompt_cache_state b = make_cache_state(138, 2, 1000);
        std::atomic<bool> gate{false};
        bool ran1 = false;
        bool ran2 = false;

        t.assert_true("queue 1", disk.queue_handoff([&] {
            while (!gate.load()) { std::this_thread::yield(); }
            disk.save(a);
            ran1 = true;
        }));
        t.assert_true("queue 2", disk.queue_handoff([&] {
            disk.save(b);
            ran2 = true;
        }));
        t.assert_true("claim counts both", disk.handoffs_in_flight() == 2);

        gate.store(true);
        t.assert_true("join both", kv_wait_for([&] { return disk.handoffs_in_flight() == 0; }, 5000));
        t.assert_true("ran 1", ran1);
        t.assert_true("ran 2", ran2);
        disk.flush();
        t.assert_true("a committed", disk.is_committed(a.prompt.tokens));
        t.assert_true("b committed", disk.is_committed(b.prompt.tokens));
        t.assert_equal("no drops", (uint64_t) 0, disk.get_stats().n_writes_dropped);

        disk.drain();
        t.assert_true("queue after drain refused", !disk.queue_handoff([] {}));
    }

    fs::remove_all(dir1);
    fs::remove_all(dir2);
}

#if defined(__linux__)
// M7 binding policy (rev E 3.5): STRICT=1 binds the first-P of the sorted range and
// pins at acquisition, soft placement does not pin, THREADS only is CPU-unbound
static void test_kv_permit_binding(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-binding-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    cpu_set_t saved;
    cpu_set_t cur;
    sched_getaffinity(0, sizeof(saved), &saved);

    {
        server_kv_permit_pool pool(dir.string(), {1, 5, 9}, true, 2);
        t.assert_true("first-P sorted", pool.cpu(0) == 1 && pool.cpu(1) == 5);

        t.assert_true("acquire 0", pool.acquire(0));
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(1, &one);
        sched_getaffinity(0, sizeof(cur), &cur);
        t.assert_true("pinned to cpu 1", CPU_EQUAL(&cur, &one));
        pool.release(0);

        t.assert_true("acquire 1", pool.acquire(1));
        cpu_set_t five;
        CPU_ZERO(&five);
        CPU_SET(5, &five);
        sched_getaffinity(0, sizeof(cur), &cur);
        t.assert_true("re-pinned to cpu 5", CPU_EQUAL(&cur, &five));
        pool.release(1);
    }

    sched_setaffinity(0, sizeof(saved), &saved);

    {
        // soft placement: the permit caps workers, not CPU exclusivity
        server_kv_permit_pool pool(dir.string(), {1, 5, 9}, false, 2);
        t.assert_true("soft binding", pool.cpu(0) == 1 && !pool.strict());
        t.assert_true("acquire", pool.acquire(0));
        sched_getaffinity(0, sizeof(cur), &cur);
        t.assert_true("not pinned", CPU_EQUAL(&cur, &saved));
        pool.release(0);
    }

    {
        // THREADS only: a pure global cap
        server_kv_permit_pool pool(dir.string(), {}, false, 2);
        t.assert_true("cap slots", pool.n_slots() == 2);
        t.assert_true("cpu unbound", pool.cpu(0) == -1);
        t.assert_true("acquire", pool.acquire(0));
        sched_getaffinity(0, sizeof(cur), &cur);
        t.assert_true("not pinned", CPU_EQUAL(&cur, &saved));
        pool.release(0);
    }

    sched_setaffinity(0, sizeof(saved), &saved);
    fs::remove_all(dir);
}

// M7 deferral-not-loss (rev E 3.7 + section 6): a writer without a permit requeues and
// counts the deferral, drops keep the lost-work meaning; the per-job release leaves one
// DONE ticket per job, no permit held across the idle gate
static void test_kv_defer_not_loss(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-defer-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::string compat = "0123456789abcdef";

    auto params = make_disk_params(dir.string(), compat, 0);
    params.kv_threads = 1; // P = 1
    server_prompt_cache_disk disk(params);

    // an external holder takes the only permit
    server_kv_permit_pool holder(dir.string(), {}, false, 1);
    t.assert_true("holder takes the permit", holder.acquire(0));

    server_prompt_cache_state a = make_cache_state(138, 1, 1000);
    server_prompt_cache_state b = make_cache_state(138, 2, 1000);
    t.assert_true("save a", disk.save(a));
    t.assert_true("save b", disk.save(b));

    t.assert_true("deferred counted", kv_wait_for([&] { return disk.get_stats().n_writes_deferred >= 1; }, 5000));
    t.assert_equal("drops unchanged", (uint64_t) 0, disk.get_stats().n_writes_dropped);
    t.assert_true("nothing committed yet", !disk.is_committed(a.prompt.tokens) && !disk.is_committed(b.prompt.tokens));

    holder.release(0);

    t.assert_true("a lands", kv_wait_for([&] { return disk.is_committed(a.prompt.tokens); }, 10000));
    t.assert_true("b lands", kv_wait_for([&] { return disk.is_committed(b.prompt.tokens); }, 10000));
    t.assert_equal("drops still zero", (uint64_t) 0, disk.get_stats().n_writes_dropped);

    // the holder DONE + one DONE per job, nothing left PENDING: a batch-spanning hold
    // would leave a single DONE and fail this
    const auto tickets_ok = [&] {
        std::vector<uint32_t> states;
        for (const auto & e : fs::recursive_directory_iterator(dir)) {
            if (e.path().extension() != ".tickets") {
                continue;
            }
            std::ifstream f(e.path(), std::ios::binary);
            const std::string buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            for (size_t off = 0; off + 32 <= buf.size(); off += 32) {
                uint32_t state = 0;
                memcpy(&state, buf.data() + off + 12, sizeof(state));
                states.push_back(state);
            }
        }
        size_t n_done = 0;
        for (uint32_t s : states) {
            if (s == 0) { return false; } // PENDING: a permit is held
            if (s == 1) { n_done++; }
        }
        return n_done >= 3 && states.size() >= 2 &&
               states[states.size() - 1] == 1 && states[states.size() - 2] == 1;
    };
    t.assert_true("per-job release", kv_wait_for(tickets_ok, 3000));

    disk.drain();
    fs::remove_all(dir);
}

// the ticket states of every .tickets file under dir, 32B records, state u32 LE at offset 12
static std::vector<uint32_t> kv_read_tickets(const std::filesystem::path & dir) {
    namespace fs = std::filesystem;

    std::vector<uint32_t> states;
    for (const auto & e : fs::recursive_directory_iterator(dir)) {
        if (e.path().extension() != ".tickets") {
            continue;
        }
        std::ifstream f(e.path(), std::ios::binary);
        const std::string buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        for (size_t off = 0; off + 32 <= buf.size(); off += 32) {
            uint32_t state = 0;
            memcpy(&state, buf.data() + off + 12, sizeof(state));
            states.push_back(state);
        }
    }
    return states;
}

// rev E 3.4: a holder killed mid-hold releases the flock, the successor is admitted and
// the dead ticket is pruned by the PID-reuse-safe liveness check; the lock file inode is
// never unlinked or recreated
static void test_kv_permit_crash_recovery(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-crash-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool pool(dir.string(), {}, false, 1);
    t.assert_true("pool ready", pool.n_slots() == 1);

    struct stat st1;
    t.assert_true("lock exists", stat((dir / ".kv-permits" / "worker0.lock").c_str(), &st1) == 0);

    int pipefd[2];
    t.assert_true("pipe", pipe(pipefd) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        // the holder: take the permit, signal, wait to be killed
        close(pipefd[0]);
        server_kv_permit_pool holder(dir.string(), {}, false, 1);
        if (holder.n_slots() != 1 || !holder.acquire(0)) {
            _exit(1);
        }
        char ready = 'R';
        ssize_t wr = write(pipefd[1], &ready, 1);
        (void) wr;
        pause();
        _exit(0);
    }

    close(pipefd[1]);
    char ready = 0;
    ssize_t rd = read(pipefd[0], &ready, 1);
    close(pipefd[0]);
    t.assert_true("holder ready", rd == 1 && ready == 'R');

    kill(pid, SIGKILL);
    int status = 0;
    waitpid(pid, &status, 0);
    t.assert_true("holder killed", WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

    const auto t0 = std::chrono::steady_clock::now();
    t.assert_true("successor admitted", pool.acquire(0));
    const int64_t recovery_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    t.assert_true("recovery bounded", recovery_ms <= 2000);

    // the dead holder's ticket is pruned, the successor's is pending until the release
    const std::vector<uint32_t> states = kv_read_tickets(dir);
    bool pruned = false;
    for (uint32_t s : states) {
        if (s == 2) { pruned = true; }
    }
    t.assert_true("dead ticket pruned", pruned);

    pool.release(0);

    struct stat st2;
    t.assert_true("lock still exists", stat((dir / ".kv-permits" / "worker0.lock").c_str(), &st2) == 0);
    t.assert_true("inode never recreated", st1.st_ino == st2.st_ino);

    fs::remove_all(dir);
}

// rev E 3.3 + Q3(a): a parked waiter holds no CPU while capacity is unavailable, the
// 500 ms backstop rechecks cost ~nothing over the window
static void test_kv_permit_dormancy(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-dormant-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool pool(dir.string(), {}, false, 1);
    t.assert_true("holder acquires", pool.acquire(0));

    struct dorm_result { double cpu; double wall; };

    int pipefd[2];
    t.assert_true("pipe", pipe(pipefd) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        // the parked waiter: acquire blocks until the holder releases, then reports
        close(pipefd[0]);
        server_kv_permit_pool waiter(dir.string(), {}, false, 1);
        if (waiter.n_slots() != 1) {
            _exit(1);
        }
        const auto t0 = std::chrono::steady_clock::now();
        const bool got = waiter.acquire(0);
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

        dorm_result res{};
        struct rusage ru;
        getrusage(RUSAGE_SELF, &ru);
        res.cpu  = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6;
        res.cpu += ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
        res.wall = wall;

        ssize_t wr = write(pipefd[1], &res, sizeof(res));
        (void) wr;
        close(pipefd[1]);
        _exit(got ? 0 : 1);
    }

    close(pipefd[1]);

    // the dormancy window: the waiter parks in FUTEX_WAIT with the capacity held
    std::this_thread::sleep_for(std::chrono::milliseconds(2000));
    pool.release(0);

    dorm_result res{};
    size_t n_read = 0;
    unsigned char * p = (unsigned char *) &res;
    while (n_read < sizeof(res)) {
        ssize_t rd = read(pipefd[0], p + n_read, sizeof(res) - n_read);
        if (rd <= 0) { break; }
        n_read += (size_t) rd;
    }
    close(pipefd[0]);

    int status = 0;
    waitpid(pid, &status, 0);

    t.assert_true("waiter acquired after release", WIFEXITED(status) && WEXITSTATUS(status) == 0);
    t.assert_true("waited the window", n_read == sizeof(res) && res.wall >= 1.5);
    t.assert_true("near-zero cpu while parked", n_read == sizeof(res) && res.cpu <= 0.05);

    fs::remove_all(dir);
}

// rev E 3.4: the permit fds are O_CLOEXEC, no coordination fd leaks into an exec'd child
static void test_kv_permit_fd_cloexec(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-fd-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool pool(dir.string(), {}, false, 1);
    t.assert_true("pool ready", pool.n_slots() == 1);

    // positive control: the parent's own fd table does hold the coordination fds
    bool parent_has = false;
    for (const auto & e : fs::directory_iterator("/proc/self/fd")) {
        char target[512];
        ssize_t n = readlink(e.path().c_str(), target, sizeof(target) - 1);
        if (n <= 0) { continue; }
        target[n] = 0;
        if (strstr(target, ".kv-permits") != nullptr) {
            parent_has = true;
        }
    }
    t.assert_true("parent fds present", parent_has);

    int pipefd[2];
    t.assert_true("pipe", pipe(pipefd) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        // the exec'd child: the CLOEXEC fds are gone from its table
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        execlp("sh", "sh", "-c", "ls -l /proc/self/fd/", (char *) nullptr);
        _exit(1);
    }

    close(pipefd[1]);
    std::string out;
    char buf[4096];
    ssize_t rd;
    while ((rd = read(pipefd[0], buf, sizeof(buf))) > 0) {
        out.append(buf, (size_t) rd);
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);

    t.assert_true("child ran", WIFEXITED(status) && WEXITSTATUS(status) == 0 && !out.empty());
    t.assert_true("no coordination fd leaked", out.find(".kv-permits") == std::string::npos);

    fs::remove_all(dir);
}

// rev E 3.6: a new generation re-opens the same inodes, a stale held hint from a dead
// generation is ignored (flock is the authority), mixed old/new writers converge
static void test_kv_permit_generations(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-gens-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    // gen1: the files come into being, a child takes slot 0 and exits without releasing
    server_kv_permit_pool gen1(dir.string(), {}, false, 1);
    t.assert_true("gen1 ready", gen1.n_slots() == 1);

    struct stat st1;
    t.assert_true("lock exists", stat((dir / ".kv-permits" / "worker0.lock").c_str(), &st1) == 0);

    int pipefd[2];
    t.assert_true("pipe", pipe(pipefd) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        close(pipefd[0]);
        server_kv_permit_pool child_pool(dir.string(), {}, false, 1);
        if (child_pool.n_slots() != 1 || !child_pool.acquire(0)) {
            _exit(1);
        }
        char ready = 'R';
        ssize_t wr = write(pipefd[1], &ready, 1);
        (void) wr;
        _exit(0); // the generation ends without a release, the table hint stays stale
    }

    close(pipefd[1]);
    char ready = 0;
    ssize_t rd = read(pipefd[0], &ready, 1);
    close(pipefd[0]);
    t.assert_true("gen1 child held", rd == 1 && ready == 'R');

    int status = 0;
    waitpid(pid, &status, 0);
    t.assert_true("gen1 child exited", WIFEXITED(status) && WEXITSTATUS(status) == 0);

    // gen2: the same inodes, the stale hint is not consulted as truth
    server_kv_permit_pool gen2(dir.string(), {}, false, 1);

    struct stat st2;
    t.assert_true("lock still exists", stat((dir / ".kv-permits" / "worker0.lock").c_str(), &st2) == 0);
    t.assert_true("inode never recreated", st1.st_ino == st2.st_ino);

    t.assert_true("gen2 admits over the stale hint", gen2.acquire(0));

    // mixed: gen2 holds slot 0, a third generation sees it busy and another slot free
    server_kv_permit_pool gen3(dir.string(), {}, false, 2);
    t.assert_true("busy slot try fails", !gen3.try_acquire(0));
    t.assert_true("free slot admits", gen3.try_acquire(1));

    gen3.release(1);
    gen2.release(0);

    fs::remove_all(dir);
}

static uint64_t kv_now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// sorts in place and prints the distribution, the Q3 numbers are owner deliverables
static void kv_report_dist(const char * name, std::vector<double> & v) {
    if (v.empty()) {
        // an all-reads-failed run must be visibly distinct from real data
        printf("%s: EMPTY - no trials reported\n", name);
        fflush(stdout);
        return;
    }
    std::sort(v.begin(), v.end());
    printf("%s: trials=%zu min=%.0f median=%.0f p95=%.0f max=%.0f\n",
            name, v.size(), v.front(), v[v.size() / 2], v[(size_t) (0.95 * (v.size() - 1))], v.back());
    fflush(stdout);
}

// rev E 3.2 + 7.7: the per-slot ticket FIFO admits in arrival order, a waiter blocked on
// a contended slot does not gate the other slots
static void test_kv_permit_fairness(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-fair-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool holder(dir.string(), {}, false, 2);
    t.assert_true("holder takes slot 0", holder.acquire(0));

    // no cross-slot head-of-line blocking: slot 1 admits while slot 0 is contended
    {
        server_kv_permit_pool probe(dir.string(), {}, false, 2);
        t.assert_true("no cross-slot HOL", probe.try_acquire(1));
        probe.release(1);
    }

    constexpr int n_waiters = 4;
    std::vector<std::thread> waiters;
    std::vector<uint64_t> admission_us(n_waiters, 0);
    std::vector<bool> admitted(n_waiters, false);

    for (int i = 0; i < n_waiters; i++) {
        waiters.emplace_back([&, i] {
            server_kv_permit_pool wp(dir.string(), {}, false, 2);
            const bool got = wp.acquire(0);
            admission_us[i] = kv_now_us();
            admitted[i] = got;
            if (got) { wp.release(0); }
        });
        // the stagger keeps the ticket arrival order unambiguous
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // one release, the FIFO cascade admits the rest
    holder.release(0);

    for (auto & w : waiters) {
        w.join();
    }

    bool all = true;
    bool order = true;
    for (int i = 0; i < n_waiters; i++) {
        if (!admitted[i]) { all = false; }
        if (i > 0 && admission_us[i] < admission_us[i - 1]) { order = false; }
    }
    t.assert_true("all admitted", all);
    t.assert_true("FIFO arrival order", order);

    // bounded waits: the cascade gaps stay small once the first wake lands
    uint64_t max_gap = 0;
    for (int i = 1; i < n_waiters; i++) {
        const uint64_t gap = admission_us[i] - admission_us[i - 1];
        if (gap > max_gap) { max_gap = gap; }
    }
    printf("kv_permit_fairness: max_gap_us=%llu\n", (unsigned long long) max_gap);
    fflush(stdout);
    t.assert_true("bounded cascade", max_gap <= 100000);

    fs::remove_all(dir);
}

// rev E 3.7 + 7.1: more children than permits, the cap holds globally, every child
// completes its acquisitions and the deferral accounting stays visible
static void test_kv_permit_cap_children(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-cap-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    constexpr int n_children = 6;
    constexpr int k_acquires  = 20;
    constexpr int n_slots     = 2;

    server_kv_permit_pool probe(dir.string(), {}, false, n_slots); // creates the coordination files
    t.assert_true("slots", probe.n_slots() == n_slots);

    // the shared table, held_pid is the second word of each 16B slot after the 16B header
    const int table_fd = open((dir / ".kv-permits" / "table").c_str(), O_RDONLY);
    t.assert_true("table open", table_fd >= 0);
    void * table_map = mmap(nullptr, 16 + (size_t) 512 * 16, PROT_READ, MAP_SHARED, table_fd, 0);
    t.assert_true("table mmap", table_map != MAP_FAILED);
    const uint32_t * slots = (const uint32_t *) ((char *) table_map + 16);

    struct child_result { int count; uint64_t deferred; };

    std::vector<pid_t> pids;
    std::vector<int> read_fds;

    for (int i = 0; i < n_children; i++) {
        int pipefd[2];
        t.assert_true("pipe", pipe(pipefd) == 0);
        read_fds.push_back(pipefd[0]);

        pid_t pid = fork();
        t.assert_true("fork", pid >= 0);
        pids.push_back(pid);

        if (pid == 0) {
            close(pipefd[0]);
            server_kv_permit_pool wp(dir.string(), {}, false, n_slots);
            int count = 0;
            for (int attempt = 0; attempt < 5000 && count < k_acquires; attempt++) {
                bool got = false;
                for (int s = 0; s < n_slots; s++) {
                    if (wp.try_acquire(s)) {
                        count++;
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        wp.release(s);
                        got = true;
                        break;
                    }
                }
                if (!got) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            }
            child_result res{count, wp.n_deferred()};
            ssize_t wr = write(pipefd[1], &res, sizeof(res));
            (void) wr;
            close(pipefd[1]);
            _exit(count >= k_acquires ? 0 : 1);
        }

        close(pipefd[1]);
    }

    // sample the table while the children contend
    uint32_t max_holds = 0;
    const auto t_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
    while (std::chrono::steady_clock::now() < t_end) {
        uint32_t holds = 0;
        for (int s = 0; s < n_slots; s++) {
            if (slots[s * 4 + 1] != 0) { holds++; }
        }
        if (holds > max_holds) { max_holds = holds; }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    int total = 0;
    uint64_t total_deferred = 0;
    bool all_done = true;
    for (int i = 0; i < n_children; i++) {
        child_result res{};
        const ssize_t rd = read(read_fds[i], &res, sizeof(res));
        close(read_fds[i]);
        int status = 0;
        waitpid(pids[i], &status, 0);
        if (rd != (ssize_t) sizeof(res) || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            all_done = false;
        } else {
            total += res.count;
            total_deferred += res.deferred;
        }
    }

    printf("kv_permit_cap_children: max_holds=%u total=%d deferred=%u\n", max_holds, total, (unsigned) total_deferred);
    fflush(stdout);

    t.assert_true("all children done", all_done);
    t.assert_true("cap held", max_holds <= (uint32_t) n_slots);
    t.assert_true("no loss at scale", total == n_children * k_acquires);
    t.assert_true("deferral accounting visible", total_deferred > 0);

    munmap(table_map, 16 + (size_t) 512 * 16);
    close(table_fd);
    fs::remove_all(dir);
}

// Q3(a): the release->wake latency, the normal case is the FUTEX_WAKE path far below the
// 500 ms backstop, steady-state waiters stay dormant
static void test_kv_q3_wakeup_overhead(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-wake-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool holder(dir.string(), {}, false, 1);

    constexpr int kTrials = 25;
    std::vector<double> latencies;
    std::atomic<uint64_t> t_release{0};
    bool all_got = true;

    for (int i = 0; i < kTrials; i++) {
        t.assert_true("holder acquires", holder.acquire(0));

        std::atomic<bool> got{false};
        uint64_t latency_us = 0;
        std::thread waiter([&] {
            server_kv_permit_pool wp(dir.string(), {}, false, 1);
            const bool g = wp.acquire(0);
            latency_us = kv_now_us() - t_release.load();
            got.store(g);
            if (g) { wp.release(0); }
        });

        // let the waiter park in the backstop wait
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        t_release.store(kv_now_us());
        holder.release(0);
        waiter.join();

        if (!got.load()) { all_got = false; }
        latencies.push_back(latency_us / 1000.0); // ms
    }

    kv_report_dist("kv_q3_wakeup_overhead (ms)", latencies);
    t.assert_true("all woken", all_got);
    t.assert_true("wake far below the backstop", latencies.size() == kTrials && latencies.back() < 500.0);

    fs::remove_all(dir);
}

// Q3(b): the crash-recovery latency, the dead holder cannot issue the wake, the waiter's
// 500 ms backstop recheck bounds it; the stagger varies the backstop phase so the
// distribution is not an artifact
static void test_kv_q3_crash_recovery_latency(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-crashlat-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    struct shared_state { std::atomic<uint64_t> t_kill; };
    void * shm = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    t.assert_true("shm", shm != MAP_FAILED);
    shared_state * sh = (shared_state *) shm;

    constexpr int kTrials = 25;
    std::vector<double> latencies;
    bool all_got = true;

    for (int i = 0; i < kTrials; i++) {
        int hpipe[2];
        t.assert_true("hpipe", pipe(hpipe) == 0);

        pid_t holder_pid = fork();
        t.assert_true("hfork", holder_pid >= 0);
        if (holder_pid == 0) {
            close(hpipe[0]);
            server_kv_permit_pool hp(dir.string(), {}, false, 1);
            if (hp.n_slots() != 1 || !hp.acquire(0)) { _exit(1); }
            char r = 'R';
            ssize_t wr = write(hpipe[1], &r, 1);
            (void) wr;
            pause();
            _exit(0);
        }
        close(hpipe[1]);
        char r = 0;
        ssize_t rd = read(hpipe[0], &r, 1);
        close(hpipe[0]);
        t.assert_true("holder ready", rd == 1 && r == 'R');

        int wpipe[2];
        t.assert_true("wpipe", pipe(wpipe) == 0);
        sh->t_kill.store(0);

        pid_t waiter_pid = fork();
        t.assert_true("wfork", waiter_pid >= 0);
        if (waiter_pid == 0) {
            close(wpipe[0]);
            server_kv_permit_pool wp(dir.string(), {}, false, 1);
            if (wp.n_slots() != 1) { _exit(1); }
            char p = 'P';
            ssize_t wr = write(wpipe[1], &p, 1);
            (void) wr;
            const bool got = wp.acquire(0);
            const uint64_t lat = kv_now_us() - sh->t_kill.load();
            ssize_t wr2 = write(wpipe[1], &lat, sizeof(lat));
            (void) wr2;
            close(wpipe[1]);
            _exit(got ? 0 : 1);
        }
        close(wpipe[1]);
        char p = 0;
        rd = read(wpipe[0], &p, 1);
        t.assert_true("waiter parking", rd == 1 && p == 'P');

        // the stagger varies where in the 500 ms cycle the kill lands
        std::this_thread::sleep_for(std::chrono::milliseconds(20 + (i * 17) % 400));
        sh->t_kill.store(kv_now_us());
        kill(holder_pid, SIGKILL);
        int status = 0;
        waitpid(holder_pid, &status, 0);

        uint64_t lat = 0;
        rd = read(wpipe[0], &lat, sizeof(lat)); // blocks until the waiter wakes and reports
        close(wpipe[0]);
        waitpid(waiter_pid, &status, 0);

        if (rd == (ssize_t) sizeof(lat) && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            latencies.push_back(lat / 1000.0); // ms
        } else {
            all_got = false;
        }
    }

    kv_report_dist("kv_q3_crash_recovery_latency (ms)", latencies);
    t.assert_true("all recovered", all_got);
    t.assert_true("recovery within the backstop bound", latencies.size() == kTrials && latencies.back() <= 1500.0);

    munmap(shm, 4096);
    fs::remove_all(dir);
}
#endif

static void test_router_tracker_death_cause(testing & t) {
    using cause_t = server_models::conv_model_tracker::ticket_death;
    server_models::conv_model_tracker tracker;

    // explicit client stop
    uint64_t tk = tracker.remember("s1", "m", 0);
    tracker.forget("s1");
    cause_t c = cause_t::stopped;
    t.assert_true("stop dead", !tracker.alive("s1", tk, &c));
    t.assert_true("stop cause", c == cause_t::stopped);

    // superseded by a newer same-key request
    uint64_t old_tk = tracker.remember("s2", "m", 0);
    uint64_t new_tk = tracker.remember("s2", "m", 1);
    c = cause_t::stopped;
    t.assert_true("superseded dead", !tracker.alive("s2", old_tk, &c));
    t.assert_true("superseded cause", c == cause_t::superseded);
    t.assert_true("new ticket alive", tracker.alive("s2", new_tk, &c));

    // internal reclaim (evict/swap/crash)
    uint64_t tk3 = tracker.remember("s3", "m", 0);
    tracker.forget_replica("m", 0);
    c = cause_t::stopped;
    t.assert_true("reclaim dead", !tracker.alive("s3", tk3, &c));
    t.assert_true("reclaim cause", c == cause_t::reclaimed);

    // ttl expiry is a server-side reclaim
    tracker.ttl_ms = 10;
    uint64_t tk4 = tracker.remember("s4", "m", 0);
    tracker.lookup_at("s4", ggml_time_ms() + 5000);
    c = cause_t::stopped;
    t.assert_true("expiry dead", !tracker.alive("s4", tk4, &c));
    t.assert_true("expiry cause", c == cause_t::reclaimed);
}

int main(int argc, char ** argv) {
    testing t;

    const char * verbose = getenv("LLAMA_TEST_VERBOSE");
    if (verbose) {
        t.verbose = std::string(verbose) == "1";
    }

    if (argc > 1) {
        t.set_filter(argv[1]);
    }

    t.test("server_tokens", test_server_tokens);
    t.test("server_prompt_cache_disk", test_server_prompt_cache_disk);
    t.test("file_lock_concurrent",     test_file_lock_concurrent);
    t.test("cache_disk_shared_ownership", test_cache_disk_shared_ownership);
    t.test("cache_disk_writer_exclusion", test_cache_disk_writer_exclusion);
    t.test("utf8",          test_utf8);
    t.test("sse",           test_sse);
    t.test("json_helpers",  test_json_helpers);
    t.test("lora_helpers",  test_lora_helpers);
    t.test("server_prompt_reuse", test_server_prompt_reuse);
    t.test("server_pipe",   test_server_pipe);
    t.test("decision_escape", test_decision_escape);
    t.test("rerank_template", test_rerank_template);
    t.test("decision_class_scores", test_decision_class_scores);
    t.test("decision_ocr_jev_validation", test_decision_ocr_jev_validation);
    t.test("decision_depth",  test_decision_depth);
    t.test("glob_match",      test_glob_match);
    t.test("dry_sequence_breakers", test_dry_sequence_breakers);
    t.test("stop_strings",    test_stop_strings);
    t.test("speech_convert",  test_speech_convert);
    t.test("pcm_f32_to_s16",  test_pcm_f32_to_s16);
    t.test("router_victim_order",   test_router_victim_order);
    t.test("router_place_replica",  test_router_place_replica);
    t.test("router_place_replica_device_priority", test_router_place_replica_device_priority);
    t.test("router_dupe_effective_max", test_router_dupe_effective_max);
    t.test("router_queue_protected", test_router_queue_protected);
    t.test("router_pool_device_select", test_router_pool_device_select);
    t.test("router_memory_deficit", test_router_memory_deficit);
    t.test("router_session_key",    test_router_session_key);
    t.test("router_tracker",        test_router_tracker);
    t.test("router_tracker_death_cause", test_router_tracker_death_cause);
    t.test("kv_coordination_validation", test_kv_coordination_validation);
    t.test("kv_new_config_activation", test_kv_new_config_activation);
    t.test("kv_handoff_claim", test_kv_handoff_claim);
#if defined(__linux__)
    t.test("kv_permit_pool", test_kv_permit_pool);
    t.test("kv_permit_binding", test_kv_permit_binding);
    t.test("kv_defer_not_loss", test_kv_defer_not_loss);
    t.test("kv_permit_crash_recovery", test_kv_permit_crash_recovery);
    t.test("kv_permit_dormancy", test_kv_permit_dormancy);
    t.test("kv_permit_fd_cloexec", test_kv_permit_fd_cloexec);
    t.test("kv_permit_generations", test_kv_permit_generations);
    t.test("kv_permit_fairness", test_kv_permit_fairness);
    t.test("kv_permit_cap_children", test_kv_permit_cap_children);
    t.test("kv_q3_wakeup_overhead", test_kv_q3_wakeup_overhead);
    t.test("kv_q3_crash_recovery_latency", test_kv_q3_crash_recovery_latency);
#endif

    return t.summary();
}
