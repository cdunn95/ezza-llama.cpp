#include "testing.h"

#include "../common/file-lock.h"
#include "../tools/server/server-cache-disk.h"
#include "../tools/server/server-chat.h"
#include "../tools/server/server-common.h"
#include "../tools/server/server-decision.h"
#include "../tools/server/server-queue.h"
#include "../tools/server/server-realtime.h"
#include "../tools/server/server-models-sched.h"
#include "../tools/server/server-models.h"
#include "../tools/server/server-kv-permit.h"
#include "../tools/server/server-schema.h"
#include "../tools/server/server-slot-sched.h"
#include "../tools/server/server-task.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <regex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <cstdio>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/file.h>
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
        // front() of an empty list is undefined: gate the read so a save that indexed nothing is
        // reported as a failed assertion instead of dereferencing garbage
        if (t.assert_equal("one file", (size_t) 1, disk.get_entries().size())) {
            t.assert_equal("size", (size_t) fs::file_size(dir / disk.get_entries().front().name), disk.size());
        }
        // the identical second save is skipped, the write counts quantify the dedup
        t.assert_equal("one file written", (uint64_t) 1, disk.get_stats().n_saves);
        t.assert_equal("duplicate write skipped", (uint64_t) 1, disk.get_stats().n_writes_dedup);
    }

    {
        // the files are found again after a restart
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        const auto other = make_cache_state(n_tok + 50, 2, 10);

        // front() of an empty list is undefined: gate the reads so a scan that found nothing is
        // reported as a failed assertion instead of dereferencing garbage
        if (t.assert_equal("scan", (size_t) 1, disk.get_entries().size())) {
            const auto & entry = disk.get_entries().front();
            t.assert_equal("n_tokens", n_tok, entry.tokens.size());
            t.assert_equal("tokens in the index", n_tok, entry.tokens.get_common_prefix(tokens));
            t.assert_equal("lookup", n_tok - 1, other.prompt.tokens.get_common_prefix(entry.tokens));
        }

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

        // a load that did not happen leaves checkpoints empty and front() of an empty list is
        // undefined: gate the read so the load that was expected and did not happen is reported
        // as a failed assertion instead of dereferencing garbage
        if (t.assert_true("a load was expected and did not happen, no checkpoint to read",
                !loaded.prompt.checkpoints.empty())) {
            const auto & ckpt     = *loaded.prompt.checkpoints.front();
            const auto & ckpt_ref = *state.prompt.checkpoints.front();
            t.assert_equal("checkpoint n_tokens", ckpt_ref.n_tokens, ckpt.n_tokens);
            t.assert_equal("checkpoint pos_min", ckpt_ref.pos_min, ckpt.pos_min);
            t.assert_equal("checkpoint pos_max", ckpt_ref.pos_max, ckpt.pos_max);
            t.assert_true("checkpoint data", ckpt.data_tgt == ckpt_ref.data_tgt && ckpt.data_dft.empty() && ckpt.data_spec == ckpt_ref.data_spec);
        }

        // same length, other last token: both are kept
        t.assert_true("save other", disk.save(make_cache_state(n_tok, 2, 1000)));
        disk.flush();
        t.assert_equal("two files", (size_t) 2, disk.get_entries().size());

        // a longer prompt replaces the prompts that are its prefix
        auto longer = make_cache_state(n_tok, 1, 1000);
        longer.prompt.tokens.push_back(3);
        t.assert_true("save longer", disk.save(longer));
        disk.flush();
        // back() of an empty list is undefined: gate the read so a merge that kept nothing is
        // reported as a failed assertion instead of dereferencing garbage
        if (t.assert_equal("prefix removed", (size_t) 2, disk.get_entries().size())) {
            t.assert_equal("longer is the newest", n_tok + 1, disk.get_entries().back().tokens.size());
        }
    }

    {
        // a file that is not a cache file is left alone
        const fs::path path_other = dir / "notes.cache";
        std::ofstream(path_other) << "not a cache file";

        // another model sees the files but cannot use them
        server_prompt_cache_disk disk(make_disk_params(dir, "fedcba9876543210", 0));
        // front() of an empty list is undefined: gate the reads so a scan that found nothing is
        // reported as a failed assertion instead of dereferencing garbage
        if (t.assert_equal("other compat, files", (size_t) 2, disk.get_entries().size())) {
            t.assert_equal("other compat, n_tokens", (size_t) 0, disk.get_entries().front().tokens.size());
            t.assert_true("other compat, size", disk.size() > 2000);
            t.assert_true("file name", string_starts_with(disk.get_entries().front().name, "0123456789abcdef-") && string_ends_with(disk.get_entries().front().name, ".cache"));
        }
    }

    {
        // room for two files of this size
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 4000));

        // front() of an empty list is undefined and the eviction below works on the name the index
        // holds: gate the reads so a scan that found nothing is reported as a failed assertion
        if (t.assert_true("the scan finds a file to evict", !disk.get_entries().empty())) {
            const std::string oldest = disk.get_entries().front().name;

            t.assert_true("save over the limit", disk.save(make_cache_state(n_tok, 4, 1000)));
            disk.flush();
            t.assert_equal("oldest removed", (size_t) 2, disk.get_entries().size());
            t.assert_true("oldest file removed", !fs::exists(dir / oldest));
            t.assert_true("too large", !disk.save(make_cache_state(n_tok, 5, 5000)));
        }
    }

    t.assert_true("other file is kept", fs::exists(dir / "notes.cache"));

    {
        // a truncated file cannot be read: the read path unlinks nothing, it quarantines the
        // entry and the other match is loaded in its place
        server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));
        // front() of an empty list is undefined and everything below works on the file the index
        // holds: gate the reads so a scan that found nothing is reported as a failed assertion
        if (t.assert_true("the scan finds a file to truncate", !disk.get_entries().empty())) {
            const auto & entry = disk.get_entries().front();
            const fs::path path = dir / entry.name;
            const std::string name_broken = entry.name;
            fs::resize_file(path, fs::file_size(path) - 1);

            server_prompt_cache_state loaded;
            t.assert_true("load with a broken file", disk.load(tokens, 0, 100000, loaded));

            // the truncation changes the size, so read() meets an identity that is no longer the one
            // on disk and throws stale before it can judge the content. Nothing is unlinked and the
            // stale verdict does not mark anything: the rescan that follows reindexes the file, its
            // header no longer adds up against the file and the entry comes back suspect with no
            // tokens. The corrupt entry and the healthy sibling are both still indexed
            t.assert_equal("broken file quarantined, not removed", (size_t) 2, disk.get_entries().size());
            t.assert_true("broken file kept on disk", fs::exists(path));

            // the quarantine is real and not merely a count: the entry of the truncated file is still
            // indexed, it is marked suspect and it offers no tokens to find()
            {
                bool found_broken = false;
                bool suspect_broken = false;
                size_t n_tokens_broken = 0;

                for (const auto & e : disk.get_entries()) {
                    if (e.name == name_broken) {
                        found_broken      = true;
                        suspect_broken    = e.suspect;
                        n_tokens_broken   = e.tokens.size();
                    }
                }

                t.assert_true("the truncated file is still indexed", found_broken);
                t.assert_true("the truncated file is suspect", suspect_broken);
                t.assert_equal("the truncated file offers no tokens", (size_t) 0, n_tokens_broken);
            }

            // front() of an empty list is undefined: gate the read so a broken index is reported
            // here as a failed assertion instead of crashing on a standard library that does not
            // throw on it
            if (t.assert_true("an entry survives to be truncated", !disk.get_entries().empty())) {
                const fs::path path_last = dir / disk.get_entries().front().name;
                fs::resize_file(path_last, fs::file_size(path_last) - 1);
                server_prompt_cache_disk disk_new(make_disk_params(dir, compat, 0));

                // a fresh instance knows no file, so every one of them goes through read_header() and
                // every one of them is indexed. A file that cannot be validated is indexed suspect
                // rather than dropped, which is what the old assertion of 0 claimed happened
                t.assert_equal("the scan indexes every file it finds", (size_t) 2, disk_new.get_entries().size());

                // the file truncated before the load is unreadable whatever front() resolved to above,
                // it was truncated once already and nothing puts it back. So this entry is indexed,
                // marked suspect and offers no tokens after a restart, it is not silently dropped
                bool found_scan   = false;
                bool suspect_scan = false;
                size_t n_tokens_scan = 0;

                for (const auto & e : disk_new.get_entries()) {
                    if (e.name == name_broken) {
                        found_scan      = true;
                        suspect_scan    = e.suspect;
                        n_tokens_scan   = e.tokens.size();
                    }
                }

                t.assert_true("the truncated file is indexed by the scan", found_scan);
                t.assert_true("the truncated file is suspect after a restart", suspect_scan);
                t.assert_equal("the truncated file offers no tokens after a restart", (size_t) 0, n_tokens_scan);
            }
        }
    }

    // its own directory: in the shared one an intact file is a valid fallback for load()
    const fs::path dir_crc = fs::temp_directory_path() / ("test-server-cache-disk-crc-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir_crc);

    {
        // a flipped payload byte fails the CRC check
        server_prompt_cache_disk disk(make_disk_params(dir_crc, compat, 0));
        t.assert_true("save for crc", disk.save(make_cache_state(n_tok, 9, 1000)));
        disk.flush();

        // front() of an empty list is undefined and everything below works on the file the save
        // just wrote: gate the reads so a save that indexed nothing is reported as a failure
        if (t.assert_true("the crc save indexed a file", !disk.get_entries().empty())) {
            const fs::path path_crc = dir_crc / disk.get_entries().front().name;
            const std::string name_crc = path_crc.filename().string();
            flip_byte(path_crc, sizeof(server_cache_disk_header) + n_tok * sizeof(llama_token) + 64);

            server_prompt_cache_state loaded;
            t.assert_true("load with a crc error", !disk.load(tokens, 0, 100000, loaded));

            // the flip changes neither the size nor the inode, so the identity the index holds is
            // still the identity of the file on disk and the read reaches the payload. The crc of the
            // main section fails there: the entry is marked suspect and nothing is unlinked, a
            // corrupt file is quarantined for the writer to reclaim, not deleted on the read path
            t.assert_true("crc file kept on disk", fs::exists(path_crc));
            t.assert_true("crc error counted", disk.get_stats().n_crc_errors == 1);

            bool found_crc = false;
            bool suspect_crc = false;

            for (const auto & e : disk.get_entries()) {
                if (e.name == name_crc) {
                    found_crc   = true;
                    suspect_crc = e.suspect;
                }
            }

            t.assert_true("the crc file is still indexed", found_crc);
            t.assert_true("the crc file is suspect", suspect_crc);
        }
    }

    fs::remove_all(dir_crc);

    // its own directory: as above, an intact file is a valid fallback for load()
    const fs::path dir_ver = fs::temp_directory_path() / ("test-server-cache-disk-ver-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir_ver);

    {
        // a version 2 file is rejected and quarantined
        server_prompt_cache_disk disk(make_disk_params(dir_ver, compat, 0));
        t.assert_true("save for version", disk.save(make_cache_state(n_tok, 8, 1000)));
        disk.flush();

        // front() of an empty list is undefined and everything below works on the file the save
        // just wrote: gate the reads so a save that indexed nothing is reported as a failure
        if (t.assert_true("the version save indexed a file", !disk.get_entries().empty())) {
            const fs::path path_v = dir_ver / disk.get_entries().front().name;
            {
                std::fstream f(path_v, std::ios::in | std::ios::out | std::ios::binary);
                f.seekp(4);
                const uint32_t version = 2;
                f.write((const char *) &version, sizeof(version));
            }

            server_prompt_cache_state loaded;
            t.assert_true("load version 2", !disk.load(tokens, 0, 100000, loaded));

            // read_header() rejects the version with a malformed error, read() catches that
            // type and turns it into a broken outcome, then mark_suspect flags the entry. No
            // stats counter covers this path. Nothing is unlinked, the writer reclaims the file
            t.assert_true("version 2 file kept on disk", fs::exists(path_v));

            bool found_v = false;
            bool suspect_v = false;

            for (const auto & e : disk.get_entries()) {
                if (e.name == path_v.filename().string()) {
                    found_v   = true;
                    suspect_v = e.suspect;
                }
            }

            t.assert_true("the version 2 file is still indexed", found_v);
            t.assert_true("the version 2 file is suspect", suspect_v);
        }
    }

    fs::remove_all(dir_ver);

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

        // front() of an empty list is undefined: gate the read so a save that indexed nothing is
        // reported as a failed assertion instead of dereferencing garbage
        if (!t.assert_true("shared, a indexed what it saved", !disk_a.get_entries().empty())) {
            fs::remove_all(dir);
            return;
        }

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

        // the count alone cannot tell a refresh that ran from one that never ran: an index nobody
        // refreshed also holds two entries, the two a saved itself. So the index is compared with
        // the files that are on disk, which only a refresh can bring into line
        {
            std::vector<std::string> on_disk;

            for (const auto & de : fs::directory_iterator(dir)) {
                if (de.path().extension() == ".cache") {
                    on_disk.push_back(de.path().filename().string());
                }
            }

            // the two comparisons below are vacuous on an empty directory, so the ground truth is
            // pinned first: b kept the two files that are not the removed one
            t.assert_equal("shared, two files on disk", (size_t) 2, on_disk.size());

            size_t n_on_disk_indexed = 0;
            size_t n_indexed_on_disk = 0;

            for (const auto & name : on_disk) {
                const bool indexed = std::any_of(disk_a.get_entries().begin(), disk_a.get_entries().end(),
                        [&name] (const server_prompt_cache_disk_entry & e) { return e.name == name; });

                if (indexed) {
                    ++n_on_disk_indexed;
                }
            }

            for (const auto & e : disk_a.get_entries()) {
                if (std::find(on_disk.begin(), on_disk.end(), e.name) != on_disk.end()) {
                    ++n_indexed_on_disk;
                }
            }

            t.assert_equal("shared, a indexes every file on disk", on_disk.size(), n_on_disk_indexed);
            t.assert_equal("shared, a indexes no file that is gone", on_disk.size(), n_indexed_on_disk);
        }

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

#if defined(__linux__)

//
// common_file_lock: the retry interval starts short and only grows to the old 100 ms rate
//


// PRESERVATION GUARD, not a regression test. The pre-change poll already called keep_waiting
// once per busy retry, so this is green on both sides. It pins the backoff schedule so a later
// change cannot quietly return the poll to a flat interval and lose the fast first retries.
// expected red against a flat-interval poll: UNVERIFIED, not built and not run
static void test_file_lock_poll_cadence(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-file-lock-cadence-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::string lock_path = (dir / ".lock").string();

    // a 300 ms hold crosses about 7 retries on the short-then-doubling schedule and 3 on a
    // flat 100 ms one, so 5 separates them with room for scheduling jitter on both sides
    constexpr int hold_ms = 300;

    int ready[2];
    t.assert_true("ready pipe", pipe(ready) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        close(ready[0]);
        // fresh descriptor: the parent holds nothing here, so no lock is inherited
        common_file_lock holder(lock_path);
        char flag = holder.acquire() ? 'R' : 'N';
        ssize_t wr = write(ready[1], &flag, 1);
        (void) wr;
        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
        holder.close();
        _exit(0);
    }

    close(ready[1]);
    char flag = 0;
    ssize_t rd = read(ready[0], &flag, 1);
    close(ready[0]);
    const bool holder_ready = (rd == 1 && flag == 'R');
    t.assert_true("holder took the lock", holder_ready);

    std::atomic<int> polls { 0 };
    bool got = false;
    if (holder_ready) {
        common_file_lock waiter(lock_path);
        got = waiter.acquire([&polls] { polls.fetch_add(1); return true; });
        waiter.close();
    }

    int status = 0;
    t.assert_true("holder exited", waitpid(pid, &status, 0) == pid);

    t.assert_true("waiter got the lock", got);
    t.assert_true("retries polled faster than the max interval", polls.load() >= 5);
    // the upper bound catches a poll loop that stopped sleeping
    t.assert_true("retries still sleep", polls.load() <= 40);

    fs::remove_all(dir);
}

// PRESERVATION GUARD, not a regression test, green on both sides. It pins the callback
// contract: exactly one poll per busy retry, so neither a dropped poll nor a doubled one
// survives a refactor. The count is exact because the callback decides when to stop
static void test_file_lock_keep_waiting_once_per_retry(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-file-lock-kw-count-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::string lock_path = (dir / ".lock").string();

    int ready[2];
    int release[2];
    t.assert_true("ready pipe", pipe(ready) == 0);
    t.assert_true("release pipe", pipe(release) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        close(ready[0]);
        close(release[1]);
        common_file_lock holder(lock_path);
        char flag = holder.acquire() ? 'R' : 'N';
        ssize_t wr = write(ready[1], &flag, 1);
        (void) wr;
        // held until the parent says so, so the lock is busy on every retry below
        char sink = 0;
        ssize_t rd = read(release[0], &sink, 1);
        (void) rd;
        holder.close();
        _exit(0);
    }

    close(ready[1]);
    close(release[0]);
    char flag = 0;
    ssize_t rd = read(ready[0], &flag, 1);
    close(ready[0]);
    const bool holder_ready = (rd == 1 && flag == 'R');
    t.assert_true("holder took the lock", holder_ready);

    std::atomic<int> polls { 0 };
    bool got = false;
    if (holder_ready) {
        common_file_lock waiter(lock_path);
        // true on the first two busy retries, false on the third, so the wait ends there
        got = waiter.acquire([&polls] { return ++polls < 3; });
    }

    ssize_t wr = write(release[1], "x", 1);
    (void) wr;
    close(release[1]);
    int status = 0;
    t.assert_true("holder exited", waitpid(pid, &status, 0) == pid);

    t.assert_true("cancelled wait returns false", !got);
    // a dropped poll never runs the callback at all, a doubled one runs it twice per retry
    t.assert_true("one poll per retry", polls.load() == 3);

    fs::remove_all(dir);
}

// PRESERVATION GUARD, not a regression test, green on both sides. A cancelled wait must leave
// the instance usable and must not have taken the lock, otherwise a shutdown path that cancels
// would silently drop its own permit
static void test_file_lock_cancelled_acquire_stays_reusable(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-file-lock-kw-reuse-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const std::string lock_path = (dir / ".lock").string();

    int ready[2];
    int release[2];
    t.assert_true("ready pipe", pipe(ready) == 0);
    t.assert_true("release pipe", pipe(release) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        close(ready[0]);
        close(release[1]);
        common_file_lock holder(lock_path);
        char flag = holder.acquire() ? 'R' : 'N';
        ssize_t wr = write(ready[1], &flag, 1);
        (void) wr;
        char sink = 0;
        ssize_t rd = read(release[0], &sink, 1);
        (void) rd;
        holder.close();
        _exit(0);
    }

    close(ready[1]);
    close(release[0]);
    char flag = 0;
    ssize_t rd = read(ready[0], &flag, 1);
    close(ready[0]);
    const bool holder_ready = (rd == 1 && flag == 'R');
    t.assert_true("holder took the lock", holder_ready);

    std::atomic<int> polls { 0 };
    common_file_lock waiter(lock_path);
    if (holder_ready) {
        // cancel on the very first busy retry
        t.assert_true("first wait cancelled", !waiter.acquire([&polls] { polls.fetch_add(1); return false; }));
    }

    ssize_t wr = write(release[1], "x", 1);
    (void) wr;
    close(release[1]);
    int status = 0;
    t.assert_true("holder exited", waitpid(pid, &status, 0) == pid);

    // the cancelled wait polled once and took nothing, so a plain acquire now succeeds
    t.assert_true("acquire after a cancelled wait", waiter.acquire());
    t.assert_true("the cancelled wait polled once", polls.load() == 1);
    waiter.close();

    // close() really gave it up: a fresh instance takes it without polling at all
    common_file_lock next(lock_path);
    t.assert_true("lock released by close", next.acquire([&polls] { polls.fetch_add(1); return false; }));
    t.assert_true("no poll needed once the holder is gone", polls.load() == 1);
    next.close();

    fs::remove_all(dir);
}

#endif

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
    // a load that did not happen leaves data.main null and reading through it is undefined: gate
    // the read so the load that was expected and did not happen is reported as a failed assertion
    // instead of dereferencing a null pointer
    if (t.assert_true("a load was expected and did not happen, no state to read",
            loaded.data.main != nullptr)) {
        for (const uint8_t b : *loaded.data.main) {
            bytes_ok = bytes_ok && b == 9;
        }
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

#if defined(__linux__)
//
// refresh() and the physical identity of a file another replica replaced or deleted
//
// The merge at the end of refresh() picks one of three outcomes for a name the index already
// holds: keep the scanned file, keep the old in-memory entry, or drop the name. Two values
// drive it. `changed` compares the pre-scan snapshot `known` with the live entry `cur`. The
// other compares the scanned file with the live entry. A replacement by another replica moves
// only the scanned identity: `known` and `cur` still describe the same old file.
//
// These tests pin the outcome by observation. Scenario 1 requires the index to hold the new
// physical identity after a refresh, scenario 2 requires the deleted name to be gone. A
// refresh that puts the old entry back, or keeps a deleted name, fails them.
//

static uint64_t cache_disk_inode_of(const std::filesystem::path & path) {
    struct stat st;

    if (::stat(path.c_str(), &st) != 0) {
        return 0;
    }

    return (uint64_t) st.st_ino;
}

static void test_cache_disk_refresh_replacement(testing & t) {
    namespace fs = std::filesystem;

    const std::string compat = "0123456789abcdef";
    const size_t      n_tok  = 64;

    const fs::path dir = fs::temp_directory_path()
            / ("test-cache-disk-refresh-replace-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    // two replicas of one directory. b is there to make the sharing real, every assertion below
    // is about a, the external change stands in for another replica rewriting a indexed file
    server_prompt_cache_disk disk_a(make_disk_params(dir, compat, 0));
    server_prompt_cache_disk disk_b(make_disk_params(dir, "fedcba9876543210", 0));

    auto state = make_cache_state(n_tok, 1, 1000);
    t.assert_true("replacement, save", disk_a.save(state));
    disk_a.flush();

    // a crash here would hide the observation, so the read of front() is gated on the count
    if (!t.assert_equal("replacement, one entry after the save", (size_t) 1, disk_a.get_entries().size())) {
        fs::remove_all(dir);
        return;
    }

    const std::string name = disk_a.get_entries().front().name;
    const fs::path    path = dir / name;

    // the precondition: the index holds the identity of the file that is on disk, so the
    // comparison below is between two real physical files and not between two guesses
    const uint64_t inode_indexed = disk_a.get_entries().front().identity.inode;
    const uint64_t inode_on_disk = cache_disk_inode_of(path);

    fprintf(stderr, "[cache_disk_refresh_replacement] name = %s, inode indexed = %llu, inode on disk = %llu, b entries = %zu\n",
            name.c_str(), (unsigned long long) inode_indexed, (unsigned long long) inode_on_disk,
            disk_b.get_entries().size());

    t.assert_true("replacement, the file is on disk", inode_on_disk != 0);
    t.assert_equal("replacement, the index holds the file that is on disk", inode_on_disk, inode_indexed);

    // replace the file: move it away and put a new file with the same bytes at the same name.
    // a new directory entry gets a new inode, an in-place write would keep the old one
    const fs::path backup = dir / (name + ".bak");
    fs::rename(path, backup);
    t.assert_true("replacement, the old name is gone", !fs::exists(path));
    t.assert_true("replacement, put a new file at the name", fs::copy_file(backup, path));
    fs::remove(backup);

    const uint64_t inode_replaced = cache_disk_inode_of(path);

    fprintf(stderr, "[cache_disk_refresh_replacement] inode after the replacement = %llu\n",
            (unsigned long long) inode_replaced);

    // without a changed inode no replacement happened and the test would measure nothing
    t.assert_true("replacement, the inode really changed", inode_replaced != inode_indexed);

    // force the refresh: the writer runs refresh() before it writes the queued job and flush()
    // does not return until the writer took the batch, so the probe being indexed below proves
    // that a refresh ran over the replaced file
    auto probe = make_cache_state(n_tok, 2, 1000);
    t.assert_true("replacement, probe save", disk_a.save(probe));
    disk_a.flush();

    t.assert_equal("replacement, the probe is indexed", (size_t) 2, disk_a.get_entries().size());

    const auto it = std::find_if(disk_a.get_entries().begin(), disk_a.get_entries().end(),
            [&name] (const server_prompt_cache_disk_entry & e) { return e.name == name; });

    fprintf(stderr, "[cache_disk_refresh_replacement] after the refresh: entries = %zu, name indexed = %d, inode in the index = %llu, size = %zu\n",
            disk_a.get_entries().size(), (int) (it != disk_a.get_entries().end()),
            it == disk_a.get_entries().end() ? (unsigned long long) 0 : (unsigned long long) it->identity.inode,
            disk_a.size());

    t.assert_true("replacement, the name is still indexed", it != disk_a.get_entries().end());

    if (it != disk_a.get_entries().end()) {
        // the index must hold the replacement. Keeping the old identity means the refresh put
        // the pre-scan entry back over the file that is on disk
        t.assert_equal("replacement, the index holds the replacement, not the old entry",
                inode_replaced, it->identity.inode);
    }

    auto                       state_reload = make_cache_state(n_tok, 1, 1000);
    server_prompt_cache_state  loaded;
    const bool                 ok_load      = disk_a.load(state_reload.prompt.tokens, n_tok - 1, 100000, loaded);

    fprintf(stderr, "[cache_disk_refresh_replacement] load of the replaced prompt = %d, main size = %zu\n",
            (int) ok_load, loaded.data.main ? loaded.data.main->size() : (size_t) 0);

    t.assert_true("replacement, the replaced prompt still loads", ok_load);

    fs::remove_all(dir);
}

static void test_cache_disk_refresh_deletion(testing & t) {
    namespace fs = std::filesystem;

    const std::string compat = "0123456789abcdef";
    const size_t      n_tok  = 64;

    const fs::path dir = fs::temp_directory_path()
            / ("test-cache-disk-refresh-delete-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_prompt_cache_disk disk_a(make_disk_params(dir, compat, 0));
    server_prompt_cache_disk disk_b(make_disk_params(dir, "fedcba9876543210", 0));

    auto state = make_cache_state(n_tok, 1, 1000);
    t.assert_true("deletion, save", disk_a.save(state));
    disk_a.flush();

    if (!t.assert_equal("deletion, one entry before", (size_t) 1, disk_a.get_entries().size())) {
        fs::remove_all(dir);
        return;
    }

    const std::string name = disk_a.get_entries().front().name;
    const fs::path    path = dir / name;

    t.assert_true("deletion, the file is on disk", fs::exists(path));

    fprintf(stderr, "[cache_disk_refresh_deletion] before: entries = %zu, size = %zu, b entries = %zu\n",
            disk_a.get_entries().size(), disk_a.size(), disk_b.get_entries().size());

    // another replica removes the file a has indexed
    t.assert_true("deletion, unlink", fs::remove(path));

    auto probe = make_cache_state(n_tok, 2, 1000);
    t.assert_true("deletion, probe save", disk_a.save(probe));
    disk_a.flush();

    const auto it = std::find_if(disk_a.get_entries().begin(), disk_a.get_entries().end(),
            [&name] (const server_prompt_cache_disk_entry & e) { return e.name == name; });

    fprintf(stderr, "[cache_disk_refresh_deletion] after the refresh: entries = %zu, size = %zu, deleted name indexed = %d\n",
            disk_a.get_entries().size(), disk_a.size(), (int) (it != disk_a.get_entries().end()));

    // the count only rules out the probe sitting beside the deleted one. a failed probe write also
    // reads 1, so is_committed() below is what names the survivor. with limit_size 0 and
    // idle_seconds 0 the merge in refresh() is the only actor that can drop an entry
    t.assert_equal("deletion, one entry after the probe, not two", (size_t) 1, disk_a.get_entries().size());
    t.assert_true("deletion, the entry that is left is the probe", disk_a.is_committed(probe.prompt.tokens));

    t.assert_true("deletion, the deleted name is gone from the index", it == disk_a.get_entries().end());

    auto                       state_reload = make_cache_state(n_tok, 1, 1000);
    server_prompt_cache_state  loaded;
    const bool                 ok_load      = disk_a.load(state_reload.prompt.tokens, n_tok - 1, 100000, loaded);

    fprintf(stderr, "[cache_disk_refresh_deletion] load of the deleted prompt = %d\n", (int) ok_load);

    t.assert_true("deletion, the deleted prompt cannot be loaded", !ok_load);

    fs::remove_all(dir);
}
#endif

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

    t.test("realtime text split across tokens", [](testing & t) {
        common_chat_input pending;
        pending.append("a\xE6", 1);
        const auto first = server_realtime_take_text(pending);
        t.assert_equal("complete prefix", std::string("a"), first.text);
        pending.append("\xB5", 2);
        t.assert_true("still incomplete", server_realtime_take_text(pending).empty());
        pending.append("\x84", 3);
        const auto last = server_realtime_take_text(pending);
        t.assert_true("valid delta", is_valid_utf8(last.text));
        t.assert_equal("joined text", std::string("a\xE6\xB5\x84"), first.text + last.text);
        t.assert_true("token alignment", last.tokens == llama_tokens({LLAMA_TOKEN_NULL, 2, 3}));
        t.assert_true("drained", pending.empty());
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
                int x = i;
                p.write(std::move(x));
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
// server_response
//

static void test_server_response_terminate(testing & t) {
    auto is_unavailable = [](const server_task_result_ptr & res) {
        const auto * err = dynamic_cast<const server_task_result_error *>(res.get());
        return err != nullptr && err->err_type == ERROR_TYPE_UNAVAILABLE;
    };
    auto post_completion = [](server_response_reader & rd) {
        server_task task(SERVER_TASK_TYPE_COMPLETION);
        task.id = rd.get_new_id();
        rd.post_task(std::move(task));
    };
    auto stop_now = []() { return true; };

    server_queue    queue_tasks;
    server_response queue_results;

    // task loop is not running, so no result will ever be sent
    server_response_reader rd(queue_tasks, queue_results, 1);
    post_completion(rd);
    queue_results.terminate();
    t.assert_true("waiting reader gets an error", is_unavailable(rd.next(stop_now)));

    server_response_reader rd_late(queue_tasks, queue_results, 1);
    post_completion(rd_late);
    t.assert_true("reader added later gets an error", is_unavailable(rd_late.next(stop_now)));
}

static void test_server_queue_deferred_order(testing & t) {
    server_queue queue;

    std::vector<int> order;
    int n_updates = 0;

    queue.on_new_task([&](server_task && task, bool) {
        if (n_updates < 2) {
            queue.defer(std::move(task));
        } else {
            order.push_back(task.id);
        }
        return true;
    });

    queue.on_update_slots([&]() {
        n_updates++;
        if (n_updates <= 2) {
            queue.pop_deferred_tasks(0);
            queue.pop_deferred_tasks(1);
        } else {
            queue.terminate();
        }
    });

    for (int id = 0; id < 5; id++) {
        server_task task(SERVER_TASK_TYPE_COMPLETION);
        task.id      = id;
        task.id_slot = id == 3 ? 0 : -1;
        queue.post(std::move(task));
    }

    queue.start_loop();

    t.assert_true("the task of the released slot first, the others in order", order == std::vector<int>({ 3, 0, 1, 2, 4 }));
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
            ctx.parse_questions(body, false);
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

// server_decision_context::parse_state: "images" and "audio" are aliases of "files"
//

static void test_decision_media_fields(testing & t) {
    server_decision_context ctx;
    ctx.type = COMMON_DECISION_TYPE_CLEF_OMNI;

    // only base64-decoded, the media itself is not parsed here
    const std::string image = "data:image/png;base64,AAAA";
    const std::string audio = "data:audio/wav;base64,AQID";

    std::vector<raw_buffer> files;
    ctx.parse_state({{"state", "x"}, {"audio", json::array({audio})}}, files);
    t.assert_equal("audio is read", (size_t) 1, files.size());
    t.assert_true("audio content", files[0] == raw_buffer({1, 2, 3}));

    files.clear();
    ctx.parse_state({{"state", "x"}, {"files", json::array({image})}, {"images", json::array({image})}, {"audio", json::array({audio})}}, files);
    t.assert_equal("all fields are read", (size_t) 3, files.size());
    t.assert_true("audio after files and images", files[2] == raw_buffer({1, 2, 3}));

    files.clear();
    ctx.parse_state({{"state", "x"}, {"audio", nullptr}}, files);
    t.assert_true("null audio", files.empty());

    std::string error;
    try {
        ctx.parse_state({{"state", "x"}, {"audio", audio}}, files);
    } catch (const std::invalid_argument & e) {
        error = e.what();
    }
    t.assert_true("audio must be an array: " + error, error.find("\"audio\" must be an array") != std::string::npos);
}

// server_decision_context::parse_questions / split_sets of lfm3-d1
//

static void test_decision_d1_number_range(testing & t) {
    server_decision_context ctx;
    ctx.type = COMMON_DECISION_TYPE_LFM3_D1;

    const auto parse = [&](const json & range, const json & step) {
        json question = {{"type", "number"}, {"instructions", "How many?"}, {"range", range}};
        if (!step.is_null()) {
            question["step"] = step;
        }
        return ctx.parse_questions({{"state", "x"}, {"questions", json{{"q", question}}}}, false).at(0).n_values;
    };
    t.assert_equal("one value per step", (size_t) 21, parse(json::array({0, 20}), 1));
    t.assert_equal("no step", (size_t) 128, parse(json::array({0, 20}), nullptr));
    // more steps than a size_t can hold
    t.assert_equal("1e20 steps", (size_t) 128, parse(json::array({0, 1e20}), 1));
    t.assert_equal("1e300 steps", (size_t) 128, parse(json::array({0, 1e300}), 1));

    const auto rejects = [&](const char * name, const json & range, const json & step) {
        bool thrown = false;
        try {
            parse(range, step);
        } catch (const std::invalid_argument &) {
            thrown = true;
        }
        t.assert_true(name, thrown);
    };
    rejects("the width of the range overflows", json::array({-1.7e308, 1.7e308}), nullptr);
    rejects("no step fits in the range", json::array({0, 1e-300}), 1e300);
}

static void test_decision_d1_split_sets(testing & t) {
    server_decision_context ctx;
    ctx.type = COMMON_DECISION_TYPE_LFM3_D1;

    const std::vector<server_decision_question> questions(5);
    const std::vector<size_t> n_tokens = { 100, 50, 50, 50, 200, 50 }; // the state, then each question
    const auto split = [&](size_t n_ubatch, size_t set_size = 0) {
        server_decision_params params;
        params.set_size = set_size;
        return ctx.split_sets(questions, params, n_tokens, n_ubatch);
    };
    using ends = std::vector<size_t>;
    t.assert_true("all in one set",               split(500)    == ends({ 5 }));
    t.assert_true("largest size that fits",       split(499)    == ends({ 4, 5 }));
    t.assert_true("every set must fit",           split(350)    == ends({ 3, 5 }));
    t.assert_true("a question too large alone",   split(250)    == ends({ 1, 2, 3, 4, 5 }));
    t.assert_true("set_size of the request kept", split(250, 5) == ends({ 5 }));

    std::vector<server_task> tasks(2);
    tasks[0].decision.attn_scope = { 0, 0, 0, 1, 1, 2 };
    tasks[1].decision.attn_scope = { 0, 0, 0, 1, 1, 1 };
    t.assert_true("tokens of the sets", server_decision_set_tokens(tasks) == std::vector<size_t>({ 3, 2, 1, 3 }));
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

//
// server_decision_context: the joint head reads media grouped by kind (images, then audio, then video)
//

static std::vector<uint8_t> make_wav_16khz(size_t n_samples) {
    std::vector<uint8_t> b(44 + 2 * n_samples, 0);
    const auto put32 = [&](size_t o, uint32_t v) { b[o] = v; b[o + 1] = v >> 8; b[o + 2] = v >> 16; b[o + 3] = v >> 24; };
    const auto put16 = [&](size_t o, uint16_t v) { b[o] = v; b[o + 1] = v >> 8; };
    memcpy(b.data(),      "RIFF", 4);
    put32(4,  36 + (uint32_t) (2 * n_samples));
    memcpy(b.data() +  8, "WAVEfmt ", 8);
    put32(16, 16);             // fmt chunk size
    put16(20, 1);              // PCM
    put16(22, 1);              // channels
    put32(24, 16000);          // sample rate
    put32(28, 16000 * 2);      // byte rate
    put16(32, 2);              // block align
    put16(34, 16);             // bits per sample
    memcpy(b.data() + 36, "data", 4);
    put32(40, (uint32_t) (2 * n_samples));
    return b;
}

static void test_decision_media_order(testing & t) {
    const mtmd_helper_init_opt opt = mtmd_helper_init_opt_default();

    const std::vector<uint8_t> png = { // a 1x1 grayscale PNG
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x00, 0x00, 0x00, 0x00, 0x3a, 0x7e, 0x9b,
        0x55, 0x00, 0x00, 0x00, 0x0a, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x01, 0x48, 0xaf, 0xa4, 0x71, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
        0x42, 0x60, 0x82,
    };
    const raw_buffer image   = png;
    const raw_buffer audio_a = make_wav_16khz(16);
    const raw_buffer audio_b = make_wav_16khz(32);

    // the detector recognizes the buffers, so the test exercises the real grouping
    mtmd_helper_media_meta meta;
    t.assert_true("image detected", mtmd_helper_get_media_meta(image.data(),   image.size(),   opt, &meta) == 0 && meta.type == MTMD_HELPER_MEDIA_TYPE_IMAGE);
    t.assert_true("audio detected", mtmd_helper_get_media_meta(audio_a.data(), audio_a.size(), opt, &meta) == 0 && meta.type == MTMD_HELPER_MEDIA_TYPE_AUDIO);

    // images come first even when the request lists audio first
    const std::vector<raw_buffer> grouped = decision_order_media({audio_a, image}, opt);
    t.assert_equal("count", (size_t) 2, grouped.size());
    t.assert_true("image first", grouped[0] == image);
    t.assert_true("audio last",  grouped[1] == audio_a);

    // the order within a kind is kept
    const std::vector<raw_buffer> stable = decision_order_media({audio_b, image, audio_a}, opt);
    t.assert_equal("stable count", (size_t) 3, stable.size());
    t.assert_true("stable image first", stable[0] == image);
    t.assert_true("stable audio order", stable[1] == audio_b && stable[2] == audio_a);

    // a decoder that reads any buffer as a video, the built-in one needs ffmpeg
    static int decoder_state = 0;
    mtmd_helper_video_decoder decoder = {};
    decoder.open = [](void *, const char *, const unsigned char *, size_t, mtmd_helper_video_stream_info * info) -> void * {
        *info = {16, 16, 2.0f, 4, 2.0f, 0, 0};
        return &decoder_state;
    };
    decoder.read_frame = [](void *, unsigned char *, uint32_t, uint32_t) { return false; };
    decoder.close      = [](void *) {};

    mtmd_helper_init_opt opt_video = opt;
    opt_video.video_params.decoder = &decoder;

    const raw_buffer video = {'v', 'i', 'd', 'e', 'o'};
    t.assert_true("video detected", mtmd_helper_get_media_meta(video.data(), video.size(), opt_video, &meta) == 0 && meta.type == MTMD_HELPER_MEDIA_TYPE_VIDEO);

    const std::vector<raw_buffer> with_video = decision_order_media({video, audio_a, image}, opt_video);
    t.assert_true("video last", with_video.size() == 3 && with_video[0] == image && with_video[1] == audio_a && with_video[2] == video);

    // cloudflare-clef-omni
    std::string error;
    try {
        decision_order_media({image, video}, opt_video, false);
    } catch (const std::invalid_argument & e) {
        error = e.what();
    }
    t.assert_true("video rejected: " + error, error.find("video input is not supported") != std::string::npos);
    t.assert_equal("no video, nothing rejected", (size_t) 2, decision_order_media({audio_a, image}, opt_video, false).size());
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

static void test_anthropic_text_content(testing & t) {
    auto convert = [](const char * role, const json & content) {
        return server_chat_convert_anthropic_to_oai({
            {"messages", json::array({{{"role", role}, {"content", content}}})}
        }).at("messages");
    };
    const json cache_control = {{"type", "ephemeral"}, {"ttl", "1h"}};

    t.test("single_text", [&](testing & t) {
        for (const char * role : {"system", "user", "assistant"}) {
            for (const char * text : {"# Environment\nKeep this prefix unchanged.", ""}) {
                json block = {{"type", "text"}, {"text", text}};
                const json expected = convert(role, text);
                t.assert_equal("plain block", expected.dump(), convert(role, json::array({block})).dump());
                block["cache_control"] = cache_control;
                t.assert_equal("cached block", expected.dump(), convert(role, json::array({block})).dump());
            }
        }
    });

    t.test("system_parameter", [&](testing & t) {
        json body = {{"system", "Environment"}, {"messages", json::array({{{"role", "user"}, {"content", "Hello"}}})}};
        const json expected = server_chat_convert_anthropic_to_oai(body);
        body["system"] = json::array({{{"type", "text"}, {"text", "Environment"}, {"cache_control", cache_control}}});
        t.assert_equal("system block", expected.dump(), server_chat_convert_anthropic_to_oai(body).dump());
    });

    t.test("multipart_text", [&](testing & t) {
        const json expected = json::array({
            {{"type", "text"}, {"text", "First"}},
            {{"type", "text"}, {"text", "Second"}}
        });
        json content = expected;
        content[0]["cache_control"] = cache_control;
        content[1]["cache_control"] = cache_control;
        const json messages = convert("user", content);
        t.assert_equal("parts preserved without metadata", expected.dump(), messages.at(0).at("content").dump());
    });

    t.test("image", [&](testing & t) {
        const json image = {{"type", "image"}, {"source", {{"type", "url"}, {"url", "https://example.com/image.png"}}}};
        const json expected_image = {{"type", "image_url"}, {"image_url", {{"url", "https://example.com/image.png"}}}};
        const json text = {{"type", "text"}, {"text", "Describe this"}};
        json cached_text = text;
        cached_text["cache_control"] = cache_control;
        const json messages = convert("user", json::array({cached_text, image}));
        t.assert_equal("text and image preserved", json::array({text, expected_image}).dump(), messages.at(0).at("content").dump());
        const json image_only = convert("user", json::array({image}));
        t.assert_equal("single image stays an array", json::array({expected_image}).dump(), image_only.at(0).at("content").dump());
    });

    t.test("thinking_and_tool_use", [&](testing & t) {
        const json messages = convert("assistant", json::array({
            {{"type", "thinking"}, {"thinking", "Check the weather"}},
            {{"type", "text"}, {"text", "Looking it up"}, {"cache_control", cache_control}},
            {{"type", "tool_use"}, {"id", "call_1"}, {"name", "weather"}, {"input", {{"city", "Chicago"}}}}
        }));
        const json expected = json::array({{
            {"role", "assistant"},
            {"content", "Looking it up"},
            {"reasoning_content", "Check the weather"},
            {"tool_calls", json::array({{
                {"id", "call_1"}, {"type", "function"},
                {"function", {{"name", "weather"}, {"arguments", "{\"city\":\"Chicago\"}"}}}
            }})}
        }});
        t.assert_equal("one assistant message", expected.size(), messages.size());
        for (const char * field : {"role", "content", "reasoning_content", "tool_calls"}) {
            t.assert_equal(field, expected.at(0).at(field).dump(), messages.at(0).at(field).dump());
        }
    });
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

static void test_responses_tool_output_items(testing & t, stop_type stop, size_t expected_arguments_done) {
    server_task_result_cmpl_final result{};
    result.oaicompat_msg.role              = "assistant";
    result.oaicompat_msg.reasoning_content = "Choose the tools.";
    result.oaicompat_msg.content           = "Checking.";
    const char * clock_args = stop == STOP_TYPE_LIMIT_TOKEN ? "{\"zone\":" : "{}";
    result.oaicompat_msg.tool_calls = {
        {"weather", "{\"city\":\"Paris\"}", "weather_id"},
        {"clock",   clock_args,             "clock_id"},
    };
    result.stop = stop;

    const json events = result.to_json_oaicompat_resp_stream();
    const json & terminal = events.at(events.size() - 1);
    const char * terminal_type = stop == STOP_TYPE_LIMIT_TOKEN ? "response.incomplete" : "response.completed";
    t.assert_true("response ends last", terminal.at("event") == terminal_type);
    const json & output = terminal.at("data").at("response").at("output");

    size_t count = 0;
    size_t arguments_done = 0;
    for (size_t i = 0; i < events.size(); ++i) {
        const auto & event = events[i];
        if (event.at("event") == "response.function_call_arguments.done") {
            ++arguments_done;
        }
        if (event.at("event") != "response.output_item.done") {
            continue;
        }
        const json & data = event.at("data");
        const json & item = data.at("item");
        if (item.at("type") != "function_call") {
            continue;
        }
        const auto & call = result.oaicompat_msg.tool_calls.at(count);
        const size_t index = 2 + count; // Reasoning and text already occupy two output slots.
        // The index is in the whole response, not just the list of tool calls.
        t.assert_equal("index", index, data.at("output_index").get<size_t>());
        // Associate each call with its own item and argument payload, in call order.
        t.assert_true("item id", item.at("id") == "fc_" + call.id);
        t.assert_true("arguments", item.at("arguments") == call.arguments);
        // The event and terminal response must describe the same item at that index.
        t.assert_true("same final item", item == output.at(index));
        const bool call_completed = count < expected_arguments_done;
        t.assert_true("tool item status", item.at("status") == (call_completed ? "completed" : "incomplete"));
        const bool has_arguments_done = i > 0 && events.at(i - 1).at("event") == "response.function_call_arguments.done";
        if (call_completed && t.assert_true("arguments done before item done", has_arguments_done)) {
            const auto & args = events.at(i - 1).at("data");
            t.assert_true("arguments event type", args.at("type") == "response.function_call_arguments.done");
            t.assert_true("arguments item id", args.at("item_id") == item.at("id"));
            t.assert_true("arguments output index", args.at("output_index") == data.at("output_index"));
            t.assert_true("final arguments", args.at("arguments") == call.arguments);
        }
        ++count;
    }
    // A truncated call still has an output item, but no arguments.done event.
    t.assert_equal("one done event per tool call", result.oaicompat_msg.tool_calls.size(), count);
    t.assert_equal("one arguments done per completed call", expected_arguments_done, arguments_done);
}

static void test_responses_truncated_item_status(testing & t) {
    for (const std::string last_type : {"reasoning", "message", "function_call"}) {
        t.test(last_type, [&](testing & t) {
            server_task_result_cmpl_final result{};
            result.stop = STOP_TYPE_LIMIT_TOKEN;
            result.oaicompat_msg.role = "assistant";
            if (last_type == "reasoning" || last_type == "function_call") {
                result.oaicompat_msg.reasoning_content = "Thinking.";
            }
            if (last_type != "reasoning") {
                result.oaicompat_msg.content = "Checking.";
            }
            if (last_type == "function_call") {
                result.oaicompat_msg.tool_calls = {{"clock", "{\"zone\":", "clock_id"}};
            }

            const auto response = result.to_json_oaicompat_resp();
            const auto events = result.to_json_oaicompat_resp_stream();
            const auto & terminal = events.back();
            const auto & output = response.at("output");
            const auto & streamed = terminal.at("data").at("response").at("output");
            const std::vector<std::string> types = last_type == "function_call"
                ? std::vector<std::string>{"reasoning", "message", "function_call"}
                : std::vector<std::string>{last_type};
            t.assert_true("JSON incomplete", response.at("status") == "incomplete");
            t.assert_true("SSE incomplete", terminal.at("event") == "response.incomplete");
            t.assert_equal("JSON item count", types.size(), output.size());
            t.assert_equal("SSE item count", types.size(), streamed.size());
            for (size_t i = 0; i < types.size(); ++i) {
                const char * status = i + 1 == types.size() ? "incomplete" : "completed";
                t.assert_true("JSON item type", output.at(i).at("type") == types[i]);
                t.assert_true("SSE item type", streamed.at(i).at("type") == types[i]);
                t.assert_true("JSON item status", output.at(i).at("status") == status);
                t.assert_true("SSE item status", streamed.at(i).at("status") == status);
            }
        });
    }
}

static void test_responses_time_limit(testing & t) {
    server_task_result_cmpl_final result{};
    result.stop = STOP_TYPE_LIMIT_TIME;

    // Verify the wire mapping without depending on a real-time deadline during generation.
    const auto   response = result.to_json_oaicompat_resp();
    const auto   events   = result.to_json_oaicompat_resp_stream();
    const auto & terminal = events.back();
    const auto & streamed = terminal.at("data").at("response");
    t.assert_true("JSON incomplete", response.at("status") == "incomplete");
    t.assert_true("JSON time limit", response.at("incomplete_details").at("reason") == "time_limit");
    t.assert_true("SSE incomplete event", terminal.at("event") == "response.incomplete");
    t.assert_true("SSE matching status", streamed.at("status") == response.at("status"));
    t.assert_true("SSE matching reason", streamed.at("incomplete_details") == response.at("incomplete_details"));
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

    // an unprobeable single destination stays unchecked, the refusal happens at the probe gate
    res = server_memory_deficit(rows, "D9", no_probe, no_probe, margin);
    t.assert_true("unprobeable destination unchecked", res.empty());

    // a list device is checked member-wise: every member must fit, an unreported member stays unchecked
    res = server_memory_deficit(rows, "D3,D9,D6", avail_dest, no_probe, margin);
    t.assert_equal("list device: per-member deficit", (size_t) 1, res.count("D3"));
    t.assert_equal("list device: deficit size", footprint - (size_t) tight + (size_t) margin, res.at("D3"));
    t.assert_true("list device: fitting and unreported members unchecked",
            res.count("D6") == 0 && res.count("D9") == 0);

    // a list device where every member is short reports each member
    res = server_memory_deficit(rows, "D3,D4", avail_occupied, no_probe, margin);
    t.assert_equal("list device: both members short", (size_t) 2, res.size());

    // a destination that accommodates the footprint exactly at the margin boundary fits
    const int64_t exact = (int64_t) footprint + margin;
    const auto avail_exact = [&exact](const std::string & d) -> int64_t {
        return d == "D6" ? exact : INT64_MAX;
    };
    res = server_memory_deficit(rows, "D6", avail_exact, no_probe, margin);
    t.assert_true("footprint at the margin boundary fits", res.empty());

    // charge-at-recheck: the admitted replica's charge must be visible to the next
    // admission check, a second replica on the device cannot pass while the first holds it
    const auto avail_charged = [&footprint](const std::string & d) -> int64_t {
        return d == "D6" ? (int64_t) (32 * GiB) - (int64_t) footprint : INT64_MAX;
    };
    res = server_memory_deficit(rows, "D6", avail_charged, no_probe, margin);
    t.assert_equal("second admission sees the first charge", (size_t) 1, res.count("D6"));
    t.assert_equal("second admission deficit size", footprint - (size_t) tight + (size_t) margin, res.at("D6"));

    // once the charge is released the next admission fits again
    res = server_memory_deficit(rows, "D6", avail_dest, no_probe, margin);
    t.assert_true("release restores the fit", res.empty());

    // tensor-split 1,1,1 shape: each member holds only its own shard, the sum exceeds one
    // card's free space but every shard fits: no member is short
    const size_t shard = 8 * GiB;
    const auto avail_split = [](const std::string & d) -> int64_t {
        return d == "D3" || d == "D4" || d == "D6" ? (int64_t) (10 * GiB) : INT64_MAX;
    };
    const std::vector<std::pair<std::string, size_t>> split_rows = {
        { "D3", shard }, { "D4", shard }, { "D6", shard } };
    res = server_memory_deficit(split_rows, "D3,D4,D6", avail_split, no_probe, margin);
    t.assert_true("split list: each shard fits, no deficit", res.empty());

    // a single-device target keeps the summed projection: the deficit still fires
    res = server_memory_deficit(split_rows, "D4", avail_split, no_probe, margin);
    t.assert_equal("single device: summed projection fires", (size_t) 1, res.count("D4"));
    t.assert_equal("single device: deficit size", 24 * GiB - 10 * GiB + (size_t) margin, res.at("D4"));

    // one member short on its own shard flags exactly that member
    const std::vector<std::pair<std::string, size_t>> uneven_rows = {
        { "D3", shard }, { "D4", 12 * GiB }, { "D6", shard } };
    res = server_memory_deficit(uneven_rows, "D3,D4,D6", avail_split, no_probe, margin);
    t.assert_equal("split list: only the short member flagged", (size_t) 1, res.size());
    t.assert_equal("split list: short member deficit size", 12 * GiB - 10 * GiB + (size_t) margin, res.at("D4"));
}

// sched-level gauge for charge-at-recheck: the charge committed by charge_admission is
// visible to the next admission check until release_admission, both are idempotent
static void test_router_admission_charge_gauge(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-gauge.ini";
    {
        std::ofstream f(ini);
        f << "[gauge]\nmodel = /nonexistent/gauge.gguf\n";
    }

    common_params params;
    params.models_preset       = ini.string();
    params.models_memory_margin = 1; // MiB
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models); // test-owned: the router's own sched stays untouched

    t.assert_true("the preset model is registered", models.has_model("gauge"));

    const size_t GiB       = 1024ull * 1024 * 1024;
    const size_t footprint = 10 * GiB;
    const auto mem_row = [](size_t total_, size_t free_, size_t model_) {
        json d       = json::object();
        d["kind"]    = "device";
        d["name"]    = "CUDA0";
        d["total"]   = total_;
        d["free"]    = free_;
        d["model"]   = model_;
        d["context"] = 0;
        d["compute"] = 0;
        return d;
    };
    const auto mem_view = [&mem_row](size_t total_, size_t free_, size_t model_) {
        json v       = json::object();
        v["n_ctx"]   = 512;
        v["devices"] = json::array({ mem_row(total_, free_, model_) });
        return v;
    };
    json measured  = json::object();
    measured["result"] = "measured";
    measured["min"]    = mem_view(footprint, 0, footprint);
    measured["max"]    = mem_view(24 * GiB, 17 * GiB, 0);
    sched.handle_measured("gauge", measured);

    // 24 GiB total - 7 GiB external = 17 GiB available: the 10 GiB footprint fits until charged
    t.assert_true("the footprint fits before the charge", sched.device_accommodates("gauge", "CUDA0"));
    sched.charge_admission("gauge", 0);
    t.assert_true("the next admission sees the charge", !sched.device_accommodates("gauge", "CUDA0"));
    sched.charge_admission("gauge", 0); // idempotent
    t.assert_true("a double charge stays one charge", !sched.device_accommodates("gauge", "CUDA0"));
    sched.release_admission("gauge", 0);
    t.assert_true("the release restores the fit", sched.device_accommodates("gauge", "CUDA0"));
    sched.release_admission("gauge", 0); // idempotent
    t.assert_true("a double release stays released", sched.device_accommodates("gauge", "CUDA0"));

    std::filesystem::remove(ini);
}

// per-member held[] accounting for a tensor-split replica: reserve() charges each member of
// a device list its own measured shard, an unrowed member the summed footprint, matching the
// per-member check in server_memory_deficit; held consumers stay consistent with the charge
static void test_router_split_reserve_per_member(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-split-reserve.ini";
    {
        std::ofstream f(ini);
        f << "[split]\nmodel = /nonexistent/split.gguf\ndevice = D3,D4,D6\n"
             "[seeker]\nmodel = /nonexistent/seeker.gguf\ndevice = D4\n"
             "[obslo]\nmodel = /nonexistent/obslo.gguf\ndevice = D4\n"
             "[obshi]\nmodel = /nonexistent/obshi.gguf\ndevice = D4\n"
             "[partial]\nmodel = /nonexistent/partial.gguf\ndevice = D3,D4,D9\n"
             "[probe9lo]\nmodel = /nonexistent/probe9lo.gguf\ndevice = D9\n"
             "[probe9hi]\nmodel = /nonexistent/probe9hi.gguf\ndevice = D9\n";
    }

    common_params params;
    params.models_preset        = ini.string();
    params.models_memory_margin = 1; // MiB
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    const size_t GiB = 1024ull * 1024 * 1024;
    const size_t MiB = 1024ull * 1024;
    // every measurement reports a full card, external stays 0: available(dev) = 10 GiB - held
    const auto mem_row = [](size_t total_, size_t free_, size_t model_, const char * dev) {
        json d       = json::object();
        d["kind"]    = "device";
        d["name"]    = dev;
        d["total"]   = total_;
        d["free"]    = free_;
        d["model"]   = model_;
        d["context"] = 0;
        d["compute"] = 0;
        return d;
    };
    const auto measured = [](const std::vector<json> & rows) {
        json v = json::object();
        v["n_ctx"] = 512;
        v["devices"] = json::array();
        for (const auto & r : rows) {
            v["devices"].push_back(r);
        }
        json m       = json::object();
        m["result"]  = "measured";
        m["min"]     = v;
        m["max"]     = v;
        return m;
    };

    // split: three 3 GiB shards on D3, D4, D6
    sched.handle_measured("split", measured({
            mem_row(10 * GiB, 10 * GiB, 3 * GiB, "D3"),
            mem_row(10 * GiB, 10 * GiB, 3 * GiB, "D4"),
            mem_row(10 * GiB, 10 * GiB, 3 * GiB, "D6") }));
    // seeker needs 12 GiB on D4, more than a whole card
    sched.handle_measured("seeker", measured({ mem_row(10 * GiB, 10 * GiB, 12 * GiB, "D4") }));
    // observers on D4 bracket the 7 GiB free left by the 3 GiB shard
    sched.handle_measured("obslo", measured({ mem_row(10 * GiB, 10 * GiB, 7 * GiB - 128 * MiB, "D4") }));
    sched.handle_measured("obshi", measured({ mem_row(10 * GiB, 10 * GiB, 7 * GiB + 128 * MiB, "D4") }));
    // partial: rows only on D3 and D4, D9 is a member without a row
    sched.handle_measured("partial", measured({
            mem_row(10 * GiB, 10 * GiB, 2 * GiB, "D3"),
            mem_row(10 * GiB, 10 * GiB, 2 * GiB, "D4") }));
    // observers on D9 bracket the 6 GiB free left by the 4 GiB summed fallback
    sched.handle_measured("probe9lo", measured({ mem_row(10 * GiB, 10 * GiB, 6 * GiB - 128 * MiB, "D9") }));
    sched.handle_measured("probe9hi", measured({ mem_row(10 * GiB, 10 * GiB, 6 * GiB + 128 * MiB, "D9") }));

    models.update_status("split", 0, { SERVER_MODEL_STATUS_LOADED });

    // with nothing held on D4 the deficit cannot be resolved by eviction: terminal denial
    bool denied = false;
    try {
        sched.make_room("seeker", 0);
    } catch (const server_admission_denied &) {
        denied = true;
    }
    t.assert_true("no holder on the deficit device: terminal denial", denied);

    // victim selection by device: a list-device replica is a holder of every member card
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        auto v1 = sched.pick_victim_devices(lk, { "D4" });
        t.assert_true("a member card picks the list-device replica", v1.name == "split" && v1.replica_id == 0);
        auto v2 = sched.pick_victim_devices(lk, { "D3", "D6" });
        t.assert_true("another member card picks the same replica", v2.name == "split" && v2.replica_id == 0);
        auto v3 = sched.pick_victim_devices(lk, { "D9" });
        t.assert_true("a non-member card picks nothing", v3.empty());
    });

    // the charge lands per member: each card sees its 3 GiB shard, not the 9 GiB total
    sched.charge_admission("split", 0);
    t.assert_true("the shard-sized observer fits on D4", sched.device_accommodates("obslo", "D4"));
    t.assert_true("the total-sized observer does not fit on D4", !sched.device_accommodates("obshi", "D4"));

    // an unrowed member falls back to the summed footprint, as server_memory_deficit checks it
    sched.charge_admission("partial", 0);
    t.assert_true("the summed-fallback observer fits on D9", sched.device_accommodates("probe9lo", "D9"));
    t.assert_true("the summed-fallback upper observer does not fit on D9", !sched.device_accommodates("probe9hi", "D9"));

    // a per-shard holder on a deficit device resolves the deficit: make_room stops at the
    // victim gate (the split replica is queued, so nothing is evictable) instead of denying
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "split", 0);
    });
    bool threw = false;
    try {
        sched.make_room("seeker", 0);
    } catch (const server_admission_denied &) {
        threw = true;
    }
    t.assert_true("a per-shard holder on the deficit device resolves the deficit", !threw);
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.leave(lk, "split", 0);
    });

    std::filesystem::remove(ini);
}

// claim_done(..., false) arms a 1000 ms claim backoff (CLAIM_BACKOFF_MS in
// server-models-sched.cpp, internal to that file): a retry inside the window is denied
static void wait_claim_backoff() {
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
}

// claim-time commitment (I7/W2): try_claim selects, reserves and charges in its lock hold,
// the next admission check for another replica sees the device occupied and the charge held,
// abandonment releases both and the accounting is stable under claim churn
static void test_router_claim_commitment(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-claim.ini";
    {
        std::ofstream f(ini);
        f << "[first]\nmodel = /nonexistent/first.gguf\nmodel-dupe-max = 2\ndevice = DEV0\n"
             "model-dupe-device = CPU\n"
             "[second]\nmodel = /nonexistent/second.gguf\nmodel-dupe-max = 2\ndevice = DEV1\n"
             "model-dupe-device = CPU\n";
    }

    common_params params;
    params.models_preset       = ini.string();
    params.models_memory_margin = 1; // MiB
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    const size_t GiB       = 1024ull * 1024 * 1024;
    const size_t footprint = 10 * GiB;
    const auto mem_row = [](size_t total_, size_t free_, size_t model_) {
        json d       = json::object();
        d["kind"]    = "device";
        d["name"]    = "CPU";
        d["total"]   = total_;
        d["free"]    = free_;
        d["model"]   = model_;
        d["context"] = 0;
        d["compute"] = 0;
        return d;
    };
    const auto mem_view = [&mem_row](size_t total_, size_t free_, size_t model_) {
        json v       = json::object();
        v["n_ctx"]   = 512;
        v["devices"] = json::array({ mem_row(total_, free_, model_) });
        return v;
    };
    json measured  = json::object();
    measured["result"] = "measured";
    measured["min"]    = mem_view(footprint, 0, footprint);
    measured["max"]    = mem_view(24 * GiB, 17 * GiB, 0);
    sched.handle_measured("first", measured);
    sched.handle_measured("second", measured);

    // the pool claim places and reserves the destination, the 10 GiB charge lands with it
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "first", 1);
        t.assert_true("the pool claim is granted", sched.try_claim(lk, "first", 1));
    });
    auto v_first = models.get_view("first");
    t.assert_true("the claim placed the pool replica on its device", v_first.has_value()
            && v_first->replicas[1].device == "CPU");

    bool charged = false;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> &) {
        charged = sched.admission_charged("first", 1);
    });
    t.assert_true("the claim charged the replica", charged);

    // the reservation marks the device occupied: the next claim for another model stays unplaced
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "second", 1);
        t.assert_true("the second claim is granted", sched.try_claim(lk, "second", 1));
    });
    auto v_second = models.get_view("second");
    t.assert_true("the next claim sees the device occupied", v_second.has_value()
            && v_second->replicas[1].device.empty());

    // churn: repeated grant/abandon cycles leave the accounting stable
    for (int i = 0; i < 3; i++) {
        sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
            sched.claim_done(lk, "first", 1, false);
            sched.join(lk, "first", 1);
            t.assert_true("the backoff holds the retry inside the window", !sched.try_claim(lk, "first", 1));
        });
        wait_claim_backoff();
        sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
            t.assert_true("the claim is re-granted after churn", sched.try_claim(lk, "first", 1));
        });
    }
    // abandonment releases the charge and the reservation together
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.claim_done(lk, "first", 1, false);
        charged = sched.admission_charged("first", 1);
    });
    t.assert_true("the release drops the charge", !charged);
    wait_claim_backoff();
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "first", 1);
        t.assert_true("the claim is re-granted after the release", sched.try_claim(lk, "first", 1));
        charged = sched.admission_charged("first", 1);
    });
    t.assert_true("the re-claim restores the charge", charged);
    // not a check of the re-claim: claim_done(false) drops the reservation but leaves the
    // replica placed, so this holds even when the claim above was denied. Placement out of
    // an unplaced state is covered by "the claim placed the pool replica on its device".
    auto v_first2 = models.get_view("first");
    t.assert_true("the re-claim leaves the pool replica on its device", v_first2.has_value()
            && v_first2->replicas[1].device == "CPU");
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.claim_done(lk, "first", 1, false);
        sched.claim_done(lk, "second", 1, false);
    });

    std::filesystem::remove(ini);
}

// W5: replica 0's preset device is reserved with its claim, a pool replica of the same model
// is refused there instead of churning against the replica-0 backstop
static void test_router_claim_preset_reservation(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-preset.ini";
    {
        std::ofstream f(ini);
        f << "[w5]\nmodel = /nonexistent/w5.gguf\nmodel-dupe-max = 2\ndevice = CPU\n"
             "model-dupe-device = CPU\n";
    }

    common_params params;
    params.models_preset       = ini.string();
    params.models_memory_margin = 1; // MiB
    params.n_parallel          = 2;  // rule (b): an explicit max above the effective set needs parallel slots
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    const size_t GiB       = 1024ull * 1024 * 1024;
    const size_t footprint = 10 * GiB;
    const auto mem_row = [](size_t total_, size_t free_, size_t model_) {
        json d       = json::object();
        d["kind"]    = "device";
        d["name"]    = "CPU";
        d["total"]   = total_;
        d["free"]    = free_;
        d["model"]   = model_;
        d["context"] = 0;
        d["compute"] = 0;
        return d;
    };
    const auto mem_view = [&mem_row](size_t total_, size_t free_, size_t model_) {
        json v       = json::object();
        v["n_ctx"]   = 512;
        v["devices"] = json::array({ mem_row(total_, free_, model_) });
        return v;
    };
    json measured  = json::object();
    measured["result"] = "measured";
    measured["min"]    = mem_view(footprint, 0, footprint);
    measured["max"]    = mem_view(24 * GiB, 17 * GiB, 0);
    sched.handle_measured("w5", measured);

    // the replica-0 claim reserves the preset device with it
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "w5", 0);
        t.assert_true("the replica-0 claim is granted", sched.try_claim(lk, "w5", 0));
    });

    // the pool replica stays unplaced while the preset device is reserved
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "w5", 1);
        t.assert_true("the pool claim is granted", sched.try_claim(lk, "w5", 1));
    });
    auto v_w5 = models.get_view("w5");
    t.assert_true("the pool replica stays unplaced off the reserved preset device", v_w5.has_value()
            && v_w5->replicas[1].device.empty());

    // abandoning both claims releases the preset device for the pool replica
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.claim_done(lk, "w5", 1, false);
        sched.leave(lk, "w5", 1);
        sched.claim_done(lk, "w5", 0, false);
        sched.leave(lk, "w5", 0);
        sched.join(lk, "w5", 1);
        t.assert_true("the release unblocks the pool placement", sched.try_claim(lk, "w5", 1));
    });
    auto v_w5b = models.get_view("w5");
    t.assert_true("the pool replica is placed once the preset is released", v_w5b.has_value()
            && v_w5b->replicas[1].device == "CPU");

    std::filesystem::remove(ini);
}

// a replica short on its designated device with no running replica holding memory there
// cannot be resolved by eviction: the verdict is terminal, the request fails instead of
// parking and re-arming the claim forever
static void test_router_admission_terminal(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-terminal.ini";
    {
        std::ofstream f(ini);
        f << "[tshort]\nmodel = /nonexistent/tshort.gguf\ndevice = DEVY\n"
             "[tholder]\nmodel = /nonexistent/tholder.gguf\ndevice = DEVX\n";
    }

    common_params params;
    params.models_preset        = ini.string();
    params.models_memory_margin = 1; // MiB
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    const size_t GiB       = 1024ull * 1024 * 1024;
    const size_t footprint = 10 * GiB;
    const auto mem_row = [](size_t total_, size_t free_, size_t model_, const char * dev) {
        json d       = json::object();
        d["kind"]    = "device";
        d["name"]    = dev;
        d["total"]   = total_;
        d["free"]    = free_;
        d["model"]   = model_;
        d["context"] = 0;
        d["compute"] = 0;
        return d;
    };
    const auto mem_view = [&mem_row](size_t total_, size_t free_, size_t model_, const char * dev) {
        json v       = json::object();
        v["n_ctx"]   = 512;
        v["devices"] = json::array({ mem_row(total_, free_, model_, dev) });
        return v;
    };
    json m_short  = json::object();
    m_short["result"] = "measured";
    m_short["min"]    = mem_view(footprint, 0, footprint, "DEVY");
    m_short["max"]    = mem_view(32 * GiB, 8 * GiB, 0, "DEVY"); // 8 GiB available: 10 GiB short

    json m_holder = json::object();
    m_holder["result"] = "measured";
    m_holder["min"]    = mem_view(footprint, 0, footprint, "DEVX");
    m_holder["max"]    = mem_view(32 * GiB, 17 * GiB, 0, "DEVX");

    // both schedulers need the measurement: the request loop runs on the router's internal
    // one, the sched-level assertions below on the test-owned one
    const auto measuring = [](const json & payload) {
        json data      = json::object();
        data["state"]   = "measuring";
        data["payload"] = payload;
        return std::string(CMD_CHILD_TO_ROUTER_STATE) + data.dump();
    };
    models.handle_child_state("tshort", SERVER_ROLE_MEASURE, 0, measuring(m_short));
    models.handle_child_state("tholder", SERVER_ROLE_MEASURE, 0, measuring(m_holder));
    sched.handle_measured("tshort", m_short);
    sched.handle_measured("tholder", m_holder);

    // the running replica on the other device keeps the victim set non-empty: the claim
    // is admitted through the escape hatch while tshort stays short
    models.update_status("tholder", 0, { SERVER_MODEL_STATUS_LOADED });

    t.assert_true("DEVY is measurable", sched.device_measurable("DEVY"));
    t.assert_true("DEVY does not accommodate tshort", !sched.device_accommodates("tshort", "DEVY"));

    bool granted = false;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "tshort", 0);
        granted = sched.try_claim(lk, "tshort", 0);
    });
    t.assert_true("the claim is granted through the escape hatch", granted);

    bool denied = false;
    try {
        sched.make_room("tshort", 0);
    } catch (const server_admission_denied &) {
        denied = true;
    }
    t.assert_true("the not-evicting verdict is terminal", denied);

    // the claim unwinds cleanly: no charge left behind
    bool charged = true;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.claim_done(lk, "tshort", 0, false);
        charged = sched.admission_charged("tshort", 0);
    });
    t.assert_true("the terminal verdict releases the claim", !charged);

    // request level: the park loop must fail the request at once instead of spinning
    int target = 0;
    int iters  = 0;
    bool got_denied = false;
    try {
        models.ensure_model_ready("tshort", [&]() { return ++iters > 5; }, &target);
    } catch (const server_admission_denied &) {
        got_denied = true;
    }
    t.assert_true("the request fails terminally instead of parking", got_denied);
    t.assert_true("the terminal failure needs no retry cycle", iters <= 1);

    std::filesystem::remove(ini);
}

// the queue timeout must bound the claim-retry cycle too: a retryable admission failure
// re-arms the claim every cycle, the timeout check has to fire on those iterations
static void test_router_queue_timeout_claim_retry(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-timeout.ini";
    {
        std::ofstream f(ini);
        f << "[tshort2]\nmodel = /nonexistent/tshort2.gguf\ndevice = DEVY\nmodel-dupe-queue-timeout = 1\n"
             "[tholder2]\nmodel = /nonexistent/tholder2.gguf\ndevice = DEVY\n"
             "[tother2]\nmodel = /nonexistent/tother2.gguf\ndevice = ODEV\n";
    }

    common_params params;
    params.models_preset        = ini.string();
    params.models_memory_margin = 1; // MiB
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);

    const size_t GiB       = 1024ull * 1024 * 1024;
    const size_t footprint = 10 * GiB;
    const auto mem_row = [](size_t total_, size_t free_, size_t model_, const char * dev) {
        json d       = json::object();
        d["kind"]    = "device";
        d["name"]    = dev;
        d["total"]   = total_;
        d["free"]    = free_;
        d["model"]   = model_;
        d["context"] = 0;
        d["compute"] = 0;
        return d;
    };
    const auto mem_view = [&mem_row](size_t total_, size_t free_, size_t model_, const char * dev) {
        json v       = json::object();
        v["n_ctx"]   = 512;
        v["devices"] = json::array({ mem_row(total_, free_, model_, dev) });
        return v;
    };
    json m_holder = json::object();
    m_holder["result"] = "measured";
    m_holder["min"]    = mem_view(footprint, 0, footprint, "DEVY");
    m_holder["max"]    = mem_view(32 * GiB, 17 * GiB, 0, "DEVY");

    json m_other = json::object();
    m_other["result"] = "measured";
    m_other["min"]    = mem_view(footprint, 0, footprint, "ODEV");
    m_other["max"]    = mem_view(32 * GiB, 17 * GiB, 0, "ODEV");

    // calibrated last: 8 GiB available on DEVY, the holder charge makes it worse
    json m_short  = json::object();
    m_short["result"] = "measured";
    m_short["min"]    = mem_view(footprint, 0, footprint, "DEVY");
    m_short["max"]    = mem_view(32 * GiB, 8 * GiB, 0, "DEVY");

    const auto measuring = [](const json & payload) {
        json data      = json::object();
        data["state"]   = "measuring";
        data["payload"] = payload;
        return std::string(CMD_CHILD_TO_ROUTER_STATE) + data.dump();
    };
    models.handle_child_state("tholder2", SERVER_ROLE_MEASURE, 0, measuring(m_holder));
    models.handle_child_state("tother2", SERVER_ROLE_MEASURE, 0, measuring(m_other));
    models.handle_child_state("tshort2", SERVER_ROLE_MEASURE, 0, measuring(m_short));

    // the holder sits on the deficit device and holds a reservation: eviction is attempted
    // and finds no victim, the failure stays retryable and the claim cycle re-arms; the
    // third replica keeps the victim set non-empty so the claim is granted every cycle
    models.update_status("tholder2", 0, { SERVER_MODEL_STATUS_LOADED });
    models.update_status("tother2", 0, { SERVER_MODEL_STATUS_LOADED });
    models.ensure_model_ready("tholder2"); // fast path: reserves the holder, making it busy

    int target = 0;
    const int64_t start_ms = ggml_time_ms();
    bool got_timeout = false;
    try {
        models.ensure_model_ready("tshort2", [&]() { return ggml_time_ms() - start_ms > 6000; }, &target);
    } catch (const server_queue_timeout_error &) {
        got_timeout = true;
    }
    t.assert_true("the queue timeout bounds the claim-retry cycle", got_timeout);

    models.release_reserved("tholder2", 0);
    std::filesystem::remove(ini);
}

// the load-concurrency cap counts LOADING replicas router-wide: at the cap claims are denied
// but keep their queue entries, a completing load admits the next waiter, cap 0 disables the gate
static void test_router_load_cap(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-loadcap.ini";
    {
        std::ofstream f(ini);
        f << "[capped]\nmodel = /nonexistent/capped.gguf\nmodel-dupe-max = 5\n";
    }

    common_params params;
    params.models_preset        = ini.string();
    params.max_concurrent_loads = 2;
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    // five simultaneous requests line up, two of their claims are in flight with the spawns
    // already LOADING, the cap admits no further claim
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        for (int rid = 0; rid < 5; rid++) {
            sched.join(lk, "capped", rid);
        }
        sched.claim_done(lk, "capped", 0, true);
        sched.claim_done(lk, "capped", 1, true);
    });
    models.update_status("capped", 0, { SERVER_MODEL_STATUS_LOADING });
    models.update_status("capped", 1, { SERVER_MODEL_STATUS_LOADING });

    int granted = 0;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        for (int rid = 2; rid < 5; rid++) {
            if (sched.try_claim(lk, "capped", rid)) {
                granted++;
            }
        }
    });
    t.assert_equal("the cap denies claims while loads are in flight", 0, granted);

    // a completing load admits the next waiter on its kept queue entry
    models.update_status("capped", 0, { SERVER_MODEL_STATUS_LOADED });
    bool admitted = false;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        admitted = sched.try_claim(lk, "capped", 2);
    });
    t.assert_true("the completed load admits the next waiter", admitted);
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.claim_done(lk, "capped", 2, false);
    });

    // cap 0 admits claims regardless of the loads in flight
    common_params params0;
    params0.models_preset        = ini.string();
    params0.max_concurrent_loads = 0;
    server_models models0(params0, 1, argv);
    server_models_sched sched0(models0);
    models0.update_status("capped", 0, { SERVER_MODEL_STATUS_LOADING });
    bool granted0 = false;
    sched0.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched0.join(lk, "capped", 0);
        granted0 = sched0.try_claim(lk, "capped", 0);
    });
    t.assert_true("cap 0 admits claims regardless of loads in flight", granted0);

    std::filesystem::remove(ini);
}

// the queue timeout stays reachable for a cap-blocked waiter: the denied claim never loads,
// the retry cycle keeps spinning until the timeout fires
static void test_router_load_cap_queue_timeout(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-loadcap-timeout.ini";
    {
        std::ofstream f(ini);
        f << "[capwait]\nmodel = /nonexistent/capwait.gguf\nmodel-dupe-queue-timeout = 1\n"
             "[capload]\nmodel = /nonexistent/capload.gguf\n";
    }

    common_params params;
    params.models_preset        = ini.string();
    params.max_concurrent_loads = 1;
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);

    // the in-flight load of the other model holds the single cap slot
    models.update_status("capload", 0, { SERVER_MODEL_STATUS_LOADING });

    int target = 0;
    const int64_t start_ms = ggml_time_ms();
    bool got_timeout = false;
    try {
        models.ensure_model_ready("capwait", [&]() { return ggml_time_ms() - start_ms > 6000; }, &target);
    } catch (const server_queue_timeout_error &) {
        got_timeout = true;
    }
    t.assert_true("the queue timeout fires for a cap-blocked waiter", got_timeout);

    std::filesystem::remove(ini);
}

// the load cap ignores LOADING replicas older than the staleness window: a wedged load ages
// out of the cap accounting instead of denying loads router-wide forever
static void test_router_load_cap_staleness(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-loadcap-stale.ini";
    {
        std::ofstream f(ini);
        f << "[stale]\nmodel = /nonexistent/stale.gguf\nmodel-dupe-max = 3\n";
    }

    common_params params;
    params.models_preset        = ini.string();
    params.max_concurrent_loads = 1;
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    t.assert_true("the load staleness window is 30 min", SERVER_LOAD_STALE_MS == 30 * 60 * 1000);

    models.update_status("stale", 0, { SERVER_MODEL_STATUS_LOADING });

    // within the window the load counts and denies the claim
    sched.load_stale_ms = INT64_MAX; // any stamp is within the window
    bool fresh_denied = false;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        sched.join(lk, "stale", 1);
        fresh_denied = !sched.try_claim(lk, "stale", 1);
    });
    t.assert_true("a load within the window holds the cap", fresh_denied);
    // no claim_done here: a denied claim never set loading and arms no backoff, the entry is
    // already free. Calling it would arm the 1000 ms backoff and deny the retry below for the
    // wrong reason, so the load cap would never be reached a second time.

    // a load past the window does not hold the cap: the retry on the kept entry is granted
    sched.load_stale_ms = -1; // any stamp is older than a negative window
    bool stale_granted = false;
    sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
        stale_granted = sched.try_claim(lk, "stale", 1);
    });
    t.assert_true("a stale load does not hold the cap", stale_granted);

    std::filesystem::remove(ini);
}

// reload reconciliation: an in-place model keeps its startup-resolved dupe config, a model
// added by the reload captures its own device and pins it on the first replica
static void test_router_reload_preset_carryover(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-reload.ini";
    {
        std::ofstream f(ini);
        f << "[alpha]\nmodel = /nonexistent/alpha.gguf\nmodel-dupe-queue-timeout = 7\n"
             "model-dupe-sleep-idle-seconds = 5\ndevice = DEV0\n";
    }

    common_params params;
    params.models_preset = ini.string();
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);

    {
        std::ofstream f(ini);
        f << "[alpha]\nmodel = /nonexistent/alpha.gguf\nmodel-dupe-queue-timeout = 9\n"
             "model-dupe-sleep-idle-seconds = 55\ndevice = DEV0\n"
             "[beta]\nmodel = /nonexistent/beta.gguf\ndevice = DEV1\n";
    }
    models.load_models(); // reload pass: alpha is updated in place, beta is added

    auto alpha = models.get_view("alpha");
    t.assert_true("alpha survives the reload", alpha.has_value());
    if (alpha) {
        t.assert_equal("alpha keeps its startup queue timeout", 7, alpha->meta.dupe_queue_timeout);
        t.assert_equal("alpha keeps its own device", std::string("DEV0"), alpha->meta.own_device);

        // the in-place carryover: the preset keeps the startup keys, a restart is required to change them
        std::string val;
        t.assert_true("alpha's preset keeps the startup queue timeout",
                alpha->meta.preset.get_option("LLAMA_ARG_MODEL_DUPE_QUEUE_TIMEOUT", val) && val == "7");
        t.assert_true("alpha's preset keeps the startup sleep idle",
                alpha->meta.preset.get_option("LLAMA_ARG_MODEL_DUPE_SLEEP_IDLE_SECONDS", val) && val == "5");
    }

    auto beta = models.get_view("beta");
    t.assert_true("beta is added by the reload", beta.has_value());
    if (beta) {
        t.assert_equal("beta captures its own device", std::string("DEV1"), beta->meta.own_device);
        t.assert_equal("beta's first replica pins the model device", std::string("DEV1"),
                beta->replicas.empty() ? std::string() : beta->replicas[0].device);
    }

    std::filesystem::remove(ini);
}

static void test_router_victim_device_filter(testing & t) {
    // a list-device replica holds memory on every member card: a deficit on any member
    // makes it an eviction candidate
    t.assert_true("list member in the deficit set", server_victim_device_holds("ROCm1,ROCm2", { "ROCm2" }));
    t.assert_true("first member in the deficit set", server_victim_device_holds("ROCm1,ROCm2", { "ROCm1" }));
    t.assert_true("no member in the deficit set", !server_victim_device_holds("ROCm1,ROCm2", { "ROCm3" }));

    // single-device behavior unchanged
    t.assert_true("single device match", server_victim_device_holds("ROCm1", { "ROCm1" }));
    t.assert_true("single device mismatch", !server_victim_device_holds("ROCm1", { "ROCm2" }));

    // the empty device stays excluded as before
    t.assert_true("empty excluded", !server_victim_device_holds("", { "ROCm1" }));
}

// dormancy overrides the warm floor: a replica idle past the threshold is an eviction victim
// even when --model-dupe-min shields the model, while a non-dormant replica and a queued one
// stay protected
static void test_router_victim_dormancy(testing & t) {
    // pure helper: dormancy is idleness past the threshold with no active request
    const int64_t now = 1000000;
    t.assert_true("the threshold is 45 s", SERVER_VICTIM_DORMANT_MS == 45 * 1000);
    t.assert_true("idle past the threshold is dormant",
            server_replica_dormant(now - SERVER_VICTIM_DORMANT_MS - 1, 0, now, SERVER_VICTIM_DORMANT_MS));
    t.assert_true("idle exactly at the threshold is not dormant",
            !server_replica_dormant(now - SERVER_VICTIM_DORMANT_MS, 0, now, SERVER_VICTIM_DORMANT_MS));
    t.assert_true("recent activity is not dormant",
            !server_replica_dormant(now - 1000, 0, now, SERVER_VICTIM_DORMANT_MS));
    t.assert_true("an active request is never dormant",
            !server_replica_dormant(0, 1, now, SERVER_VICTIM_DORMANT_MS));

    const auto ini = std::filesystem::temp_directory_path() /
            ("test-server-component-dormancy-" + std::to_string(std::random_device{}()) + ".ini");
    {
        std::ofstream f(ini);
        f << "[dormant_model]\nmodel = /nonexistent/dormant_model.gguf\ndevice = DEVX\n"
          "[seeker]\nmodel = /nonexistent/seeker.gguf\ndevice = DEVX\n";
    }

    common_params params;
    params.models_preset  = ini.string();
    params.model_dupe_min = 1; // warm floor: dormant_model's one replica is shielded
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);
    server_models_sched sched(models);

    // dormant_model's single replica is idle (last_active at the spawn default) and below the
    // floor, dupe_min clamps to its max of 1
    models.update_status("dormant_model", 0, { SERVER_MODEL_STATUS_LOADED });

    // every victim source applies the same gate: below the floor a dormant replica is the
    // victim, the floor shield stands without dormancy, the queue shield overrides it
    const std::vector<std::pair<std::string, std::function<server_models_sched::victim_t (std::unique_lock<std::mutex> &)>>> pickers = {
        { "pick_victim",         [&](std::unique_lock<std::mutex> & lk) { return sched.pick_victim(lk); } },
        { "pick_victim_devices", [&](std::unique_lock<std::mutex> & lk) { return sched.pick_victim_devices(lk, { "DEVX" }); } },
        { "pick_victim_model",   [&](std::unique_lock<std::mutex> & lk) { return sched.pick_victim_model(lk, "dormant_model"); } },
    };
    for (const auto & [name, pick] : pickers) {
        sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
            auto victim = pick(lk);
            t.assert_true(name + ": a dormant replica below the floor is picked", !victim.empty());
            t.assert_true(name + ": the victim is the min-protected replica",
                    victim.name == "dormant_model" && victim.replica_id == 0);
        });

        // with dormancy disabled the floor shield stands: no victim, the pre-fix behavior
        sched.victim_dormant_ms = INT64_MAX;
        sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
            t.assert_true(name + ": a non-dormant replica below the floor is not picked", pick(lk).empty());
        });
        sched.victim_dormant_ms = SERVER_VICTIM_DORMANT_MS;

        // a queued request protects the replica: dormancy does not override the queue shield
        sched.with_admission_lock([&](std::unique_lock<std::mutex> & lk) {
            sched.join(lk, "dormant_model", 0);
            t.assert_true(name + ": a queued replica is not picked", pick(lk).empty());
            sched.leave(lk, "dormant_model", 0);
        });
    }

    std::filesystem::remove(ini);
}

// load watchdog: the stalled-vs-slow split is decided by what the child reports, so the
// predicate is tested directly. a reporting load must survive any duration short of the
// absolute bound, a silent one must be abandoned once the window closes.
static void test_load_watchdog_predicate(testing & t) {
    const int64_t S = SERVER_LOAD_SILENT_MS;
    const int64_t A = SERVER_LOAD_STALE_MS;

    t.assert_true("the load silence window is 5 min", S == 5 * 60 * 1000);
    t.assert_true("the load retry bound is finite", SERVER_LOAD_MAX_RETRIES > 0);

    // a load that started just now and has reported nothing yet is not judged: there is no
    // observation to reason from, and killing here would drop a load that never got going
    t.assert_true("an unobserved load is not expired",
            !server_load_watchdog_expired(1000, 0, 1000, S, A));

    // slow but reporting: the child keeps emitting, so the load is kept alive far past the
    // silence window and up to the absolute bound
    t.assert_true("a reporting load inside the absolute bound survives",
            !server_load_watchdog_expired(1000 + A - 1, 1000 + A - 1, 1000, S, A));
    // 4 * S is 20 min: past the 5 min silence window, still inside the 30 min absolute bound
    t.assert_true("a reporting load well past the silence window survives",
            !server_load_watchdog_expired(1000 + 4 * S, 1000 + 4 * S, 1000, S, A));

    // the absolute bound ends it even while reporting, so a child that emits forever but
    // never becomes ready cannot hold a waiter
    t.assert_true("the absolute bound expires a reporting load",
            server_load_watchdog_expired(1000 + A, 1000 + A, 1000, S, A));

    // wedged: output stopped, so the silence window closes and the load is abandoned
    t.assert_true("a load silent inside the window survives",
            !server_load_watchdog_expired(1000 + S - 1, 1000, 1000, S, A));
    t.assert_true("a load silent past the window is expired",
            server_load_watchdog_expired(1000 + S, 1000, 1000, S, A));

    // a late report restarts the window: progress resets the silence clock, it does not add to it
    t.assert_true("a report after silence resets the window",
            !server_load_watchdog_expired(2000, 2000, 1000, S, A));

    // the bounds are injectable, which is what makes the decision testable without a child.
    // a 150 ms gap is silent under a 100 ms bound but not under the default 5 min one
    t.assert_true("the bounds are injectable",
            server_load_watchdog_expired(450, 300, 0, 100, 1000) &&
            !server_load_watchdog_expired(450, 400, 0, 100, 1000));
}

// the watchdog stamps the replica before it kills, so a waiter can tell a watchdog kill from
// any other unload and retry the load instead of failing the request. the stamp is written from
// the monitor thread, so it is only reachable from inside the class; this fixture is the
// test-only door, matching kv_admit_test above
struct server_models::load_watchdog_test {
    // stamp one replica, exactly as the monitor does before terminate()
    static void mark(server_models & m, const std::string & name, int replica_id) {
        m.mark_load_watchdog(name, replica_id);
    }
    // the stamp the waiter reads to decide whether to retry the load
    static int64_t kill_ms(const server_models & m, const std::string & name, int replica_id) {
        auto it = m.mapping.find(name);
        if (it == m.mapping.end() || replica_id < 0 || replica_id >= (int) it->second.replicas.size()) {
            return -1;
        }
        return it->second.replicas[replica_id].load_kill_ms;
    }
};

static void test_load_watchdog_stamp(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-load-watchdog.ini";
    {
        std::ofstream f(ini);
        f << "[watchdog]\nmodel = /nonexistent/watchdog.gguf\nmodel-dupe-max = 2\n";
    }

    common_params params;
    params.models_preset = ini.string();
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);

    auto stamp = [&](int rid) {
        return server_models::load_watchdog_test::kill_ms(models, "watchdog", rid);
    };

    t.assert_true("no replica is stamped before a kill", stamp(0) == 0);

    server_models::load_watchdog_test::mark(models, "watchdog", 0);
    t.assert_true("the kill stamps replica 0", stamp(0) > 0);
    t.assert_true("the kill leaves replica 1 alone", stamp(1) == 0);

    // an out of range replica and an unknown model are ignored rather than crashing
    server_models::load_watchdog_test::mark(models, "watchdog", 99);
    server_models::load_watchdog_test::mark(models, "no-such-model", 0);
    t.assert_true("an out of range stamp does not disturb replica 0", stamp(0) > 0);

    std::filesystem::remove(ini);
}

// a loading report is the load's progress signal: it must keep advancing the replica's
// activity clock, because that is what separates a slow load from a wedged one
static void test_load_watchdog_progress_signal(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-load-progress.ini";
    {
        std::ofstream f(ini);
        f << "[progress]\nmodel = /nonexistent/progress.gguf\n";
    }

    common_params params;
    params.models_preset = ini.string();
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);

    auto activity = [&]() {
        auto v = models.get_view("progress");
        return (v && !v->replicas.empty()) ? v->replicas[0].last_active : (int64_t) -1;
    };

    const int64_t before = activity();
    models.update_status("progress", 0, { SERVER_MODEL_STATUS_LOADING });
    const int64_t after_load = activity();
    t.assert_true("a loading report advances the activity clock", after_load > before);

    // a later report keeps advancing it: this is the signal the watchdog reads
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    models.update_status("progress", 0, { SERVER_MODEL_STATUS_LOADING });
    t.assert_true("a second loading report advances it again", activity() > after_load);

    // a status that is not a load must not masquerade as progress
    const int64_t stalled = activity();
    models.update_status("progress", 0, { SERVER_MODEL_STATUS_UNLOADED });
    t.assert_true("a non-loading report is not progress", activity() == stalled);

    std::filesystem::remove(ini);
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

// shutdown is a per-process state, a new pool generation over the same table dir must
// not inherit a previous generation's shutdown
static void test_kv_permit_shutdown_generation(testing & t) {
    const std::string tmp = (std::filesystem::temp_directory_path() / ("kv_permit_shutdown_gen_" + std::to_string(std::random_device{}()))).string();
    std::filesystem::create_directories(tmp);

    {
        server_kv_permit_pool a(tmp, {}, false, 1);
        a.shutdown();
        t.assert_true("shutdown defers acquire", !a.acquire(0));
    }

    {
        server_kv_permit_pool b(tmp, {}, false, 1);
        t.assert_true("new generation acquires", b.acquire(0));
        b.release(0);
    }

    std::filesystem::remove_all(tmp);
}

// the holder compacts the ticket FIFO past the record threshold, growth stays bounded
static void test_kv_permit_ticket_compaction(testing & t) {
    const std::string tmp = (std::filesystem::temp_directory_path() / ("kv_permit_compaction_" + std::to_string(std::random_device{}()))).string();
    std::filesystem::create_directories(tmp);

    {
        server_kv_permit_pool pool(tmp, {}, false, 1);
        bool ok = true;
        for (int i = 0; i < 300; i++) {
            if (!pool.acquire(0)) {
                ok = false;
                break;
            }
            pool.release(0);
        }
        t.assert_true("acquires in loop", ok);

        const std::string tickets = tmp + "/.kv-permits/worker0.tickets";
        std::error_code ec;
        const auto sz = std::filesystem::file_size(tickets, ec);
        t.assert_true("ticket file exists", !ec);
        t.assert_true("ticket file bounded", !ec && sz <= 128 * 32);

        t.assert_true("acquire after compaction", pool.acquire(0));
        pool.release(0);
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

// test-only fixture, declared a friend in server-models.h: it drives the private
// aggregate admission path on crafted replica state. The state under test (an unacked
// reduction whose dispatched target overwrote the cap) is a transient LOADING window
// with no external seam to hold it, so the test crafts it directly.
struct server_models::kv_admit_test {
    // one admission under the lock, exactly as load_replica() calls it
    static int32_t admit(server_models & m, const std::string & name, int replica_id, int64_t queue_deadline_ms) {
        std::unique_lock<std::mutex> lk(m.mutex);
        return m.kv_admit(name, replica_id, lk, queue_deadline_ms);
    }
    // a replica slot, for crafting state and post-asserts
    static replica_t * replica(server_models & m, const std::string & name, int replica_id) {
        auto it = m.mapping.find(name);
        if (it == m.mapping.end() || replica_id < 0 || replica_id >= (int) it->second.replicas.size()) {
            return nullptr;
        }
        return &it->second.replicas[replica_id];
    }
};

// kv_admit aggregate ordering, one case per branch condition of the H1 fix:
// 1. an unreported replica with an unacked reduction in flight blocks the admission,
//    its cap is the dispatched target, not freed capacity; without the else-if branch
//    the admission returns the share and the caller spawns overcommit
// 2. the !kv_cap_reported gate: a reported member at or below the share does not block
//    even with a generation in flight, committed is ground truth
// 3. the kv_gen_pending != -1 gate: an unreported member with nothing in flight does
//    not block, its cap equals the physical cap and is trustworthy
// 4. the LOADING lowering: a childless member takes the lowered cap in place
// Each case is falsifiable by inspection: deleting the named condition flips it.
//
// Documented gap: the churn-deadline throw in the done branch ("budget admission
// churned past its deadline") is not deterministically constructible here - it needs
// a required member to ack between two share revalidations, which is race timing.
// Its mitigation is pinned indirectly: it reuses ack_deadline(), whose enforcement
// case 1 exercises, and it fails closed through the same deferred-admission contract.
static void test_kv_admit_unacked_pending(testing & t) {
    const auto ini = std::filesystem::temp_directory_path() / "test-server-component-kv-admit.ini";
    {
        std::ofstream f(ini);
        f << "[kvtest]\n"
          << "model = /nonexistent/kvtest.gguf\n"
          << "LLAMA_ARG_CACHE_RAM = 100\n"
          << "LLAMA_ARG_MODEL_DUPE_MAX = 2\n";
    }

    common_params params;
    params.models_preset       = ini.string();
    char a0[] = "test-server-component";
    char * argv[] = { a0 };
    server_models models(params, 1, argv);

    t.assert_true("the preset model is registered", models.has_model("kvtest"));

    replica_t * a = server_models::kv_admit_test::replica(models, "kvtest", 0);
    replica_t * c = server_models::kv_admit_test::replica(models, "kvtest", 1);
    if (!t.assert_true("both replica slots exist", a != nullptr && c != nullptr)) {
        std::filesystem::remove(ini);
        return;
    }

    // population 2, budget 100 -> share 50; every case starts from default state
    const auto reset = [](replica_t * o) { *o = replica_t{}; };

    // case 1 (H1): A holds an unacked reduction whose dispatched target equals the new
    // share, so kv_cur_cap(A) reads exactly the share and the capacity looks freed
    {
        reset(a);
        reset(c);
        const int64_t deadline = ggml_time_ms() + 200; // bounds the ack wait, no sleep
        a->status          = SERVER_MODEL_STATUS_LOADING; // counted in the population
        a->subproc         = std::make_shared<server_subproc>(); // a child exists, it never acks
        a->kv_gen_sent     = 7;
        a->kv_gen_pending  = 7; // the reduction is in flight, unacked
        a->kv_limit_mib    = 50; // the dispatched target overwrote the cap
        a->kv_cap_reported = false;
        c->status          = SERVER_MODEL_STATUS_LOADING; // the admitted replica, LOADING already

        bool deferred = false;
        try {
            server_models::kv_admit_test::admit(models, "kvtest", 1, deadline);
        } catch (const std::runtime_error & e) {
            deferred = std::string(e.what()).find("admission deferred") != std::string::npos;
        }
        t.assert_true("the unacked reduction defers the admission", deferred);
        t.assert_true("the blocked member is marked degraded", a->kv_degraded);
        t.assert_equal("the pending generation is untouched", (int64_t) 7, a->kv_gen_pending);
        t.assert_equal("the admitted replica holds the share", (int32_t) 50, c->kv_limit_mib);
    }

    // case 2 (!kv_cap_reported gate): a reported member at or below the share does not
    // block even with a generation in flight
    {
        reset(a);
        reset(c);
        const int64_t deadline = ggml_time_ms() + 200;
        a->status           = SERVER_MODEL_STATUS_LOADED;
        a->subproc          = std::make_shared<server_subproc>();
        a->kv_gen_sent      = 7;
        a->kv_gen_pending   = 7; // in flight, but the committed cap is already <= share
        a->kv_limit_mib     = 40;
        a->kv_committed_mib = 40;
        a->kv_cap_reported  = true;
        c->status           = SERVER_MODEL_STATUS_LOADING;

        int32_t share = -2;
        bool threw = false;
        try {
            share = server_models::kv_admit_test::admit(models, "kvtest", 1, deadline);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        t.assert_true("a reported member at the share does not defer", !threw);
        t.assert_equal("the admission returns the share", (int32_t) 50, share);
        t.assert_equal("the in-flight generation is untouched", (int64_t) 7, a->kv_gen_pending);
        t.assert_true("the reported member stays clean", !a->kv_degraded);
    }

    // case 3 (kv_gen_pending != -1 gate): an unreported member with nothing in flight
    // has cap == physical, trustworthy at or below the share
    {
        reset(a);
        reset(c);
        const int64_t deadline = ggml_time_ms() + 200;
        a->status           = SERVER_MODEL_STATUS_LOADED;
        a->subproc          = std::make_shared<server_subproc>();
        a->kv_limit_mib     = 40;
        a->kv_cap_reported  = false;
        a->kv_gen_pending   = -1; // nothing in flight
        c->status           = SERVER_MODEL_STATUS_LOADING;

        int32_t share = -2;
        bool threw = false;
        try {
            share = server_models::kv_admit_test::admit(models, "kvtest", 1, deadline);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        t.assert_true("an idle unreported member does not defer", !threw);
        t.assert_equal("the admission returns the share", (int32_t) 50, share);
        t.assert_equal("no generation is invented", (int64_t) -1, a->kv_gen_pending);
        t.assert_true("the member stays clean", !a->kv_degraded);
    }

    // case 4 (LOADING lowering): a childless member takes the lowered cap in place, no
    // command can reach it and the spawn reads kv_limit_mib under the same lock
    {
        reset(a);
        reset(c);
        const int64_t deadline = ggml_time_ms() + 200;
        a->status       = SERVER_MODEL_STATUS_LOADING;
        a->subproc      = nullptr; // no child yet
        a->kv_limit_mib = 100; // the stale spawn cap
        c->status       = SERVER_MODEL_STATUS_LOADING;

        int32_t share = -2;
        bool threw = false;
        try {
            share = server_models::kv_admit_test::admit(models, "kvtest", 1, deadline);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        t.assert_true("the LOADING lowering does not defer", !threw);
        t.assert_equal("the admission returns the share", (int32_t) 50, share);
        t.assert_equal("the childless member cap is lowered in place", (int32_t) 50, a->kv_limit_mib);
        t.assert_equal("no resize generation is invented", (int64_t) -1, a->kv_gen_pending);
    }

    std::filesystem::remove(ini);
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

// ticket states in the .tickets files: 0 pending, 1 done, 2 pruned
static constexpr uint32_t KV_TICKET_STATE_PENDING = 0;
static constexpr uint32_t KV_TICKET_STATE_DONE    = 1;

// release() only honours the thread that took the permit. A release from any other thread is
// refused and must leave the ticket pending, otherwise a stray release from a worker pool
// thread would mark a live permit done and admit a second holder.
// expected red against a build with no held_thread check: UNVERIFIED, not built and not run
static void test_kv_permit_release_foreign_thread(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-foreign-release-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool pool(dir.string(), {}, false, 1);
    t.assert_true("pool ready", pool.n_slots() == 1);
    t.assert_true("holder acquires", pool.acquire(0));

    std::thread foreign([&] {
        pool.release(0);
    });
    foreign.join();

    std::vector<uint32_t> states = kv_read_tickets(dir);
    t.assert_true("one ticket", states.size() == 1);
    t.assert_true("foreign release left the ticket pending",
            !states.empty() && states[0] == KV_TICKET_STATE_PENDING);

    pool.release(0);
    states = kv_read_tickets(dir);
    t.assert_true("owner release marks the ticket done",
            !states.empty() && states[0] == KV_TICKET_STATE_DONE);

    fs::remove_all(dir);
}

// The pid guard in release() runs before the held_ticket and held_thread checks. A forked
// child inherits the parent's bookkeeping and, on Linux, often the same thread::id, so without
// it the child would release a permit the parent still believes it holds.
// expected red against a build with no getpid guard: UNVERIFIED, not built and not run
static void test_kv_permit_release_from_forked_child(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-child-release-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_kv_permit_pool pool(dir.string(), {}, false, 1);
    t.assert_true("pool ready", pool.n_slots() == 1);
    t.assert_true("parent acquires", pool.acquire(0));

    int pipefd[2];
    t.assert_true("pipe", pipe(pipefd) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        close(pipefd[0]);
        // _exit skips the pool destructor, the child must not tear down inherited state
        pool.release(0);
        char done = 'D';
        ssize_t wr = write(pipefd[1], &done, 1);
        (void) wr;
        _exit(0);
    }

    close(pipefd[1]);
    char done = 0;
    ssize_t rd = read(pipefd[0], &done, 1);
    close(pipefd[0]);
    t.assert_true("child returned from release", rd == 1 && done == 'D');

    int status = 0;
    t.assert_true("child exited", waitpid(pid, &status, 0) == pid);

    std::vector<uint32_t> states = kv_read_tickets(dir);
    t.assert_true("one ticket", states.size() == 1);
    t.assert_true("child could not release the parent permit",
            !states.empty() && states[0] == KV_TICKET_STATE_PENDING);

    pool.release(0);
    states = kv_read_tickets(dir);
    t.assert_true("parent still releases",
            !states.empty() && states[0] == KV_TICKET_STATE_DONE);

    fs::remove_all(dir);
}

// A torn write leaves a partial trailing record. The scan truncates it back to the record
// boundary first, so the ticket file stays a whole number of records and the tail bytes can
// never be read as a record. Without the repair the size is silently rounded down and the
// partial record is ignored forever.
// expected red against a build with no alignment repair: UNVERIFIED, not built and not run
static void test_kv_permit_ticket_file_alignment(testing & t) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path() / ("test-kv-align-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    {
        server_kv_permit_pool pool(dir.string(), {}, false, 1);
        t.assert_true("holder acquires", pool.acquire(0));
        pool.release(0);
    }

    const fs::path tickets = dir / ".kv-permits" / "worker0.tickets";
    struct stat st0;
    t.assert_true("ticket file exists", stat(tickets.c_str(), &st0) == 0);
    t.assert_true("ticket file is a whole number of records", st0.st_size % 32 == 0);

    // plant a torn tail: half a record, what a holder dies mid-append leaves behind
    {
        std::ofstream f(tickets.string(), std::ios::binary | std::ios::app);
        char partial[16];
        memset(partial, 0xa5, sizeof(partial));
        f.write(partial, sizeof(partial));
    }

    struct stat st1;
    t.assert_true("file is misaligned before the repair",
            stat(tickets.c_str(), &st1) == 0 && st1.st_size % 32 != 0);

    // the repair runs inside acquire, so it happens in a child that raises SIGALRM after 10 s.
    // A build that spins instead of repairing then dies on the alarm, the read below returns
    // EOF, waitpid reaps it, and the realignment assert is what reports the failure
    int pipefd[2];
    t.assert_true("pipe", pipe(pipefd) == 0);

    pid_t pid = fork();
    t.assert_true("fork", pid >= 0);

    if (pid == 0) {
        close(pipefd[0]);
        alarm(10);
        server_kv_permit_pool child_pool(dir.string(), {}, false, 1);
        char flag = child_pool.acquire(0) ? 'Y' : 'N';
        ssize_t wr = write(pipefd[1], &flag, 1);
        (void) wr;
        _exit(0);
    }

    close(pipefd[1]);
    char flag = 0;
    ssize_t rd = read(pipefd[0], &flag, 1);
    close(pipefd[0]);

    int status = 0;
    t.assert_true("child exited", waitpid(pid, &status, 0) == pid);
    t.assert_true("acquire after a torn record", rd == 1 && flag == 'Y');

    struct stat st2;
    t.assert_true("ticket file realigned", stat(tickets.c_str(), &st2) == 0 && st2.st_size % 32 == 0);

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

#if defined(__linux__)

// Naming convention for every fork test below. The three names must agree, otherwise a failure
// cannot be traced back to the body that produced it:
//   body     kv_body_<stem>, returns 0 or the 1-based index of the first failed check
//   wrapper  test_kv_<stem>, passes <stem> to kv_fork_check, so a failure prints "<stem>: check N"
//   main     t.test("kv_<stem>", test_kv_<stem>)
// A body must not call t.assert_*(): it holds a copy of the counter, not the parent's.

// the outcome of a bounded fork: the child encodes its result in the exit status only, an
// assertion there would print into the inherited stdout copy and bump a counter copy the
// parent never reads
struct kv_fork_result {
    bool timed_out    = false; // the deadline expired with the child still running
    bool setup_failed = false; // pipe() or fork() failed, no child ever ran
    int  last_stage   = 0;     // last stage marker the child wrote before it stopped
    int  exit_code    = -1;    // value passed to _exit(), -1 if the child never returned one
    int  term_signal  = 0;     // signal that killed the child, 0 if it exited normally
};

// the fork bound is deliberately short: a deadlock in a gated callback is reported in seconds
// instead of waiting out the 30 minute wake timeout
static const int KV_FORK_TIMEOUT_MS = 20000;

// one byte on the marker pipe, written BEFORE the blocking call it precedes: on a hang the
// last marker names the call that never returned
static void kv_fork_stage(int fd, int stage) {
    const char  c       = (char) stage;
    const ssize_t ignored = write(fd, &c, 1);
    (void) ignored;
}

// runs fn in a forked child and bounds the wait independently of the child's progress:
// poll() on the marker pipe, waitpid(WNOHANG) against a monotonic deadline, SIGKILL, then a
// blocking waitpid. No alarm()/setitimer(): a handler that longjmps out of a test would skip
// testing::test()'s stack pop, and the deadline does not depend on the code under test.
//
// fork() here copies the process, the child keeps only the calling thread, so fn must build
// its own objects and spawn its own threads rather than reuse anything the parent holds
template <typename F>
static kv_fork_result kv_fork_bounded(F fn, int timeout_ms) {
    kv_fork_result res;

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        res.setup_failed = true;
        res.last_stage   = -1;
        return res;
    }

    const pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        res.setup_failed = true;
        res.last_stage   = -2;
        return res;
    }

    if (pid == 0) {
        close(pipefd[0]);

        int status = 1;
        try {
            status = fn(pipefd[1]);
        } catch (...) {
            status = 1;
        }

        // _exit() runs no inherited destructors and does not flush the stdout buffer the child
        // copied from the parent, which would otherwise be emitted a second time
        _exit(status);
    }

    close(pipefd[1]);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    for (;;) {
        int  status = 0;
        const pid_t reaped = waitpid(pid, &status, WNOHANG);
        if (reaped == pid) {
            res.exit_code   = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            res.term_signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
            break;
        }

        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0); // blocking, the child is dead by now
            // term_signal stays 0: this kill is the timeout report, not a crash in the child
            res.timed_out = true;
            break;
        }

        struct pollfd pfd;
        pfd.fd      = pipefd[0];
        pfd.events  = POLLIN;
        pfd.revents = 0;

        // pr <= 0 just means no marker yet or a signal, the deadline above bounds the loop
        if (poll(&pfd, 1, 20) > 0) {
            char c = 0;
            if (read(pipefd[0], &c, 1) == 1) {
                res.last_stage = (int) (unsigned char) c;
            }
        }
    }

    // drain the markers the child wrote before it exited, so a fast failure still reports where
    for (;;) {
        struct pollfd pfd;
        pfd.fd      = pipefd[0];
        pfd.events  = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) <= 0) {
            break;
        }
        char c = 0;
        if (read(pipefd[0], &c, 1) != 1) {
            break;
        }
        res.last_stage = (int) (unsigned char) c;
    }

    close(pipefd[0]);
    return res;
}

// runs a check body in a forked child under the bound above. The body returns 0 when every
// check held or the index of the first that did not; the names stay here so a failure is
// identifiable without the child printing anything
static void kv_fork_check(testing & t, const std::string & name,
        const std::vector<std::string> & checks, int (*body)(int), int timeout_ms) {
    const kv_fork_result res = kv_fork_bounded([body](int stage_fd) {
        return body(stage_fd);
    }, timeout_ms);

    // the fork never happened: say so plainly, this is not a hang in the code under test
    if (res.setup_failed) {
        t.assert_true("SETUP: " + name + " could not fork, stage "
                + std::to_string(res.last_stage), false);
        return;
    }

    if (res.timed_out) {
        // a hang is not a failed assertion: name it, with the last stage the child reached
        t.assert_true("HANG: " + name + " passed " + std::to_string(timeout_ms)
                + " ms, last stage marker " + std::to_string(res.last_stage), false);
        return;
    }

    // a signal death is not a check index: left alone it prints as an unnamed "check -1" and
    // reads like a broken assertion rather than a crash
    if (res.term_signal != 0) {
        t.assert_true("SIGNAL: " + name + " was killed by signal " + std::to_string(res.term_signal)
                + ", last stage marker " + std::to_string(res.last_stage), false);
        return;
    }

    const int bad = res.exit_code;
    t.assert_true(name + ": check " + std::to_string(bad)
            + (bad > 0 && bad <= (int) checks.size() ? " failed (" + checks[bad - 1] + ")" : std::string()),
            bad == 0);
}

// The SIGNAL branch above is only worth having if a signal death is really reported as one:
// unhandled it would print as an unnamed "check -1" and read like a broken assertion rather than
// a crash. This drives the branch for real instead of reasoning about it. It validates the
// diagnostic, not any production code.
static int kv_body_fork_reports_signal_death(int stage_fd) {
    (void) stage_fd;
    raise(SIGUSR1); // no handler is installed, the default disposition ends the child
    return 0;       // unreachable
}

static void test_kv_fork_reports_signal_death(testing & t) {
    const kv_fork_result res = kv_fork_bounded([](int stage_fd) {
        return kv_body_fork_reports_signal_death(stage_fd);
    }, KV_FORK_TIMEOUT_MS);

    const bool ok = !res.setup_failed && !res.timed_out
            && res.term_signal == SIGUSR1 && res.exit_code == -1;

    t.assert_true("kv_fork_reports_signal_death: expected SIGUSR1, got signal "
            + std::to_string(res.term_signal) + ", exit " + std::to_string(res.exit_code)
            + (res.timed_out ? ", timed out" : "")
            + (res.setup_failed ? ", setup failed" : ""), ok);
}

// Documented gap: cancel_handoffs() not returning while a handoff callback is still running
// cannot be tested here. The only flag a cancel sets, handoff_cancel, is private, and the
// public queue_handoff() probe raises n_handoffs_in_flight, which unblocks even a cancel
// waiting only on that count. Seeing "cancel returned early" requires the cancel to be inside
// its wait, and nothing outside the class can observe that.
//
// What is kept is the precondition that makes the defect possible, which needs no timing:
// run_handoff() drops the claim before it invokes handoff_done(), so the count reads 0 while
// the callback is still running. A join that waits only on the count returns inside it.
static int kv_body_handoff_claim_drops_before_callback(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-claim-drop-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_prompt_cache_disk disk(make_disk_params(dir.string(), "0123456789abcdef", 0));

    std::atomic<bool> entered{false};
    std::atomic<int> claim_at_entry{-1};

    disk.handoff_done = [&] {
        claim_at_entry.store(disk.handoffs_in_flight());
        entered.store(true);
    };

    if (!disk.queue_handoff([] {})) {
        disk.drain();
        fs::remove_all(dir);
        return 1;
    }

    kv_fork_stage(stage_fd, 1);

    if (!kv_wait_for([&] { return entered.load(); }, 5000)) {
        disk.drain();
        fs::remove_all(dir);
        return 2;
    }

    disk.drain();
    fs::remove_all(dir);

    return claim_at_entry.load() == 0 ? 0 : 3;
}

// Documented gap: the atomicity of defer_if_handoff() - reading the handoff count and
// inserting under one mutex_tasks critical section - cannot be tested here. Proving it needs a
// thread parked between the read and the insert, but the count callback runs under mutex_tasks,
// so a parked deferer also blocks pop_deferred_tasks(), which takes the same lock: the drain
// never completes, and main cannot release the deferer without first observing that drain. An
// expiring wait proves nothing in either direction.
//
// What is kept is the gate contract itself, single threaded and deterministic: a task arriving
// while a handoff is in flight is deferred, one arriving after it clears is not.
static int kv_body_defer_gate_contract(int stage_fd) {
    server_queue queue;

    std::atomic<int> n_handoffs{1};
    queue.on_handoff_count([&] { return n_handoffs.load(); });

    kv_fork_stage(stage_fd, 1);

    server_task held_task(SERVER_TASK_TYPE_COMPLETION);
    held_task.id = 1;
    const bool held = queue.defer_if_handoff(std::move(held_task));
    const size_t n_deferred = queue.queue_tasks_deferred_size();

    // the handoff clears, the gate has to open again
    n_handoffs.store(0);

    server_task passed_task(SERVER_TASK_TYPE_COMPLETION);
    passed_task.id = 2;
    const bool passed = !queue.defer_if_handoff(std::move(passed_task));
    const size_t n_deferred_after = queue.queue_tasks_deferred_size();

    queue.terminate(); // the constructor installed global command handlers on this queue

    if (!held) {
        return 1;
    }
    if (n_deferred != 1) {
        return 2;
    }
    if (!passed) {
        return 3;
    }
    return n_deferred_after == 1 ? 0 : 4;
}

// a handoff dropped by handoff_cancel never ran, but it gated the dispatch: the writer must
// report the drop so the tasks deferred for its claim are retried. Without the report those
// tasks wait for an event that never comes
static int kv_body_dropped_handoff_reports(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-drop-report-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_prompt_cache_disk disk(make_disk_params(dir.string(), "0123456789abcdef", 0));

    std::atomic<int> n_callbacks{0};
    std::atomic<bool> started{false};
    disk.handoff_done = [&] { n_callbacks.fetch_add(1); };

    std::atomic<bool> cancel_pre{false};

    // the running handoff holds the writer, so nothing else can start until its body returns
    if (!disk.queue_handoff([&] {
            started.store(true);
            while (!cancel_pre.load()) { std::this_thread::yield(); }

            // queue_handoff() refuses once handoff_cancel is set, so this loop cannot end
            // before the cancel landed: every handoff below is queued into a cancelling disk
            // and the writer drops the whole batch in one go
            kv_fork_stage(stage_fd, 2); // the spin below, if it never sees a refusal
            while (disk.queue_handoff([] {})) {}
        })) {
        disk.cancel_handoffs();
        disk.drain();
        fs::remove_all(dir);
        return 1;
    }

    // the batch below is only dropped if the handoff above is already RUNNING: before that the
    // writer can drop both in one batch and report once
    if (!kv_wait_for([&] { return started.load(); }, 5000)) {
        cancel_pre.store(true);
        disk.cancel_handoffs();
        disk.drain();
        fs::remove_all(dir);
        return 4;
    }

    // the handoff that takes the drop path with the batch
    if (!disk.queue_handoff([] {})) {
        cancel_pre.store(true);
        disk.cancel_handoffs();
        disk.drain();
        fs::remove_all(dir);
        return 2;
    }

    std::thread canceler([&] {
        cancel_pre.store(true);
        disk.cancel_handoffs();
    });

    kv_fork_stage(stage_fd, 1);
    canceler.join();

    disk.drain();
    fs::remove_all(dir);

    // one for the handoff that ran, one for the dropped batch: a batch of any size reports once
    return n_callbacks.load() == 2 ? 0 : 3;
}

// What this covers is queue dispatch plus the run_handoff() claim lifetime: a resize requested
// on a looping queue reaches the registered callback, and that callback sees the claim held
// while the handoff body runs and clear once the body has returned. run_kv_resize() is private,
// so the resize is driven through request_kv_resize() and observed in the callback.
//
// What this does NOT cover: the production deferral gate in apply_kv_resize(). That is a private
// member of the server context, unreachable from this TU, and the gate predicate below is this
// test's own copy of it. Breaking the production gate would not fail this test.
//
// The window this documents but does not assert closed: run_handoff() drops the claim BEFORE it
// runs handoff_done(), so handoffs_in_flight() reads 0 while that callback is still running.
// The gap is reachable and benign; asserting either direction would pin a choice nobody made.
static int kv_body_resize_callback_sees_claim_lifetime(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-resize-handoff-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_prompt_cache_disk disk(make_disk_params(dir.string(), "0123456789abcdef", 0));
    server_queue queue;

    std::atomic<bool> body_in{false};
    std::atomic<bool> body_release{false};
    std::atomic<bool> cb_in{false};
    std::atomic<bool> cb_release{false};
    std::atomic<int>  n_deferred{0};
    std::atomic<bool> accepted{false};

    // the loop calls this every iteration with no null check, so it must be registered
    queue.on_update_slots([] {});

    // this gate stands in for the production one; see the note above on what it does not cover
    queue.on_kv_resize([&](int64_t, int32_t) {
        if (disk.handoffs_in_flight() > 0) {
            n_deferred.fetch_add(1);
            return false;
        }

        accepted.store(true);
        return true;
    });

    // runs after the claim is dropped, which is the gap described above
    disk.handoff_done = [&] {
        cb_in.store(true);
        while (!cb_release.load()) { std::this_thread::yield(); }
    };

    std::thread loop;
    int code = 1;

    // both gates are released on every path: the writer sits in handoff_done until cb_release
    auto finish = [&](int c) {
        body_release.store(true);
        cb_release.store(true);
        queue.terminate();
        if (loop.joinable()) {
            loop.join();
        }
        disk.drain();
        fs::remove_all(dir);
        code = c;
    };

    if (!disk.queue_handoff([&] {
            body_in.store(true);
            while (!body_release.load()) { std::this_thread::yield(); }
        })) {
        finish(1);
        return code;
    }

    loop = std::thread([&] { queue.start_loop(); });

    // the handoff must be RUNNING before the resize arrives, enqueueing only puts it in a list
    if (!kv_wait_for([&] { return body_in.load(); }, 5000)) {
        finish(2);
        return code;
    }

    kv_fork_stage(stage_fd, 1);
    queue.request_kv_resize(1, 64);

    // the claim is held, so this must be deferred rather than applied
    if (!kv_wait_for([&] { return n_deferred.load() > 0; }, 5000)) {
        finish(3);
        return code;
    }

    kv_fork_stage(stage_fd, 2);

    // the extraction finishes: run_handoff() drops the claim, then calls handoff_done()
    body_release.store(true);

    if (!kv_wait_for([&] { return cb_in.load(); }, 5000)) {
        finish(4);
        return code;
    }

    // release the gate BEFORE requiring the resize to complete: the retry must not be made to
    // wait on a callback this thread is still holding
    cb_release.store(true);

    // the queue drops a rejected resize rather than keeping it pending, so the retry is driven
    // here by hand the way production's idle and tick hooks do
    queue.request_kv_resize(1, 64);

    if (!kv_wait_for([&] { return accepted.load(); }, 5000)) {
        finish(5);
        return code;
    }

    finish(0);
    return code;
}

// The writer must take a queued handoff up as soon as it is queued, not when its 1 s wait
// deadline happens to expire. queue_handoff() raises the claim and notifies before it returns, so
// handoffs_in_flight() reads 1 the instant the call returns whatever the wake predicate says: the
// claim cannot separate "queued" from "the writer is in the body". The signal measured here is set
// by the body itself, on the writer thread, and run_handoff() is the only caller it has.
//
// Where the bound comes from: the predicate, not a distribution. A predicate that tests only
// `stopping` cannot see a queued handoff in whichever state the writer happens to be in. One that
// has not parked yet takes the wait's deadline when it enters, a full window from there. One that
// has parked is woken by the notify, finds the predicate false all the same, and goes back to
// waiting on that deadline, which wait_for fixes once at entry, so the notify neither advances it
// nor resets it. Either way the body is entered at the writer's own deadline, not when the handoff
// is queued. A predicate that reads the queue wakes a parked writer at once and is already true
// when an unparked writer enters, so which state the writer was in does not change the result. The
// state is not observable from outside the class and is not asserted, and the argument does not
// need it.
//
// Known limitation: nothing here asserts or measures when the handoff is queued relative to the
// writer entering its wait, and the discrimination against a queue-blind predicate depends on that
// being early in the window, since with a 1 s wait and a 200 ms bound a gap of roughly 800 ms or
// more would let the old predicate pass this test too.
//
// What this does not cover: the dispatch stall the delay causes. defer_if_handoff() defers every
// task while the claim is held, but the queue side is another unit and its gate is covered by
// kv_defer_gate_contract.
static int kv_body_handoff_pickup_latency(int stage_fd) {
    namespace fs = std::filesystem;

    // the bound, the latency that names the writer running its window out, and the wait that
    // bounds the search for the body. The wait is generous on purpose: a body that never arrives
    // is reported with its number attached rather than as a bare timeout at the bound
    const int64_t bound_us    = 200000; // the writer must be in the body within this of the call
    const int64_t deadline_us = 900000; // at or above this the writer ran its window out
    const int     wait_ms     = 5000;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-handoff-latency-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    server_prompt_cache_disk disk(make_disk_params(dir.string(), "0123456789abcdef", 0));

    std::atomic<bool>     body_in{false};
    std::atomic<uint64_t> t_body_us{0};

    kv_fork_stage(stage_fd, 1);

    // taken before the call, so the measurement carries queue_handoff() itself
    const uint64_t t_queue_us = kv_now_us();

    if (!disk.queue_handoff([&] {
            // the first statement of the body: the writer entering, not the handoff finishing,
            // run_handoff() does its permit work and its claim bookkeeping only after this
            t_body_us.store(kv_now_us());
            body_in.store(true);
        })) {
        disk.drain();
        fs::remove_all(dir);
        return 1;
    }

    kv_fork_stage(stage_fd, 2);

    const bool    entered    = kv_wait_for([&] { return body_in.load(); }, wait_ms);
    const int64_t latency_us = entered ? (int64_t) (t_body_us.load() - t_queue_us) : -1;

    // the child inherits a copy of the parent's stdout buffer, so the number goes to stderr
    fprintf(stderr, "[kv_handoff_pickup_latency] entered = %d, latency = %lld us, bound = %lld us\n",
            (int) entered, (long long) latency_us, (long long) bound_us);

    disk.drain();
    fs::remove_all(dir);

    if (!entered) {
        return 2;
    }

    // both of these fail, the split only names the cause: a rejected latency of unknown origin,
    // or the deadline signature of a predicate that never looked at the queue
    if (latency_us >= deadline_us) {
        return 4;
    }
    if (latency_us > bound_us) {
        return 3;
    }

    return 0;
}

static void test_kv_handoff_claim_drops_before_callback(testing & t) {
    kv_fork_check(t, "handoff_claim_drops_before_callback", {
            "queue_handoff refused, no handoff to run",
            "the handoff callback never ran",
            "the claim was still held when the callback ran"},
            kv_body_handoff_claim_drops_before_callback, KV_FORK_TIMEOUT_MS);
}

static void test_kv_defer_gate_contract(testing & t) {
    kv_fork_check(t, "defer_gate_contract", {
            "the task was not deferred while a handoff was in flight",
            "the deferred list did not hold exactly the deferred task",
            "the task was deferred again after the handoff cleared",
            "the deferred list changed while the gate was open"},
            kv_body_defer_gate_contract, KV_FORK_TIMEOUT_MS);
}

// shutdown arriving while the sleep teardown callbacks run: the loop drops mutex_tasks for
// them, so terminate() must be able to take it and finish inside that window
static int kv_body_shutdown_during_teardown(int stage_fd) {
    server_queue queue;

    std::atomic<bool> teardown_entered{false};
    std::atomic<bool> teardown_release{false};
    std::atomic<bool> reload_called{false};
    std::atomic<bool> terminate_returned{false};

    queue.on_new_task([](server_task &&, bool) { return true; });
    queue.on_update_slots([] {});

    queue.on_sleeping_state([&](bool sleeping) {
        if (!sleeping) {
            reload_called.store(true);
            return;
        }
        teardown_entered.store(true);
        while (!teardown_release.load()) { std::this_thread::yield(); }
    });

    // start_loop() blocks its caller, so the loop runs here and joining it proves it exited
    std::thread loop_thread([&] { queue.start_loop(0); });

    kv_fork_stage(stage_fd, 1);

    if (!kv_wait_for([&] { return teardown_entered.load(); }, 5000)) {
        teardown_release.store(true);
        queue.terminate();
        loop_thread.join();
        return 2;
    }

    std::thread terminator([&] {
        queue.terminate();
        terminate_returned.store(true);
    });

    // terminate() needs mutex_tasks, which the loop has dropped for the teardown. Waiting
    // with the gate still closed keeps the observation inside that window
    const bool terminated_during_teardown =
            kv_wait_for([&] { return terminate_returned.load(); }, 5000);

    kv_fork_stage(stage_fd, 2);

    teardown_release.store(true);
    terminator.join();

    kv_fork_stage(stage_fd, 3);

    // the loop must notice running == false and return, not wake and reload
    loop_thread.join();

    queue.terminate(); // the constructor installed global command handlers on this queue

    if (!terminated_during_teardown) {
        return 3;
    }

    return reload_called.load() ? 4 : 0;
}

static void test_kv_shutdown_during_teardown(testing & t) {
    kv_fork_check(t, "shutdown_during_teardown", {
            "setup",
            "the loop never reached the sleep teardown",
            "terminate() did not complete while the teardown callback was still running",
            "the reload callback ran after shutdown, the loop did not honor it"},
            kv_body_shutdown_during_teardown, KV_FORK_TIMEOUT_MS);
}

// The reload window runs with mutex_tasks dropped and sleeping still true: sleeping is only
// cleared after the last reload callback returns, so neither the teardown that drained the
// cache nor the reload that rewrites it can observe a half-torn state.
//
// What this does NOT cover: the ordering of the req_stop_sleeping latch. That field is private
// with no accessor, and it is already true for the whole reload window by construction - the
// wait above it exits only on !running || req_stop_sleeping, and the !running path skips the
// reload. Clearing it after the teardown callbacks instead of after the reload would differ in
// nothing observable, so this test would NOT fail on that ordering.
//
// Distinct from shutdown_during_teardown, which gates cb(true) to prove terminate() can take the
// lock during teardown; this one gates cb(false) and covers the reload window.
//
// Bounds, all enforced outside the code under test rather than by a wait_for() expiry:
// - the wake thread needs mutex_tasks to latch req_stop_sleeping, and the loop has dropped it
//   for the teardown callbacks by then, so it gets in. It is joined with no timeout of its own:
//   the wake is proven served by the join returning.
// - is_sleeping() inside cb(false) also takes mutex_tasks. If the loop ever held it across the
//   reload callbacks that call blocks forever, the child never exits and the fixture reports
//   HANG with stage 4, the marker written immediately before the call.
// A failed check still joins the wake before returning, so no path leaves a thread behind; the
// join is bounded by the fixture killing the child, not by the wake's own timeout.
static int kv_body_sleeping_held_through_reload(int stage_fd) {
    server_queue queue;

    std::atomic<int> n_teardown{0};
    std::atomic<int> n_reload{0};
    std::atomic<int> n_idle{0};

    std::atomic<bool> gate_teardown{false};
    std::atomic<bool> gate_reload{false};
    std::atomic<bool> sleeping_in_reload{false};

    queue.on_new_task([](server_task &&, bool) { return true; });
    queue.on_update_slots([] {});

    // the only callback on the not-sleeping path, so it is the positive signal that the loop is
    // alive and choosing not to sleep, rather than merely not having been observed yet
    queue.on_idle([&] { n_idle.fetch_add(1); });

    queue.on_sleeping_state([&](bool entering) {
        if (entering) {
            n_teardown.fetch_add(1);
            while (gate_teardown.load()) { std::this_thread::yield(); }
            return;
        }

        // written before the call so a hang here names this stage, see the bound above
        kv_fork_stage(stage_fd, 4);
        sleeping_in_reload.store(queue.is_sleeping());
        n_reload.fetch_add(1);
        while (gate_reload.load()) { std::this_thread::yield(); }
    });

    // hold the server awake before the loop starts, so it cannot race into sleep first
    queue.wait_until_no_sleep();

    // start_loop() blocks its caller, so the loop runs here and joining it proves it exited
    std::thread loop_thread([&] { queue.start_loop(0); });

    kv_fork_stage(stage_fd, 1);

    // arm both gates before releasing: while n_inflight > 0 the loop cannot reach either
    // callback, so arming now cannot let a callback slip past its gate
    gate_teardown.store(true);
    gate_reload.store(true);

    // idle_sleep_ms is 0, so the n_inflight check is the only thing keeping the loop awake
    const bool stayed_awake = kv_wait_for([&] { return n_idle.load() > 0; }, 5000);
    const bool slept_early  = n_teardown.load() != 0;

    kv_fork_stage(stage_fd, 2);

    if (!stayed_awake || slept_early) {
        gate_teardown.store(false);
        gate_reload.store(false);
        queue.terminate();
        loop_thread.join();
        return 1;
    }

    queue.release_inflight();

    if (!kv_wait_for([&] { return n_teardown.load() > 0; }, 5000)) {
        gate_teardown.store(false);
        gate_reload.store(false);
        queue.terminate();
        loop_thread.join();
        return 2;
    }

    kv_fork_stage(stage_fd, 3);

    // latch the wake before opening the teardown gate: when cb(true) returns the loop waits on
    // req_stop_sleeping, so a wake raised later is a race against that wait rather than a given
    std::thread waker([&] { queue.wait_until_no_sleep(); });

    gate_teardown.store(false);

    if (!kv_wait_for([&] { return n_reload.load() > 0; }, 5000)) {
        gate_reload.store(false);
        queue.terminate();
        loop_thread.join();
        // exiting without clearing sleeping leaves the wake waiting out its own bound, so this
        // path reports as a hang naming stage 3 under the fixture kill rather than as check 3.
        // Joining anyway keeps the thread from being destroyed while joinable
        waker.join();
        return 3;
    }

    // terminate before opening the gate: the loop is gated inside cb(false) with the lock
    // dropped, so this does not disturb the window, and running == false makes it exit at the
    // next process_new_tasks() instead of re-entering should_sleep(). Leaving it to run would
    // race the wake for n_inflight, which release_inflight() already dropped to zero
    queue.terminate();

    // is_sleeping() inside cb(false) took mutex_tasks, which only returns if the loop dropped it
    // for the reload; sleeping is still true here, it is cleared after the last callback
    kv_fork_stage(stage_fd, 5);
    gate_reload.store(false);

    // the join is the assertion: it returns only once the wake was served and the reload finished
    waker.join();
    loop_thread.join();

    queue.terminate(); // the constructor installed global command handlers on this queue

    return sleeping_in_reload.load() ? 0 : 4;
}

static void test_kv_sleeping_held_through_reload(testing & t) {
    kv_fork_check(t, "sleeping_held_through_reload", {
            "the loop slept while a request held the server awake, or never reached the awake path",
            "the loop did not enter sleep once release_inflight() cleared the request",
            "the reload callback never ran",
            "sleeping was already false inside the reload callback"},
            kv_body_sleeping_held_through_reload, KV_FORK_TIMEOUT_MS);
}

static void test_kv_dropped_handoff_reports(testing & t) {
    kv_fork_check(t, "dropped_handoff_reports", {
            "queue_handoff refused before the cancel landed",
            "queue_handoff refused the batch handoff",
            "handoff_done did not fire once for the running handoff and once for the drop",
            "the first handoff never started, so nothing was running when the cancel landed"},
            kv_body_dropped_handoff_reports, KV_FORK_TIMEOUT_MS);
}

static void test_kv_resize_callback_sees_claim_lifetime(testing & t) {
    kv_fork_check(t, "resize_callback_sees_claim_lifetime", {
            "queue_handoff refused, no handoff to hold the claim",
            "the handoff never started, so nothing held the claim when the resize arrived",
            "the callback did not see the claim held while the handoff body was running",
            "handoff_done never ran after the handoff body finished",
            "the callback still saw the claim held after the handoff body had returned"},
            kv_body_resize_callback_sees_claim_lifetime, KV_FORK_TIMEOUT_MS);
}

static void test_kv_handoff_pickup_latency(testing & t) {
    kv_fork_check(t, "handoff_pickup_latency", {
            "queue_handoff refused the handoff",
            "the writer never entered the handoff body within the 5000 ms wait",
            "the writer entered the handoff body more than 200 ms after queue_handoff",
            "the writer entered the handoff body 900 ms or more after queue_handoff, it ran its 1 s wait out"},
            kv_body_handoff_pickup_latency, KV_FORK_TIMEOUT_MS);
}

// Forward guard: drives real 4-thread contention over one shared pool and records the peak
// number of threads genuinely holding the slot at once, across the whole hold period from the
// grant to the release. It pins single-holder behavior, it does NOT prove the allocation is
// correctly paired: next_ticket() is already an __atomic_fetch_add, so ticket uniqueness never
// depended on the mutex, what the lock_guard adds is that allocating a ticket and appending it
// happen as one pair, and a contention test cannot tell a correctly paired allocation from one
// that merely looks correct. The double-hold race is narrow, so "would reliably go red if the
// mutex were removed" is not a claim this test can support; what it does support is that under
// sustained contention the pool never double-holds, so a regression that made double grants
// common would be caught.
//
// One pool is shared by every thread, and that is the point. lock_fd[] is opened once per slot
// and handed to all of them, and flock() excludes across processes only: two threads flocking
// the same fd do not exclude each other. A pool per thread, the shape test_kv_permit_fairness
// uses, would let flock do the excluding and leave the mutex unexercised.
//
// Documented gap: a ticket record misaligned in the tickets file is not covered. Provoking it
// needs compact_locked() to run, and compact_locked() is also what repairs it, so forcing the
// condition means disabling the healer. A file_size % 32 check would only observe whichever
// side of a compaction the test happened to land on, so the invariant is left uncovered rather
// than asserted.

// Detector helper: records that `now` threads were inside the hold window at once, raising
// max_holders to the peak. Shared with the self-test below so that test drives the real
// detector instead of a copy of it.
static void kv_permit_note_holders(std::atomic<int> & max_holders, int now) {
    int prev = max_holders.load();
    while (now > prev && !max_holders.compare_exchange_weak(prev, now)) {}
}

static int kv_body_permit_thread_exclusivity(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-permit-exclusive-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    constexpr int n_threads   = 4;
    // Liveness floor, not a throughput target: it asserts only that real acquisitions
    // exercised the contention window, so the max_holders verdict below is a verdict about
    // the run rather than a vacuous pass over a pool that granted almost nothing. Derived
    // from the test's shape, not from a measured rate: 4 threads share one permit, so every
    // completed cycle is contended, and one cycle per thread would show almost nothing.
    // n_threads * 4 demands repeated cycling with margin over that. The detector's power
    // argument lives in the self-test below, so the floor stays at the smallest number that
    // rules out a near-dead pool, and adds no runtime: the threads run the full window anyway
    constexpr int n_floor     = n_threads * 4;
    constexpr int backstop_ms = 3000;

    server_kv_permit_pool pool(dir.string(), {}, false, 1);

    // do_acquire() returns true without touching anything when the pool failed to initialize,
    // and there is no accessor for that state. Without this check a dead pool would report as
    // two holders and point at code that is fine
    const fs::path coord = dir / ".kv-permits";
    if (!fs::exists(coord / "table")) {
        fs::remove_all(dir);
        return 1;
    }

    std::atomic<int>    holders{0};
    std::atomic<int>    max_holders{0};
    std::atomic<uint64_t> n_ok{0};

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(backstop_ms);

    std::vector<std::thread> threads;
    for (int i = 0; i < n_threads; i++) {
        threads.emplace_back([&] {
            while (std::chrono::steady_clock::now() < deadline) {
                if (!pool.try_acquire(0)) {
                    continue;
                }
                // count across the real hold period, from the grant to the release: two threads
                // that both got a grant are always both inside this window, so a recorded 2 is a
                // genuine double hold. The decrement is before the release, so a correct pool
                // never overlaps its own handover: the next grant only happens once this thread
                // is already out of the window
                const int now = holders.fetch_add(1) + 1;
                kv_permit_note_holders(max_holders, now);
                n_ok.fetch_add(1);
                holders.fetch_sub(1);
                pool.release(0);
            }
        });
    }

    // written before the joins so a thread that never returns names this stage
    kv_fork_stage(stage_fd, 1);

    for (auto & th : threads) {
        th.join();
    }

    // two independent proofs that the pool was live and the threads really contended.
    // n_deferred() counts only do_acquire() returning false, which never happens when the pool
    // failed to initialize, and append_ticket_locked() is the only creator of the tickets file
    // and sits past that same gate
    uint64_t n_tickets = 0;
    for (const auto & e : fs::directory_iterator(coord)) {
        if (e.path().extension() != ".tickets") {
            continue;
        }
        std::error_code ec;
        const auto sz = fs::file_size(e.path(), ec);
        if (!ec && sz > 0) {
            n_tickets++;
        }
    }

    if (pool.n_deferred() == 0 || n_tickets == 0) {
        fs::remove_all(dir);
        return 2;
    }

    if (n_ok.load() < (uint64_t) n_floor) {
        fs::remove_all(dir);
        return 3;
    }

    if (max_holders.load() > 1) {
        fs::remove_all(dir);
        return 4;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_permit_thread_exclusivity(testing & t) {
    kv_fork_check(t, "permit_thread_exclusivity", {
            "the pool did not initialize, the coordination table is missing",
            "the pool never reached the append path, or no thread ever lost the race",
            "fewer successful acquires than the liveness floor, the contention window was not exercised by real acquisitions",
            "more than one thread held the permit at the same time"},
            kv_body_permit_thread_exclusivity, KV_FORK_TIMEOUT_MS);
}

// Self-validation of the detector, not coverage of the permit code. The exclusivity test above
// passes when max_holders stays at 1, which only means something if the detector can report 2
// at all: a no-op note, an uninitialized atomic, or a comparison that never runs would all leave
// it permanently green. This drives the same kv_permit_note_holders() with a forced overlap and
// requires it to see it.
//
// What it does NOT cover: the wiring around the helper in the real test. That test's own
// fetch_add()/fetch_sub() pair is not exercised here, only the recording.
static int kv_body_permit_overlap_detector_selftest(int stage_fd) {
    (void) stage_fd;

    std::atomic<int> holders{0};
    std::atomic<int> max_holders{0};
    std::atomic<bool> a_in{false};
    std::atomic<bool> b_in{false};
    std::atomic<int> n_a{0};
    std::atomic<int> n_b{0};

    // neither thread may leave the window before the other has entered, so the two fetch_add()
    // calls always overlap and the recorded pair is {1, 2} regardless of which thread the
    // scheduler runs first. Without the second handshake one thread could finish before the
    // other started, and the detector would correctly report 1
    std::thread a([&] {
        n_a.store(holders.fetch_add(1) + 1);
        a_in.store(true);
        while (!b_in.load()) { std::this_thread::yield(); }
        kv_permit_note_holders(max_holders, n_a.load());
        holders.fetch_sub(1);
    });

    std::thread b([&] {
        n_b.store(holders.fetch_add(1) + 1);
        b_in.store(true);
        while (!a_in.load()) { std::this_thread::yield(); }
        kv_permit_note_holders(max_holders, n_b.load());
        holders.fetch_sub(1);
    });

    a.join();
    b.join();

    return max_holders.load() == 2 ? 0 : 1;
}

static void test_kv_permit_overlap_detector_selftest(testing & t) {
    kv_fork_check(t, "permit_overlap_detector_selftest", {
            "the detector did not record two overlapping holders"},
            kv_body_permit_overlap_detector_selftest, KV_FORK_TIMEOUT_MS);
}

//
// Red-first regression, DEFECT 2: a stale index size makes a failed load unlink a valid file
//
// remove() unlinks dir / it->name with no identity check, and make_name() hashes the prompt only,
// so two instances over one directory can leave an index entry whose size no longer matches the
// file under that name:
//
//   1. a saves a small state and flushes it, the file lands under the name N
//   2. b is constructed, its ctor refresh() indexes N at the small size
//   3. a saves a larger state for the same prompt tokens: the dedup gate in write_job_to_disk()
//      fails on e.size == job.size_file, so the new state is written to N.tmp and renamed over N
//   4. b loads that prompt. find() hits on the RAM tokens, so the refresh at the top of load() is
//      skipped, and read() copies the stale it->size into cur.size before read_header() computes
//      the size the new header implies. The two differ and read_header() throws "invalid header"
//   5. the generic catch in read() calls remove(it), which unlinks the fresh valid file
//
// The checks below do not depend on how the defect is fixed. They only require that a load which
// could not use a file leaves that file in place, and that a third instance can still read it.
// The return value of load() is deliberately not asserted: dropping the unlink and refreshing the
// index before retrying are both valid fixes and they disagree on what load() should return.
//
static int kv_body_disk_stale_unlink_removes_valid_file(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-disk-stale-unlink-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    // every state below carries the same token count and differs only in "last", so all of them
    // map to the one file name and the prefix removal in write_job_to_disk() never fires
    const size_t n_tok = 64;

    struct entry_snap {
        std::string name;
        size_t      size = 0;
    };

    const auto snapshot = [](const server_prompt_cache_disk & d) {
        std::vector<entry_snap> res;
        for (const auto & e : d.get_entries()) {
            res.push_back(entry_snap{ e.name, e.size });
        }
        return res;
    };

    const auto count_files = [&dir] () {
        size_t n = 0;
        for (const auto & de : fs::directory_iterator(dir)) {
            if (de.path().extension() == ".cache") {
                n++;
            }
        }
        return n;
    };

    kv_fork_stage(stage_fd, 1);

    server_prompt_cache_disk disk_a(make_disk_params(dir, "0123456789abcdef", 0));

    // a's writer runs on its own thread, so every mutation is flushed before the next instance
    // reads the directory
    if (!disk_a.save(make_cache_state(n_tok, 1, 1000))) {
        fs::remove_all(dir);
        return 1;
    }
    disk_a.flush();

    kv_fork_stage(stage_fd, 2);

    // b indexes the file while it is still the small one
    server_prompt_cache_disk disk_b(make_disk_params(dir, "0123456789abcdef", 0));

    kv_fork_stage(stage_fd, 3);

    // a replaces the same name with a larger state for the same tokens
    if (!disk_a.save(make_cache_state(n_tok, 1, 40000))) {
        fs::remove_all(dir);
        return 2;
    }
    disk_a.flush();

    const std::vector<entry_snap> snap_a = snapshot(disk_a);
    const std::vector<entry_snap> snap_b = snapshot(disk_b);

    if (snap_a.size() != (size_t) 1 || snap_b.size() != (size_t) 1) {
        fs::remove_all(dir);
        return 3;
    }

    std::error_code ec;
    const size_t real = fs::file_size(dir / snap_b[0].name, ec);
    if (ec) {
        fs::remove_all(dir);
        return 4;
    }

    // the precondition of the defect: b's index disagrees with the file, a's does not
    if (snap_a[0].name != snap_b[0].name || snap_a[0].size != real || snap_b[0].size == real) {
        fs::remove_all(dir);
        return 5;
    }

    const std::string name  = snap_b[0].name;
    const size_t      stale = snap_b[0].size;

    kv_fork_stage(stage_fd, 6);

    // the load hits the index, skips the refresh and reads the file with the stale size
    const auto state = make_cache_state(n_tok, 1, 40000);
    server_prompt_cache_state loaded;
    const bool hit = disk_b.load(state.prompt.tokens, 0, 100000, loaded);

    fprintf(stderr, "[kv_disk_stale_unlink] name = %s, b indexed %llu bytes, file is %llu bytes, "
            "load = %d, cache files left = %zu\n", name.c_str(),
            (unsigned long long) stale, (unsigned long long) real, (int) hit, count_files());

    // a load that could not use the file must not delete it
    if (!fs::exists(dir / name)) {
        fs::remove_all(dir);
        return 6;
    }

    if (count_files() != (size_t) 1) {
        fs::remove_all(dir);
        return 7;
    }

    // and a third instance must still restore from it: this is what a running server loses when
    // the file is gone
    server_prompt_cache_disk disk_c(make_disk_params(dir, "0123456789abcdef", 0));

    if (disk_c.get_entries().size() != (size_t) 1) {
        fs::remove_all(dir);
        return 8;
    }

    server_prompt_cache_state loaded_c;
    if (!disk_c.load(state.prompt.tokens, 0, 100000, loaded_c)) {
        fs::remove_all(dir);
        return 9;
    }

    if (loaded_c.prompt.tokens.get_common_prefix(state.prompt.tokens) != n_tok
            || !loaded_c.data.main || loaded_c.data.main->size() != (size_t) 40000) {
        fs::remove_all(dir);
        return 10;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_disk_stale_unlink_removes_valid_file(testing & t) {
    kv_fork_check(t, "disk_stale_unlink_removes_valid_file", {
            "the small state was not saved",
            "the larger state was not saved",
            "the two instances did not both index exactly one entry",
            "the cache file could not be sized",
            "the stale index precondition did not hold, b and the file agree",
            "the failed load deleted the valid cache file",
            "the directory no longer holds exactly one cache file",
            "a fresh instance did not see the surviving file",
            "a fresh instance could not load the surviving file",
            "the state a fresh instance loaded is not the one that was saved"},
            kv_body_disk_stale_unlink_removes_valid_file, KV_FORK_TIMEOUT_MS);
}

//
// Red-first regression, DEFECT 3: the dedup gate decides from the index, not from the file
//
// The gate in write_job_to_disk() skips a write when the index holds an entry of the same name and
// the same size whose fingerprints match the job, and refresh() copies those fingerprints from the
// previous scan on a name and size match without reading the file. A second replica that commits
// different content under the same name and the same size is then invisible to the first one:
//
//   1. a saves the state A for a prompt and flushes it, the file lands under the name N holding A
//   2. b, a second instance over the same directory, indexes N while it holds A and then saves the
//      state B: the same tokens, so the same name, and the same payload size, so the same file
//      size, only the bytes of the main section differ. b's gate compares against the crc_main of
//      A, which differs, so B is written and N now holds B
//   3. a saves A again. The writer refreshes the index before the gate, refresh() finds the entry
//      of N by name and size and inherits the fingerprints of A without reading the file, and the
//      gate matches on every field it compares, so the write is skipped and N keeps holding B
//
// The checks read the file itself and never go through load(): what the gate decides must not
// depend on how a reader interprets the file, and the read path is not part of this defect. The
// write counters are reported but not asserted, a correct fix may take any route as long as the
// file ends up holding the state the caller saved last.
//
static int kv_body_disk_dedup_gate_ignores_replaced_file(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-disk-dedup-replace-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string compat   = "0123456789abcdef";
    const size_t      n_tok     = 64;
    const size_t      size_main = 1000;

    // the two states differ only in the bytes of the main section: the same tokens map to the one
    // file name and the one payload size maps to the one file size
    const auto make_state = [n_tok, size_main] (uint8_t fill) {
        auto res = make_cache_state(n_tok, 1, size_main);
        res.data.main = std::make_shared<common_state_data>(size_main, fill);
        return res;
    };

    struct sections {
        server_cache_disk_header header;
        std::vector<uint8_t>     tokens;
        std::vector<uint8_t>     main;
        std::vector<uint8_t>     drft;
        bool                     ok = false;
    };

    // reads the file the way the writer laid it out: header, tokens, state, draft state
    const auto read_sections = [&dir] (const std::string & name) {
        sections res;

        std::ifstream in(dir / name, std::ios::binary);
        if (!in.is_open()) {
            return res;
        }

        in.read((char *) &res.header, sizeof(res.header));
        if (!in || res.header.magic != server_cache_disk_header().magic
                || res.header.version != server_cache_disk_header().version) {
            return res;
        }

        const auto take = [&in] (std::vector<uint8_t> & dst, uint64_t size) {
            dst.assign((size_t) size, 0);
            in.read((char *) dst.data(), dst.size());
        };

        take(res.tokens, res.header.size_tokens);
        take(res.main,   res.header.size_main);
        take(res.drft,   res.header.size_drft);
        res.ok = (bool) in;

        return res;
    };

    // crc-32 over one section, the value the writer stores in the header
    const auto crc32 = [] (const void * data, size_t len) {
        const uint8_t * p   = (const uint8_t *) data;
        uint32_t        crc = 0xffffffffu;

        for (size_t i = 0; i < len; i++) {
            crc ^= p[i];
            for (int bit = 0; bit < 8; bit++) {
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
            }
        }

        return ~crc;
    };

    const auto count_files = [&dir] () {
        size_t n = 0;
        for (const auto & de : fs::directory_iterator(dir)) {
            if (de.path().extension() == ".cache") {
                n++;
            }
        }
        return n;
    };

    // the helper is checked against the published value first, so a crc mismatch below cannot be
    // blamed on the helper
    if (crc32("123456789", 9) != 0xcbf43926u) {
        fs::remove_all(dir);
        return 1;
    }

    kv_fork_stage(stage_fd, 1);

    server_prompt_cache_disk disk_a(make_disk_params(dir, compat, 0));

    auto state_a = make_state(1);

    if (!disk_a.save(state_a)) {
        fs::remove_all(dir);
        return 2;
    }
    disk_a.flush();

    if (count_files() != (size_t) 1 || disk_a.get_entries().size() != (size_t) 1) {
        fs::remove_all(dir);
        return 3;
    }

    const std::string name = disk_a.get_entries().front().name;
    const sections    sec_a = read_sections(name);

    std::error_code ec;
    const size_t    size_a = fs::file_size(dir / name, ec);

    const std::vector<uint8_t> payload_a(state_a.data.main->begin(), state_a.data.main->end());

    if (ec || size_a == 0 || !sec_a.ok || sec_a.main != payload_a) {
        fs::remove_all(dir);
        return 3;
    }

    kv_fork_stage(stage_fd, 2);

    // b indexes the file while it holds A, then commits B under the same name and the same size
    server_prompt_cache_disk disk_b(make_disk_params(dir, compat, 0));

    auto state_b = make_state(0xa5);

    if (!disk_b.save(state_b)) {
        fs::remove_all(dir);
        return 4;
    }
    disk_b.flush();

    if (count_files() != (size_t) 1 || disk_b.get_entries().size() != (size_t) 1
            || disk_b.get_entries().front().name != name) {
        fs::remove_all(dir);
        return 5;
    }

    const size_t size_b = fs::file_size(dir / name, ec);

    if (ec || size_b != size_a) {
        fs::remove_all(dir);
        return 5;
    }

    const sections sec_b = read_sections(name);

    if (!sec_b.ok) {
        fs::remove_all(dir);
        return 6;
    }

    const std::vector<uint8_t> payload_b(state_b.data.main->begin(), state_b.data.main->end());

    // the replacement differs from A only in the main section, everything the tokens and the
    // checkpoints hash to is the same
    if (sec_b.tokens != sec_a.tokens || sec_b.header.size_tokens != sec_a.header.size_tokens
            || sec_b.header.crc_tokens != sec_a.header.crc_tokens
            || sec_b.header.crc_checkpoints != sec_a.header.crc_checkpoints
            || sec_b.main == payload_a) {
        fs::remove_all(dir);
        return 7;
    }

    if (sec_b.main != payload_b) {
        fs::remove_all(dir);
        return 8;
    }

    // the header of the replacement is self consistent, scanning it cannot fail on a crc
    if (crc32(sec_b.tokens.data(), sec_b.tokens.size()) != sec_b.header.crc_tokens
            || crc32(sec_b.main.data(), sec_b.main.size()) != sec_b.header.crc_main
            || crc32(sec_b.drft.data(), sec_b.drft.size()) != sec_b.header.crc_drft) {
        fs::remove_all(dir);
        return 9;
    }

    kv_fork_stage(stage_fd, 3);

    // a saves the state it already has, the gate decides from the index and not from the file
    if (!disk_a.save(state_a)) {
        fs::remove_all(dir);
        return 10;
    }
    disk_a.flush();

    const sections sec_c = read_sections(name);

    fprintf(stderr, "[kv_disk_dedup_gate] name = %s, saves = %llu, dedup = %llu, file holds a = %d\n",
            name.c_str(), (unsigned long long) disk_a.get_stats().n_saves,
            (unsigned long long) disk_a.get_stats().n_writes_dedup,
            (int) (sec_c.ok && sec_c.main == payload_a));

    // the file must hold the state the caller saved last
    if (!sec_c.ok || sec_c.main != payload_a) {
        fs::remove_all(dir);
        return 11;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_disk_dedup_gate_ignores_replaced_file(testing & t) {
    kv_fork_check(t, "disk_dedup_gate_ignores_replaced_file", {
            "the crc helper does not match the published value",
            "the state a saved was not accepted",
            "the first save did not leave one readable file holding the state a saved",
            "the state b saved was not accepted",
            "the replacement did not land under the same name and the same size",
            "the replacement file could not be read back",
            "the replacement differs from the original outside the main section",
            "the replacement file does not hold the state b saved",
            "the header of the replacement does not match the bytes in the file",
            "the re-save was dropped before it reached the writer",
            "the re-saved state was deduplicated away, the file still holds the replaced content"},
            kv_body_disk_dedup_gate_ignores_replaced_file, KV_FORK_TIMEOUT_MS);
}

//
// Red-first regression, C2-1: a suspect entry must not reclaim a valid replacement of the same
// name and the same size
//
// A read that cannot validate a file marks the entry suspect instead of unlinking it, and the
// janitor reclaims a suspect file. Two things in the current code keep a valid replacement of the
// one name from being taken with it. refresh() matches a known entry by name and by physical
// identity, and a replacement is committed by a rename of a tmp file, so it is a different
// instance at the same size: it does not match the suspect entry, it falls through to
// read_header() and is indexed fresh with the flag clear. remove() re-checks that identity against
// the file on disk before it unlinks and returns kept when they differ, so a suspect entry whose
// file was replaced leaves the file alone and only loses its index entry. Commit a5368443e4 is
// where this guarantee landed, the mechanism named there is not the one the code runs now.
//
//   1. a saves a state and flushes it, the file lands under the name N
//   2. one byte of N's main section is flipped in place, the size of the file does not change, so
//      the size a holds for N is still the identity of the file under that name
//   3. a loads that prompt: find() offers N out of the index, read() reads the header and the
//      tokens and fails the crc of the main section, so read() marks N suspect and unlinks nothing
//   4. b, a second instance over the same directory, indexes N while it is corrupt and saves the
//      same prompt with different main bytes. The crc_main differs, so the dedup gate does not
//      match and b writes: N now holds a valid file of the one size
//   5. a saves an unrelated prompt and flushes it. The writer refreshes the index at the start of
//      the batch and then runs janitor(false), the suspect pass, before the rename. That pass
//      selects every suspect entry whatever limit_size is and independently of evict
//   6. the file of N must still be there, still holding what b committed, and a must still load it
//
// Nothing below depends on how the guarantee is kept. Rereading a suspect entry in refresh(),
// clearing the flag on a read that validates the file, or proving the file bad before the suspect
// pass reclaims it, all satisfy it.
//
static int kv_body_disk_suspect_keeps_valid_replacement(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-disk-suspect-replacement-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string compat    = "0123456789abcdef";
    const size_t      n_tok     = 64;
    const size_t      size_main = 1000;

    // the same tokens map to the one file name and the one payload size maps to the one file size,
    // only the bytes of the main section differ between the two states
    const auto make_state = [n_tok, size_main] (uint8_t fill) {
        auto res = make_cache_state(n_tok, 1, size_main);
        res.data.main = std::make_shared<common_state_data>(size_main, fill);
        return res;
    };

    struct sections {
        server_cache_disk_header header;
        std::vector<uint8_t>     tokens;
        std::vector<uint8_t>     main;
        std::vector<uint8_t>     drft;
        bool                     ok = false;
    };

    // reads the file the way the writer laid it out: header, tokens, state, draft state
    const auto read_sections = [&dir] (const std::string & name) {
        sections res;

        std::ifstream in(dir / name, std::ios::binary);
        if (!in.is_open()) {
            return res;
        }

        in.read((char *) &res.header, sizeof(res.header));
        if (!in || res.header.magic != server_cache_disk_header().magic
                || res.header.version != server_cache_disk_header().version) {
            return res;
        }

        const auto take = [&in] (std::vector<uint8_t> & dst, uint64_t size) {
            dst.assign((size_t) size, 0);
            in.read((char *) dst.data(), dst.size());
        };

        take(res.tokens, res.header.size_tokens);
        take(res.main,   res.header.size_main);
        take(res.drft,   res.header.size_drft);
        res.ok = (bool) in;

        return res;
    };

    const auto count_files = [&dir] () {
        size_t n = 0;
        for (const auto & de : fs::directory_iterator(dir)) {
            if (de.path().extension() == ".cache") {
                n++;
            }
        }
        return n;
    };

    kv_fork_stage(stage_fd, 1);

    server_prompt_cache_disk disk_a(make_disk_params(dir, compat, 0));

    // a's writer runs on its own thread, so every mutation is flushed before the next instance
    // reads the directory
    auto state_a = make_state(1);

    if (!disk_a.save(state_a)) {
        fs::remove_all(dir);
        return 1;
    }
    disk_a.flush();

    if (disk_a.get_entries().size() != (size_t) 1) {
        fs::remove_all(dir);
        return 1;
    }

    const std::string name = disk_a.get_entries().front().name;

    std::error_code ec;
    const size_t    size_a = fs::file_size(dir / name, ec);
    const sections  sec_a  = read_sections(name);

    if (ec || size_a == 0 || !sec_a.ok || sec_a.header.size_main != size_main) {
        fs::remove_all(dir);
        return 1;
    }

    kv_fork_stage(stage_fd, 2);

    // the byte sits inside the main section, at an offset the header of the file itself gives
    const size_t off_main = sizeof(server_cache_disk_header) + sec_a.header.size_tokens + 64;

    if (sizeof(server_cache_disk_header) + sec_a.header.size_tokens + size_main > size_a) {
        fs::remove_all(dir);
        return 2;
    }

    flip_byte(dir / name, off_main);

    std::error_code ec_flip;
    if (fs::file_size(dir / name, ec_flip) != size_a) {
        fs::remove_all(dir);
        return 2;
    }

    kv_fork_stage(stage_fd, 3);

    // a reads the file its own index holds and cannot use it
    server_prompt_cache_state loaded;
    const bool hit = disk_a.load(state_a.prompt.tokens, 0, 100000, loaded);

    bool indexed = false;
    bool suspect = false;

    for (const auto & e : disk_a.get_entries()) {
        if (e.name == name) {
            indexed = true;
            suspect = e.suspect;
        }
    }

    const auto stats_a = disk_a.get_stats();

    fprintf(stderr, "[kv_disk_suspect_replacement] name = %s, size = %llu, load = %d, indexed = %d, "
            "suspect = %d, crc errors = %llu\n", name.c_str(), (unsigned long long) size_a, (int) hit,
            (int) indexed, (int) suspect, (unsigned long long) stats_a.n_crc_errors);

    // the precondition of the whole scenario, and the one a silent no-op would hide: a really did
    // read the file, really did fail a crc on it and really did mark the entry suspect. Without
    // this the janitor selects nothing and the test would pass on either state for the wrong reason
    if (hit || !indexed || !suspect || stats_a.n_crc_errors < 1) {
        fs::remove_all(dir);
        return 3;
    }

    kv_fork_stage(stage_fd, 4);

    // b indexes the corrupt file, then commits a valid one under the same name and the same size
    server_prompt_cache_disk disk_b(make_disk_params(dir, compat, 0));

    if (disk_b.get_entries().size() != (size_t) 1 || disk_b.get_entries().front().name != name) {
        fs::remove_all(dir);
        return 4;
    }

    auto state_b = make_state(0xa5);

    if (!disk_b.save(state_b)) {
        fs::remove_all(dir);
        return 4;
    }
    disk_b.flush();

    // b reads its own replacement back. A load that succeeds proves the header and every crc in
    // the file agree with the bytes in it, so the file is valid and not merely different
    server_prompt_cache_state loaded_b;
    const bool hit_b = disk_b.load(state_b.prompt.tokens, 0, 100000, loaded_b);

    const std::vector<uint8_t> payload_b(state_b.data.main->begin(), state_b.data.main->end());
    const sections             sec_b   = read_sections(name);

    std::error_code ec_b;
    const size_t    size_b = fs::file_size(dir / name, ec_b);

    if (!hit_b) {
        fs::remove_all(dir);
        return 5;
    }

    // the replacement has to be real: the one name, the one size, valid content of its own. The
    // janitor reclaiming any other file would be correct, so this is not an optional check
    if (ec_b || size_b != size_a || !sec_b.ok || sec_b.main != payload_b
            || loaded_b.prompt.tokens.get_common_prefix(state_b.prompt.tokens) != n_tok) {
        fs::remove_all(dir);
        return 5;
    }

    kv_fork_stage(stage_fd, 6);

    // a saves a prompt of its own, the janitor is private and the write path is the only way to
    // reach it. The token count is the one every state here carries, so the prefix removal inside
    // the write path never fires and this save cannot take N with it
    auto state_c = make_cache_state(n_tok, 7, size_main);

    if (!disk_a.save(state_c)) {
        fs::remove_all(dir);
        return 6;
    }
    disk_a.flush();

    const bool still = fs::exists(dir / name);

    fprintf(stderr, "[kv_disk_suspect_replacement] after the janitor: cache files = %zu, "
            "a entries = %zu, N still there = %d\n", count_files(), disk_a.get_entries().size(), (int) still);

    // the guarantee: the valid replacement b committed is still on disk
    if (!still) {
        fs::remove_all(dir);
        return 7;
    }

    const sections sec_c = read_sections(name);

    std::error_code ec_c;
    const size_t    size_c = fs::file_size(dir / name, ec_c);

    // and it is untouched: the one size and the content b committed, not a rewritten file
    if (ec_c || size_c != size_a || !sec_c.ok || sec_c.main != payload_b) {
        fs::remove_all(dir);
        return 8;
    }

    // a can still restore from it, this is what a running server loses when the janitor takes it
    server_prompt_cache_state loaded_a;
    if (!disk_a.load(state_b.prompt.tokens, 0, 100000, loaded_a)) {
        fs::remove_all(dir);
        return 9;
    }

    if (loaded_a.prompt.tokens.get_common_prefix(state_b.prompt.tokens) != n_tok
            || !loaded_a.data.main || loaded_a.data.main->size() != size_main
            || !(*loaded_a.data.main == *state_b.data.main)) {
        fs::remove_all(dir);
        return 9;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_disk_suspect_keeps_valid_replacement(testing & t) {
    kv_fork_check(t, "disk_suspect_keeps_valid_replacement", {
            "the state a saved was not accepted or did not leave one readable file",
            "the byte could not be flipped inside the main section without changing the size",
            "a did not mark the file suspect, the scenario never started",
            "the state b saved was not accepted",
            "b could not read its own replacement back, or it is not the valid file of the one size",
            "a's save of the unrelated prompt was dropped before it reached the writer",
            "a's janitor deleted the valid replacement b committed",
            "the file that survived is not the replacement b committed",
            "a could not restore the prompt b committed from the file that is still there"},
            kv_body_disk_suspect_keeps_valid_replacement, KV_FORK_TIMEOUT_MS);
}

//
// The other half of the quarantine: a suspect file with no replacement must be reclaimed
//
// The read path unlinks nothing, a read that cannot validate a file only marks the entry suspect.
// That is sound only if something eventually takes the file, or every corrupt file leaks for the
// lifetime of the directory, which is the failure a long running replica hits without ever
// deleting a cache by hand. kv_disk_suspect_keeps_valid_replacement proves the opposite
// direction, that a valid replacement survives. It cannot prove reclamation: there the replacement
// has a different inode, so remove() compares identities and returns kept, the unlink path is
// never taken. Here there is no replacement at all, so the janitor is the only thing that can
// remove the file and the file must go.
//
// The corruption is made with flip_byte(), never with resize_file(). That is the one detail the
// whole test rests on. A size change makes the physical identity of the file differ from the one
// the index holds, remove() then fails its identity check and returns kept, and the file survives
// for a reason that has nothing to do with reclamation. flip_byte() leaves the size and the inode
// alone, so the identity still matches and remove() reaches the unlink.
//
//   1. a saves one state and flushes it, the file lands under the name N, the only file in the dir
//   2. one byte of N's main section is flipped in place, the size of the file does not change, so
//      the identity a holds for N is still the identity of the file on disk
//   3. a loads that prompt: find() offers N out of the index, read() gets past the identity check
//      and the header, fails the crc of the main section, marks N suspect and unlinks nothing
//   4. a saves a different prompt and flushes it. The janitor is private and its only callers are
//      inside write_job_to_disk(), so a save plus flush is the only way to reach it. The token
//      count is the one every state here carries, so the prefix removal inside the write path
//      cannot fire on N, and the rename lands under another name, so no file is recreated where N
//      was. The suspect pass is the only thing that can take N
//   5. N must be gone from the disk and from the index, and the file a just saved must still be
//      there: the janitor takes the suspect file, not the directory
//
static int kv_body_disk_suspect_reclaims_without_replacement(int stage_fd) {
    namespace fs = std::filesystem;

    // its own directory: the shared one of test_server_prompt_cache_disk holds live files of other
    // blocks, a count over it would not isolate what this scenario removes
    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-disk-suspect-reclaim-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string compat    = "0123456789abcdef";
    const size_t      n_tok     = 64;
    const size_t      size_main = 1000;

    const auto read_header_of = [&dir] (const std::string & name) {
        server_cache_disk_header header{};
        bool                     ok = false;

        std::ifstream in(dir / name, std::ios::binary);
        if (in.is_open()) {
            in.read((char *) &header, sizeof(header));
            ok = (bool) in && header.magic == server_cache_disk_header().magic
                    && header.version == server_cache_disk_header().version;
        }

        return std::make_pair(ok, header);
    };

    const auto count_files = [&dir] () {
        size_t n = 0;
        for (const auto & de : fs::directory_iterator(dir)) {
            if (de.path().extension() == ".cache") {
                n++;
            }
        }
        return n;
    };

    kv_fork_stage(stage_fd, 1);

    server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));

    // a's writer runs on its own thread, every mutation is flushed before the next step reads it
    auto state_a = make_cache_state(n_tok, 1, size_main);

    if (!disk.save(state_a)) {
        fs::remove_all(dir);
        return 1;
    }
    disk.flush();

    if (disk.get_entries().size() != (size_t) 1 || count_files() != (size_t) 1) {
        fs::remove_all(dir);
        return 1;
    }

    const std::string name = disk.get_entries().front().name;

    std::error_code ec;
    const size_t    size_a = fs::file_size(dir / name, ec);
    const auto      sec_a  = read_header_of(name);

    if (ec || size_a == 0 || !sec_a.first) {
        fs::remove_all(dir);
        return 1;
    }

    kv_fork_stage(stage_fd, 2);

    // the byte sits inside the main section, at an offset the header of the file itself gives
    if (sizeof(server_cache_disk_header) + sec_a.second.size_tokens + size_main > size_a) {
        fs::remove_all(dir);
        return 2;
    }

    flip_byte(dir / name, sizeof(server_cache_disk_header) + sec_a.second.size_tokens + 64);

    std::error_code ec_flip;
    const size_t    size_flip = fs::file_size(dir / name, ec_flip);

    // the corruption must not touch the size, see the note above: a size change would make the
    // identity check in remove() fail and the file would survive without reclamation being tried
    if (ec_flip || size_flip != size_a) {
        fs::remove_all(dir);
        return 2;
    }

    kv_fork_stage(stage_fd, 3);

    // a reads the file its own index holds and cannot use it
    server_prompt_cache_state loaded;
    const bool hit = disk.load(state_a.prompt.tokens, 0, 100000, loaded);

    bool     indexed      = false;
    bool     suspect      = false;
    size_t   size_indexed = 0;

    for (const auto & e : disk.get_entries()) {
        if (e.name == name) {
            indexed      = true;
            suspect      = e.suspect;
            size_indexed = e.identity.size;
        }
    }

    const auto stats_a = disk.get_stats();

    fprintf(stderr, "[kv_disk_suspect_reclaim] name = %s, size = %llu, load = %d, indexed = %d, "
            "suspect = %d, crc errors = %llu, identity size = %llu\n", name.c_str(),
            (unsigned long long) size_a, (int) hit, (int) indexed, (int) suspect,
            (unsigned long long) stats_a.n_crc_errors, (unsigned long long) size_indexed);

    // the preconditions of the whole scenario, and the ones a silent no-op would hide
    //
    // a really did read the file, really did fail a crc on it and really did mark the entry
    // suspect, so the corruption was detected and not merely written. A stale verdict would have
    // proved the opposite: read() throws stale before it looks at the content, and only a crc
    // error reaches mark_suspect() and bumps n_crc_errors, so the two together say the read got
    // past the identity check and the file it met was the one the index describes
    //
    // size_indexed is the size on disk, which is the other half of that identity. Nothing between
    // here and the janitor rewrites or replaces the file: the only writer activity is the tmp and
    // rename of another name. So remove() finds the identity intact and reaches the unlink instead
    // of returning kept
    //
    // without all of this the janitor selects nothing and the test passes on either state
    if (hit || !indexed || !suspect || stats_a.n_crc_errors < 1 || size_indexed != size_a) {
        fs::remove_all(dir);
        return 3;
    }

    kv_fork_stage(stage_fd, 4);

    // a saves a prompt of its own, the janitor is private and the write path is the only way to
    // reach it. The token count is the one every state here carries, so the prefix removal inside
    // the write path never fires and this save cannot take N with it
    auto state_c = make_cache_state(n_tok, 7, size_main);

    if (!disk.save(state_c)) {
        fs::remove_all(dir);
        return 4;
    }
    disk.flush();

    const bool gone = !fs::exists(dir / name);

    bool still_indexed = false;
    bool saved_there   = false;

    for (const auto & e : disk.get_entries()) {
        if (e.name == name) {
            still_indexed = true;
        } else if (fs::exists(dir / e.name)) {
            saved_there = true;
        }
    }

    const size_t n_files = count_files();

    fprintf(stderr, "[kv_disk_suspect_reclaim] after the janitor: cache files = %zu, N gone = %d, "
            "N indexed = %d, the saved prompt is on disk = %d\n", n_files, (int) gone,
            (int) still_indexed, (int) saved_there);

    // the reclamation itself: the suspect file with no replacement is unlinked
    if (!gone) {
        fs::remove_all(dir);
        return 5;
    }

    // and it leaves the index with it, an entry indexed forever against a file that is not there
    // is the same leak one level up
    if (still_indexed) {
        fs::remove_all(dir);
        return 6;
    }

    // the janitor took the suspect file and nothing else: the prompt a saved is still on disk and
    // is the one file left, so a pass that removed everything would not pass here
    if (n_files != (size_t) 1 || !saved_there) {
        fs::remove_all(dir);
        return 7;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_disk_suspect_reclaims_without_replacement(testing & t) {
    kv_fork_check(t, "disk_suspect_reclaims_without_replacement", {
            "the state a saved was not accepted or did not leave one readable file",
            "the byte could not be flipped inside the main section without changing the size",
            "a did not mark the file suspect, or the identity it holds no longer matches the file",
            "a's save of the unrelated prompt was dropped before it reached the writer",
            "the suspect file with no replacement was never unlinked, it leaks for good",
            "the suspect file was unlinked but its index entry is still there",
            "the janitor took more than the suspect file, the prompt a saved is not on disk"},
            kv_body_disk_suspect_reclaims_without_replacement, KV_FORK_TIMEOUT_MS);
}

//
// Red-first regression: a refresh must not drop a newer on-disk recency
//
// The mtime of a cache file is the recency signal every replica and every restart reads: touch()
// promotes it in the file and in the local index together, and a commit stamps the entry with the
// mtime it just wrote. A replica that keeps touching a file therefore moves the mtime ahead of the
// recency the other replicas hold, and refresh() is the only thing that brings the two back
// together. An index that keeps its own older value orders eviction by a recency that no file on
// disk carries any more.
//
//   1. a saves a state and flushes it, the entry is indexed with the mtime of that commit
//   2. the mtime of that one file is moved an hour forward from outside the instance
//   3. a saves an unrelated prompt and flushes it. The writer refreshes the index at the start of
//      the batch, before the gate and before the rename, and the entry meets the file it indexes
//      under the one name and the one physical identity
//   4. the recency the index holds for that entry must be the newer on-disk value
//
// The check reads the value the index ends up holding and never asks how it got there. Carrying the
// mtime across inside the merge, re-reading the entry, or taking it from the scan all satisfy it.
//
static int kv_body_disk_refresh_keeps_newer_recency(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-disk-refresh-recency-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string compat    = "0123456789abcdef";
    const size_t      n_tok     = 64;
    const size_t      size_main = 1000;

    const auto count_files = [&dir] () {
        size_t n = 0;
        for (const auto & de : fs::directory_iterator(dir)) {
            if (de.path().extension() == ".cache") {
                n++;
            }
        }
        return n;
    };

    kv_fork_stage(stage_fd, 1);

    // limit_size 0 turns the eviction pass off and ttl_seconds stays at its 0 default, so no
    // janitor pass can select the entry this test reads before it is inspected
    server_prompt_cache_disk disk(make_disk_params(dir, compat, 0));

    auto state_a = make_cache_state(n_tok, 1, size_main);

    if (!disk.save(state_a)) {
        fs::remove_all(dir);
        return 1;
    }
    disk.flush();

    if (disk.get_entries().size() != (size_t) 1 || count_files() != (size_t) 1) {
        fs::remove_all(dir);
        return 1;
    }

    const std::string name = disk.get_entries().front().name;

    std::error_code ec;
    const size_t    size_a = fs::file_size(dir / name, ec);

    if (ec || size_a == 0) {
        fs::remove_all(dir);
        return 1;
    }

    // the recency the index holds while the file still carries it
    const auto t_local = disk.get_entries().front().t_used;

    kv_fork_stage(stage_fd, 2);

    // an hour forward, far past any timestamp granularity, so the value the index must end up with
    // is unambiguous whatever resolution the filesystem keeps
    std::error_code ec_set;
    fs::last_write_time(dir / name, fs::file_time_type::clock::now() + std::chrono::hours(1), ec_set);

    if (ec_set) {
        fs::remove_all(dir);
        return 2;
    }

    // read back what the filesystem kept, so nothing below rests on the resolution of the write
    std::error_code ec_get;
    const auto      t_disk = fs::last_write_time(dir / name, ec_get);

    // the precondition of the whole scenario, and the one a silent no-op would hide: the file
    // really is newer than the recency the index holds. Without it the assertion below would hold
    // for a file that never moved
    if (ec_get || t_disk <= t_local) {
        fs::remove_all(dir);
        return 2;
    }

    // the bump moves the mtime and nothing else, the entry has to go on describing this file
    if (fs::file_size(dir / name, ec) != size_a) {
        fs::remove_all(dir);
        return 2;
    }

    kv_fork_stage(stage_fd, 3);

    // the one token count every state here carries, so the prefix removal inside the write path
    // can never fire on the entry below and take it with it
    auto state_b = make_cache_state(n_tok, 7, size_main);

    if (!disk.save(state_b)) {
        fs::remove_all(dir);
        return 3;
    }
    disk.flush();

    // the writer ran the batch, and the refresh at the start of that batch ran before it: the write
    // is reached from no other place, so this counter is the proof the refresh executed
    if (disk.get_stats().n_saves != (uint64_t) 2) {
        fs::remove_all(dir);
        return 3;
    }

    bool     indexed   = false;
    auto     t_indexed = fs::file_time_type{};

    for (const auto & e : disk.get_entries()) {
        if (e.name == name) {
            indexed   = true;
            t_indexed = e.t_used;
        }
    }

    fprintf(stderr, "[kv_disk_refresh_recency] name = %s, indexed before = %lld, on disk = %lld, "
            "indexed after = %lld, entries = %zu\n", name.c_str(),
            (long long) t_local.time_since_epoch().count(),
            (long long) t_disk.time_since_epoch().count(),
            (long long) t_indexed.time_since_epoch().count(), disk.get_entries().size());

    // the entry has to still be there, or the value below is read out of nothing
    if (!indexed) {
        fs::remove_all(dir);
        return 4;
    }

    // the guarantee: the index holds the recency the file itself carries
    if (t_indexed != t_disk) {
        fs::remove_all(dir);
        return 5;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_disk_refresh_keeps_newer_recency(testing & t) {
    kv_fork_check(t, "disk_refresh_keeps_newer_recency", {
            "the state a saved was not accepted or did not leave one indexed file",
            "the on-disk mtime could not be moved, or it did not move past the recency the index holds",
            "the second save never reached the writer, so no refresh ran over the bumped file",
            "the entry the refresh should have updated is gone from the index",
            "the index kept the recency it held before, the newer on-disk value was discarded"},
            kv_body_disk_refresh_keeps_newer_recency, KV_FORK_TIMEOUT_MS);
}

//
// Measurement, DEFECT 1: load() holds the instance mutex across the whole read
//
// load() takes std::lock_guard<std::mutex> lk(mutex) as its first statement and never releases it
// early, so read() runs entirely under that lock: open, header validation, two bulk allocations,
// two bulk read_bytes_crc passes and the checkpoint loop. has_better() takes the same lock. N
// concurrent restores on one instance therefore cannot overlap, and a restore of a large state
// blocks every other reader and every has_better() caller for its whole duration.
//
// Documented gap: this test does NOT fail at HEAD and no assertion in it can. The defect is a
// latency property, not a correctness violation: every load still returns the right state. A
// red-first check would have to compare the concurrent wall clock against a threshold, and a
// threshold measured on a shared machine is flaky in the way the test constraints forbid. The
// alternative, a hook that observes two reads inside read() at the same time, needs the mutex
// exposed or a callback in the read path, which is a production change and is reported as a
// blocker rather than made here.
//
// What the test does provide:
//   - the restore latency numbers, printed from the forked child on stderr
//   - an enforced bound: the fork fixture kills the child after KV_FORK_TIMEOUT_MS
//   - the integrity invariants that must hold before and after any change to the read path
//
static int kv_body_disk_restore_serialization(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-disk-restore-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const size_t n_loaders = 6;
    const size_t n_tok     = 64;
    const size_t size_main = 8ull * 1024ull * 1024ull;
    const int    n_single  = 5;

    // the payloads stay small enough that the whole set stays in the page cache, so what is
    // measured is the read path under the mutex and not the disk
    const auto median = [](std::vector<double> v) {
        if (v.empty()) {
            return 0.0;
        }
        const size_t mid = v.size() / 2;
        std::nth_element(v.begin(), v.begin() + mid, v.end());
        if (v.size() % 2 != 0) {
            return v[mid];
        }
        return 0.5 * ((double) v[mid] + (double) *std::max_element(v.begin(), v.begin() + mid));
    };

    server_prompt_cache_disk disk(make_disk_params(dir, "0123456789abcdef", 0));

    kv_fork_stage(stage_fd, 1);

    std::vector<server_prompt_cache_state> states;
    for (size_t i = 0; i < n_loaders; i++) {
        auto st = make_cache_state(n_tok, (llama_token) (200 + (int) i), size_main);
        if (!disk.save(st)) {
            fs::remove_all(dir);
            return 1;
        }
        states.push_back(std::move(st));
    }
    disk.flush();

    if (disk.get_entries().size() != n_loaders) {
        fs::remove_all(dir);
        return 2;
    }

    kv_fork_stage(stage_fd, 2);

    // one restore at a time, the files were just written so they are already cached
    std::vector<double>  single;
    server_prompt_cache_state loaded;
    for (int r = 0; r < n_single; r++) {
        const size_t   i  = (size_t) r % n_loaders;
        const uint64_t t0 = kv_now_us();
        if (!disk.load(states[i].prompt.tokens, 0, 100000, loaded)) {
            fs::remove_all(dir);
            return 3;
        }
        single.push_back((double) (kv_now_us() - t0) / 1000.0);
    }

    kv_fork_stage(stage_fd, 3);

    // n_loaders restores at once on the one instance, released together so they all arrive at the
    // mutex within microseconds of each other
    std::atomic<bool>      go{false};
    std::vector<double>    lat(n_loaders, 0.0);
    std::vector<uint64_t>  t_start(n_loaders, 0);
    std::vector<uint64_t>  t_end(n_loaders, 0);
    // not std::vector<bool>: its bits are packed, so six threads writing their own index would
    // race on the same word
    std::vector<int>       ok(n_loaders, 0);
    std::vector<long long> prefix(n_loaders, -1);
    std::vector<size_t>    main_size(n_loaders, 0);

    std::vector<std::thread> threads;
    for (size_t i = 0; i < n_loaders; i++) {
        threads.emplace_back([&, i] {
            while (!go.load()) {
                std::this_thread::yield();
            }

            const uint64_t t0 = kv_now_us();
            server_prompt_cache_state out;
            const bool hit = disk.load(states[i].prompt.tokens, 0, 100000, out);
            const uint64_t t1 = kv_now_us();

            t_start[i] = t0;
            t_end[i]   = t1;
            ok[i]      = hit ? 1 : 0;
            lat[i]     = (double) (t1 - t0) / 1000.0;

            if (hit) {
                prefix[i]    = (long long) out.prompt.tokens.get_common_prefix(states[i].prompt.tokens);
                main_size[i] = out.data.main ? out.data.main->size() : 0;
            }
        });
    }

    go.store(true);
    for (auto & th : threads) {
        th.join();
    }

    const double wall_ms    = (double) (*std::max_element(t_end.begin(), t_end.end())
                                     - *std::min_element(t_start.begin(), t_start.end())) / 1000.0;
    const double single_med = median(single);
    const double ratio      = single_med > 0.0 ? wall_ms / single_med : 0.0;

    kv_fork_stage(stage_fd, 4);

    for (size_t i = 0; i < n_loaders; i++) {
        if (ok[i] != 1 || prefix[i] != (long long) n_tok || main_size[i] != size_main) {
            fs::remove_all(dir);
            return 4;
        }
    }

    // the child inherits a copy of the parent's stdout buffer, so the numbers go to stderr
    fprintf(stderr, "[kv_disk_restore_serialization] %zu restores of %llu MiB main each, %zu tokens\n",
            n_loaders, (unsigned long long) (size_main / (1024ull * 1024ull)), n_tok);
    fprintf(stderr, "[kv_disk_restore_serialization] single restore: median = %.3f ms, min = %.3f ms, "
            "max = %.3f ms, trials = %d\n", single_med,
            single.empty() ? 0.0 : (double) *std::min_element(single.begin(), single.end()),
            single.empty() ? 0.0 : (double) *std::max_element(single.begin(), single.end()), n_single);

    double sum_lat = 0.0;
    for (const double v : lat) {
        sum_lat += v;
    }
    fprintf(stderr, "[kv_disk_restore_serialization] concurrent batch: wall = %.3f ms, "
            "sum of the %zu latencies = %.3f ms, wall / single median = %.2fx\n",
            wall_ms, n_loaders, sum_lat, ratio);

    for (size_t i = 0; i < n_loaders; i++) {
        fprintf(stderr, "[kv_disk_restore_serialization]   loader %zu: %.3f ms, prefix %lld, main %zu\n",
                i, lat[i], prefix[i], main_size[i]);
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_disk_restore_serialization(testing & t) {
    kv_fork_check(t, "disk_restore_serialization", {
            "a state was not saved to the isolated directory",
            "the instance did not index every saved state",
            "a single restore failed",
            "a concurrent restore returned the wrong state"},
            kv_body_disk_restore_serialization, KV_FORK_TIMEOUT_MS);
}

//
// common_file_lock: one instance held by two threads at once
//

// Red-first regression: acquire() does not cover the caller's critical section
//
// acquire() takes a function-scope lock_guard, so the mutex covers the directory creation and the
// retry poll and is destroyed when acquire() returns. try_lock() opens the file only while fd < 0,
// so a second acquire() on the same instance reuses the first descriptor, and a flock() lock
// belongs to the open file description rather than to the thread: re-locking a descriptor the
// process already holds succeeds instead of conflicting.
//
//   1. a acquires, the descriptor is opened and flock(LOCK_EX) succeeds
//   2. b acquires on the same instance, fd is already >= 0 so nothing is reopened, and the flock
//      on the descriptor a already holds returns at once
//   3. both threads believe they hold the lock exclusively
//
// The check below does not depend on how the defect is fixed. It only requires that the number of
// threads inside the lock never exceeds one, which holds whether a fix makes b refuse, makes b
// wait for a, or gives b a descriptor of its own. What b's acquire() returns is printed rather
// than asserted: every plausible fix disagrees about it, and asserting the current answer would
// make the test fail once the defect is gone.
//
static int kv_body_lock_same_object_double_hold(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-lock-double-hold-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    // one instance for both threads, this is the shape the disk cache writer threads use: the
    // header states that the writers of one cache share a single instance
    common_file_lock lock((dir / ".lock").string());

    std::atomic<int>  inside     { 0 };
    std::atomic<int>  max_inside { 0 };
    std::atomic<bool> a_acquired { false };
    std::atomic<bool> a_release  { false };
    std::atomic<bool> b_returned { false };
    std::atomic<int>  b_ret      { -1 };

    const auto note_max = [&max_inside] (int now) {
        int prev = max_inside.load();
        while (now > prev && !max_inside.compare_exchange_weak(prev, now)) {}
    };

    std::thread th_a([&] {
        if (!lock.acquire()) {
            return;
        }
        // counted before the flag is raised, so main cannot spawn b before a is inside
        note_max(inside.fetch_add(1) + 1);
        a_acquired.store(true);

        // held until the main thread has read what b did, so b always runs inside a's hold
        (void) kv_wait_for([&] { return a_release.load(); }, 10000);

        inside.fetch_sub(1);
        lock.close();
    });

    kv_fork_stage(stage_fd, 1);

    if (!kv_wait_for([&] { return a_acquired.load(); }, 5000)) {
        // a never took the lock, nothing below would prove anything, but still unwind cleanly
        a_release.store(true);
        th_a.join();
        fs::remove_all(dir);
        return 1;
    }

    // acquire() polls keep_waiting before each retry, so a fix that makes b wait for a is bounded
    // here instead of holding the instance mutex forever and deadlocking against a's close().
    // At HEAD b succeeds on the first try_lock() and the predicate is never polled
    const auto b_wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const auto b_give_up  = [b_wait_end] { return std::chrono::steady_clock::now() < b_wait_end; };

    std::thread th_b([&] {
        const bool got = lock.acquire(b_give_up);
        b_ret.store(got ? 1 : 0);
        if (got) {
            note_max(inside.fetch_add(1) + 1);
            inside.fetch_sub(1);
            lock.close();
        }
        // set last: main waits on this before releasing a, so the count below has already been
        // taken and a is still inside when it is. Raising it earlier would let a leave first and
        // the count would never reach two, turning a real double hold into a false pass
        b_returned.store(true);
    });

    kv_fork_stage(stage_fd, 2);

    // bounded and not asserted: a fix in which b waits for a leaves this unset until a is
    // released below, which is the correct behaviour rather than a failure
    (void) kv_wait_for([&] { return b_returned.load(); }, 2000);

    // released before the joins either way: if b is still waiting for a this is what lets it
    // finish, and a join without it would hang until the fork bound fires
    a_release.store(true);

    kv_fork_stage(stage_fd, 3);

    th_a.join();
    th_b.join();

    fprintf(stderr, "[kv_lock_double_hold] b acquire() returned %s, most threads inside at once = %d\n",
            b_ret.load() == 1 ? "true" : (b_ret.load() == 0 ? "false" : "never returned"),
            max_inside.load());

    if (max_inside.load() > 1) {
        fs::remove_all(dir);
        return 2;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_lock_same_object_double_hold(testing & t) {
    kv_fork_check(t, "lock_same_object_double_hold", {
            "a could not acquire the lock, so the test proved nothing",
            "more than one thread held the lock at the same time"},
            kv_body_lock_same_object_double_hold, KV_FORK_TIMEOUT_MS);
}

// Red-first regression: the premature release crosses a process boundary
//
// close() does flock(LOCK_UN) and ::close(fd) on the descriptor the instance holds. Because a
// second acquire() on the same instance reuses that descriptor instead of opening its own, b's
// close() unlocks and closes the file while a is still inside, so the exclusion stops holding for
// every other process.
//
// The probe is a separate process on purpose: that is the only way to see the release cross the
// boundary, since inside this process the lock object still looks held. It runs one non-blocking
// flock() and exits, so it cannot block, and the fork bound covers the waitpid below it.
//
static int kv_body_lock_premature_unlock_crosses_process(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-lock-unlock-boundary-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string lock_path = (dir / ".lock").string();

    common_file_lock lock(lock_path);

    std::atomic<bool> a_acquired { false };
    std::atomic<bool> a_release  { false };
    std::atomic<bool> b_returned { false };
    std::atomic<int>  b_ret      { -1 };

    std::thread th_a([&] {
        if (!lock.acquire()) {
            return;
        }
        a_acquired.store(true);
        (void) kv_wait_for([&] { return a_release.load(); }, 10000);
        lock.close();
    });

    kv_fork_stage(stage_fd, 1);

    if (!kv_wait_for([&] { return a_acquired.load(); }, 5000)) {
        a_release.store(true);
        th_a.join();
        fs::remove_all(dir);
        return 1;
    }

    // bounded the same way as in the test above: a fix that makes b wait for a must not hold the
    // instance mutex forever, or a's close() below would block behind it
    const auto b_wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const auto b_give_up  = [b_wait_end] { return std::chrono::steady_clock::now() < b_wait_end; };

    std::thread th_b([&] {
        const bool got = lock.acquire(b_give_up);
        b_ret.store(got ? 1 : 0);
        if (got) {
            lock.close();
        }
        // set after the close: the probe must not run until the release has happened, or a
        // correct lock would look like it excluded the probe and the test would pass at HEAD
        b_returned.store(true);
    });

    kv_fork_stage(stage_fd, 2);

    // bounded and not asserted: a fix in which b waits for a leaves this unset until a is
    // released below
    (void) kv_wait_for([&] { return b_returned.load(); }, 2000);

    // the probe runs while a is still inside, which is the whole point: a correct lock still
    // excludes everybody else here
    kv_fork_stage(stage_fd, 3);

    int probe = -1;

    const pid_t pid = fork();
    if (pid == 0) {
        // a fresh descriptor: the lock belongs to the open file description, so this is exactly
        // what another server process does to the same path
        const int fd = open(lock_path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            _exit(2);
        }
        const int rc  = flock(fd, LOCK_EX | LOCK_NB);
        const int err = errno;
        close(fd);
        if (rc == 0) {
            _exit(1); // took the lock while a held it
        }
        _exit(err == EWOULDBLOCK || err == EAGAIN ? 0 : 3);
    }

    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
        probe = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    a_release.store(true);

    kv_fork_stage(stage_fd, 4);

    th_a.join();
    th_b.join();

    fprintf(stderr, "[kv_lock_unlock_boundary] b acquire() returned %s, probe exit = %d\n",
            b_ret.load() == 1 ? "true" : (b_ret.load() == 0 ? "false" : "never returned"), probe);

    if (probe != 0 && probe != 1) {
        // could not run, or the filesystem refused flock: inconclusive rather than a pass
        fs::remove_all(dir);
        return 2;
    }

    if (probe == 1) {
        fs::remove_all(dir);
        return 3;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_lock_premature_unlock_crosses_process(testing & t) {
    kv_fork_check(t, "lock_premature_unlock_crosses_process", {
            "a could not acquire the lock, so the test proved nothing",
            "the probe process could not run, or the filesystem refused flock",
            "another process took the lock while a still held it"},
            kv_body_lock_premature_unlock_crosses_process, KV_FORK_TIMEOUT_MS);
}

//
// common_file_lock: cross-process exclusion after the handoff
//
// The two tests above stop at the moment a still holds the lock. This one continues past it and
// asks what b holds once a is out, which is the only point at which a fix can be told from the
// defect. A fix that takes the directory flock first and the hold mutex second also serializes b
// behind a and also passes those two, but when a closes it does flock(LOCK_UN) and ::close(fd) on
// the descriptor the instance shares, so b ends up inside its critical section holding nothing.
//
//   1. a acquires the one instance and stays inside
//   2. b calls acquire() on the same instance. At HEAD try_lock() sees fd >= 0, re-flocks the
//      descriptor a already holds and returns at once, so b is inside while a is still inside
//   3. a closes. Its flock(LOCK_UN) and ::close(fd) release the only real lock there is
//   4. while b is still inside, a child process opens the path fresh and takes one non-blocking
//      flock()
//
// Step 4 is the whole test. A probe taken while a is inside is denied under every implementation,
// correct or not, because a legitimately holds the flock there. Only once a is out can the probe
// tell a hold that b's acquire() produced from one that a's close() destroyed.
//
// The waits are bounded rather than timed. a waits for b's acquire() to have returned, so it cannot
// close before b is inside; main waits for a_closed before probing, so the probe cannot run while
// a still holds. Under a fix where b waits for a the first of those runs out, and a's close() is
// what lets b in.
//
// This is red at HEAD, but not because b fails to wait: b does not wait, and the probe then takes
// the lock that nobody holds any more.
//
// What a green here does and does not mean
//
// A green says one thing: once a has closed and while b is still inside, a process that opens the
// path fresh cannot take the lock. That is one process being excluded, observed at one moment, by
// one implementation.
//
// It does not say that every implementation reaching green provides exclusive exclusion. Two
// counter-examples reach green without it:
//
//   - a shared lock. A LOCK_SH held by b also denies the exclusive probe above, since an exclusive
//     request conflicts with a shared one, while two processes holding LOCK_SH do not exclude each
//     other at all. The probe cannot tell those apart.
//
//   - a close() that does not release. If a's close() left the lock held rather than dropping it,
//     the probe would still be denied while b is inside, and the test would pass because a still
//     holds the lock rather than because b does.
//
// Neither counter-example is what the check above is written to catch, and neither is a plausible
// reading of this class. The check targets the defect described above, where a's close() drops the
// only real lock and b is left holding nothing. A green is not a proof that exclusion holds under
// every mechanism, and should not be read as one.
//
static int kv_body_lock_handoff_preserves_cross_process_exclusion(int stage_fd) {
    namespace fs = std::filesystem;

    const fs::path dir = fs::temp_directory_path()
            / ("test-kv-lock-handoff-exclusion-" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);

    const std::string lock_path = (dir / ".lock").string();

    // one instance for both threads, the shape the disk cache writer threads use
    common_file_lock lock(lock_path);

    std::atomic<bool> a_acquired { false };
    std::atomic<bool> a_closed   { false };
    std::atomic<bool> b_inside   { false };
    std::atomic<bool> probe_done { false };
    std::atomic<int>  b_ret      { -1 };

    std::thread th_a([&] {
        if (!lock.acquire()) {
            return;
        }
        a_acquired.store(true);

        // a leaves once b's acquire() has returned, so that a is never out before b is in. Under a
        // fix where b waits for a this runs out and a's close() below is what lets b in; waiting
        // for the main thread instead would deadlock the two against each other
        (void) kv_wait_for([&] { return b_ret.load() != -1; }, 1000);

        lock.close();
        a_closed.store(true);
    });

    kv_fork_stage(stage_fd, 1);

    if (!kv_wait_for([&] { return a_acquired.load(); }, 5000)) {
        // b is not running yet, so only a has to be unwound
        th_a.join();
        fs::remove_all(dir);
        return 1;
    }

    // bounded like the tests above: a fix that makes b poll must not hold the instance mutex
    // forever, or a's close() would block behind it
    const auto b_wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto b_give_up  = [b_wait_end] { return std::chrono::steady_clock::now() < b_wait_end; };

    std::thread th_b([&] {
        const bool got = lock.acquire(b_give_up);
        b_ret.store(got ? 1 : 0);

        if (got) {
            // b stays inside until the probe has run, so the probe sees the hold that b's own
            // acquire() produced and not one that has already been released
            b_inside.store(true);
            (void) kv_wait_for([&] { return probe_done.load(); }, 8000);
            lock.close();
        }
    });

    kv_fork_stage(stage_fd, 2);

    if (!kv_wait_for([&] { return b_inside.load(); }, 6000)) {
        probe_done.store(true);
        th_a.join();
        th_b.join();
        fs::remove_all(dir);
        return 2;
    }

    // the probe must not run while a is inside: there the lock is held by a under every
    // implementation, so the probe could not tell a real hold from a's
    if (!kv_wait_for([&] { return a_closed.load(); }, 5000)) {
        probe_done.store(true);
        th_a.join();
        th_b.join();
        fs::remove_all(dir);
        return 3;
    }

    kv_fork_stage(stage_fd, 3);

    int probe = -1;

    const pid_t pid = fork();
    if (pid == 0) {
        // a fresh descriptor, not the inherited one: the lock belongs to the open file
        // description, so this is what another server process does to the same path
        const int fd = open(lock_path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            _exit(2);
        }
        const int rc  = flock(fd, LOCK_EX | LOCK_NB);
        const int err = errno;
        close(fd);
        if (rc == 0) {
            _exit(1); // took the lock while b was inside
        }
        _exit(err == EWOULDBLOCK || err == EAGAIN ? 0 : 3);
    }

    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
        probe = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    // released before the joins either way: b is inside until this is set, and a join without it
    // would hang until the fork bound fires
    probe_done.store(true);

    kv_fork_stage(stage_fd, 4);

    th_a.join();
    th_b.join();

    fprintf(stderr, "[kv_lock_handoff_exclusion] b acquire() returned %s, probe exit = %d\n",
            b_ret.load() == 1 ? "true" : (b_ret.load() == 0 ? "false" : "never returned"), probe);

    if (probe != 0 && probe != 1) {
        // could not run, or the filesystem refused flock: inconclusive rather than a pass
        fs::remove_all(dir);
        return 4;
    }

    if (probe == 1) {
        fs::remove_all(dir);
        return 5;
    }

    fs::remove_all(dir);
    return 0;
}

static void test_kv_lock_handoff_preserves_cross_process_exclusion(testing & t) {
    kv_fork_check(t, "lock_handoff_preserves_cross_process_exclusion", {
            "a could not acquire the lock, so the test proved nothing",
            "b never entered its critical section, so the handoff could not be observed",
            "a had not released the lock before the probe ran",
            "the probe process could not run, or the filesystem refused flock",
            "the probe took the lock while b was inside, b's hold does not exclude other processes"},
            kv_body_lock_handoff_preserves_cross_process_exclusion, KV_FORK_TIMEOUT_MS);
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

//
// CPU partitioning for duplicate replicas (pure allocator, server-models.h)
//

static std::vector<int> test_cpu_list(int n) {
    std::vector<int> v;
    for (int i = 0; i < n; i++) v.push_back(i);
    return v;
}

// production ai-server topology: core-first SMT pairs, the sibling of k is k + n_logical/2
static std::map<int, std::vector<int>> test_smt_pairs(int n_logical) {
    std::map<int, std::vector<int>> m;
    const int half = n_logical / 2;
    for (int k = 0; k < half; k++) {
        m[k]        = {k, k + half};
        m[k + half] = {k, k + half};
    }
    return m;
}

static void test_server_cpu_partition_smt_production(testing & t) {
    // 48 logical CPUs, owner mask 0xFFFF00FFFF -> cores 0-15 with both siblings each
    std::vector<int> eff;
    for (int c = 0; c <= 15; c++) eff.push_back(c);
    for (int c = 24; c <= 39; c++) eff.push_back(c);
    const auto siblings = test_smt_pairs(48);

    t.assert_equal("golden mask", std::string("0xFFFF00FFFF"), server_render_cpu_mask(eff));

    // 16 pair-units over 7 replicas: 3,3,2,2,2,2,2 pair-units, remainder to lowest ids
    const auto slices = server_partition_cpus(eff, {}, 7, siblings);
    t.assert_equal("slice count", (size_t) 7, slices.size());
    const std::vector<std::vector<int>> expect = {
        {0, 1, 2, 24, 25, 26}, {3, 4, 5, 27, 28, 29}, {6, 7, 30, 31},
        {8, 9, 32, 33}, {10, 11, 34, 35}, {12, 13, 36, 37}, {14, 15, 38, 39},
    };
    for (size_t k = 0; k < slices.size(); k++) {
        t.assert_true("slice " + std::to_string(k), slices[k] == expect[k]);
    }

    // disjoint coverage of the effective set, hex round-trips through the production parser
    std::set<int> seen;
    for (const auto & s : slices) {
        for (int c : s) t.assert_true("disjoint", seen.insert(c).second);
    }
    t.assert_equal("covers eff", eff.size(), seen.size());
    for (const auto & s : slices) {
        bool m[GGML_MAX_N_THREADS] = {false};
        const std::string hex = server_render_cpu_mask(s);
        if (!t.assert_true("mask parses " + hex, parse_cpu_mask(hex, m))) continue;
        std::set<int> parsed;
        for (int i = 0; i < GGML_MAX_N_THREADS; i++) if (m[i]) parsed.insert(i);
        t.assert_true("round-trip " + hex, parsed == std::set<int>(s.begin(), s.end()));
    }
}

static void test_server_cpu_partition_straddle(testing & t) {
    // KV carve-out removing one sibling: the survivor becomes a single-CPU unit
    const auto siblings = test_smt_pairs(48);
    const auto slices = server_partition_cpus(test_cpu_list(48), {24}, 24, siblings);
    t.assert_equal("slice count", (size_t) 24, slices.size());
    t.assert_true("lone sibling", slices[0] == std::vector<int>({0}));
    t.assert_true("paired unit", slices[1] == std::vector<int>({1, 25}));
    t.assert_true("last unit", slices[23] == std::vector<int>({23, 47}));
}

static void test_server_cpu_partition_kv_disjoint(testing & t) {
    const std::set<int> kv = {24, 25};
    const auto slices = server_partition_cpus(test_cpu_list(48), kv, 3, test_smt_pairs(48));
    t.assert_equal("slice count", (size_t) 3, slices.size());
    std::set<int> seen;
    for (const auto & s : slices) {
        for (int c : s) {
            t.assert_true("disjoint", seen.insert(c).second);
            t.assert_true("no kv cpu", !kv.count(c));
        }
    }
    t.assert_equal("carved total", (size_t) 46, seen.size());
}

static void test_server_cpu_partition_odd(testing & t) {
    // odd CPU count without SMT info: 23 single-CPU units over 4 replicas -> 6,6,6,5
    const auto slices = server_partition_cpus(test_cpu_list(23), {}, 4, {});
    t.assert_equal("r0", (size_t) 6, slices[0].size());
    t.assert_equal("r1", (size_t) 6, slices[1].size());
    t.assert_equal("r2", (size_t) 6, slices[2].size());
    t.assert_equal("r3", (size_t) 5, slices[3].size());
    t.assert_true("remainder to lowest ids",
            slices[0] == std::vector<int>({0, 1, 2, 3, 4, 5})
         && slices[3] == std::vector<int>({18, 19, 20, 21, 22}));
}

static void test_server_cpu_partition_dupe1(testing & t) {
    // dupe_max == 1: the single slice is the full KV-carved set, callers render nothing
    const auto slices = server_partition_cpus({0, 2, 5, 40}, {5}, 1, {});
    t.assert_equal("one slice", (size_t) 1, slices.size());
    t.assert_true("full carved set", slices[0] == std::vector<int>({0, 2, 40}));
}

static void test_server_cpu_partition_over_64(testing & t) {
    // beyond the 64-bit strtoul reach of the startup validator, up to GGML_MAX_N_THREADS
    const auto slices = server_partition_cpus(test_cpu_list(128), {}, 2, {});
    t.assert_equal("r0 size", (size_t) 64, slices[0].size());
    t.assert_equal("r1 size", (size_t) 64, slices[1].size());
    const std::string h0 = server_render_cpu_mask(slices[0]);
    const std::string h1 = server_render_cpu_mask(slices[1]);
    t.assert_equal("r0 hex", std::string("0x") + std::string(16, 'F'), h0);
    t.assert_equal("r1 hex", std::string("0x") + std::string(16, 'F') + std::string(16, '0'), h1);
    bool m[GGML_MAX_N_THREADS] = {false};
    t.assert_true("r1 mask parses", parse_cpu_mask(h1, m));
    t.assert_true("r1 mask bits", m[64] && m[127] && !m[63] && !m[0]);
}

static void test_server_cpu_partition_cliff(testing & t) {
    // fewer units than replicas: no partitioning at all, children inherit the full set
    t.assert_true("cliff", server_partition_cpus(test_cpu_list(4), {}, 5, {}).empty());
    // contrast: exactly enough units partition cleanly
    t.assert_equal("exact fit", (size_t) 4, server_partition_cpus(test_cpu_list(4), {}, 4, {}).size());
}

static void test_server_cpu_partition_no_siblings(testing & t) {
    // absent sysfs topology: every CPU is its own unit
    const auto slices = server_partition_cpus(test_cpu_list(6), {}, 2, {});
    t.assert_true("split", slices[0] == std::vector<int>({0, 1, 2})
                       && slices[1] == std::vector<int>({3, 4, 5}));
}

static void test_server_cpu_partition(testing & t) {
    t.test("smt_production", test_server_cpu_partition_smt_production);
    t.test("straddle",       test_server_cpu_partition_straddle);
    t.test("kv_disjoint",    test_server_cpu_partition_kv_disjoint);
    t.test("odd_count",      test_server_cpu_partition_odd);
    t.test("dupe_max_one",   test_server_cpu_partition_dupe1);
    t.test("over_64_cpus",   test_server_cpu_partition_over_64);
    t.test("unit_cliff",     test_server_cpu_partition_cliff);
    t.test("no_siblings",    test_server_cpu_partition_no_siblings);
}

int main(int argc, char ** argv) {
    // hermetic default: an isolated empty cache unless the caller set one, so
    // ambient models in the developer's cache cannot change test outcomes
    if (common_get_env("LLAMA_CACHE").empty()) {
        const auto cache_dir = std::filesystem::temp_directory_path() / "test-server-component-llama-cache";
        std::filesystem::remove_all(cache_dir);
        std::filesystem::create_directories(cache_dir);
        common_set_env("LLAMA_CACHE", cache_dir.string());
    }

    testing t;

    const char * verbose = getenv("LLAMA_TEST_VERBOSE");
    if (verbose) {
        t.verbose = std::string(verbose) == "1";
    }

    if (argc > 1) {
        t.set_filter(argv[1]);
    }

    t.test("server_tokens",                   test_server_tokens);
    t.test("server_prompt_cache_disk",        test_server_prompt_cache_disk);
    t.test("file_lock_concurrent",            test_file_lock_concurrent);
#if defined(__linux__)
    t.test("file_lock_poll_cadence",          test_file_lock_poll_cadence);
    t.test("file_lock_kw_once_per_retry",     test_file_lock_keep_waiting_once_per_retry);
    t.test("file_lock_cancelled_reusable",    test_file_lock_cancelled_acquire_stays_reusable);
#endif
    t.test("cache_disk_shared_ownership",     test_cache_disk_shared_ownership);
    t.test("cache_disk_writer_exclusion",     test_cache_disk_writer_exclusion);
    t.test("utf8",                            test_utf8);
    t.test("sse",                             test_sse);
    t.test("json_helpers",                    test_json_helpers);
    t.test("lora_helpers",                    test_lora_helpers);
    t.test("server_prompt_reuse",             test_server_prompt_reuse);
    t.test("server_pipe",                     test_server_pipe);
    t.test("server_response_terminate",       test_server_response_terminate);
    t.test("cpu_partition",                   test_server_cpu_partition);
    t.test("queue_deferred_order",           test_server_queue_deferred_order);
    t.test("decision_escape",                 test_decision_escape);
    t.test("rerank_template",                 test_rerank_template);
    t.test("decision_class_scores",           test_decision_class_scores);
    t.test("decision_ocr_jev_validation",     test_decision_ocr_jev_validation);
    t.test("decision_media_fields",           test_decision_media_fields);
    t.test("decision_d1_number_range",        test_decision_d1_number_range);
    t.test("decision_d1_split_sets",          test_decision_d1_split_sets);
    t.test("decision_depth",                  test_decision_depth);
    t.test("decision_media_order",            test_decision_media_order);
    t.test("glob_match",                      test_glob_match);
    t.test("dry_sequence_breakers",           test_dry_sequence_breakers);
    t.test("stop_strings",                    test_stop_strings);
    t.test("speech_convert",                  test_speech_convert);
    t.test("anthropic_text_content",          test_anthropic_text_content);
    t.test("pcm_f32_to_s16",                  test_pcm_f32_to_s16);
    t.test("responses_tool_output_items",     [](testing & t) { test_responses_tool_output_items(t, STOP_TYPE_EOS, 2); });
    t.test("responses_truncated_tool",        [](testing & t) { test_responses_tool_output_items(t, STOP_TYPE_LIMIT_TOKEN, 1); });
    t.test("responses_truncated_item_status", test_responses_truncated_item_status);
    t.test("responses_time_limit",            test_responses_time_limit);
    t.test("router_victim_order",             test_router_victim_order);
    t.test("router_place_replica",            test_router_place_replica);
    t.test("router_place_replica_device_priority", test_router_place_replica_device_priority);
    t.test("router_dupe_effective_max",       test_router_dupe_effective_max);
    t.test("router_queue_protected",          test_router_queue_protected);
    t.test("router_pool_device_select",       test_router_pool_device_select);
    t.test("router_memory_deficit",           test_router_memory_deficit);
    t.test("router_admission_charge_gauge",   test_router_admission_charge_gauge);
    t.test("router_split_reserve_per_member", test_router_split_reserve_per_member);
    t.test("router_claim_commitment",         test_router_claim_commitment);
    t.test("router_claim_preset_reservation", test_router_claim_preset_reservation);
    t.test("router_admission_terminal",       test_router_admission_terminal);
    t.test("router_queue_timeout_claim_retry", test_router_queue_timeout_claim_retry);
    t.test("router_load_cap",                 test_router_load_cap);
    t.test("router_load_cap_timeout",         test_router_load_cap_queue_timeout);
    t.test("router_load_cap_staleness",       test_router_load_cap_staleness);
    t.test("load_watchdog_predicate",         test_load_watchdog_predicate);
    t.test("load_watchdog_stamp",             test_load_watchdog_stamp);
    t.test("load_watchdog_progress_signal",   test_load_watchdog_progress_signal);
    t.test("router_reload_preset_carryover",  test_router_reload_preset_carryover);
    t.test("router_victim_device_filter",     test_router_victim_device_filter);
    t.test("router_victim_dormancy",          test_router_victim_dormancy);
    t.test("router_session_key",              test_router_session_key);
    t.test("router_tracker",                  test_router_tracker);
    t.test("router_tracker_death_cause",      test_router_tracker_death_cause);
    t.test("kv_coordination_validation",      test_kv_coordination_validation);
    t.test("kv_new_config_activation",        test_kv_new_config_activation);
    t.test("kv_handoff_claim",                test_kv_handoff_claim);
    t.test("kv_admit_unacked_pending",        test_kv_admit_unacked_pending);
#if defined(__linux__)
    t.test("kv_permit_pool",                  test_kv_permit_pool);
    t.test("kv_permit_shutdown_generation",   test_kv_permit_shutdown_generation);
    t.test("kv_permit_ticket_compaction",     test_kv_permit_ticket_compaction);
    t.test("kv_permit_binding",               test_kv_permit_binding);
    t.test("kv_defer_not_loss",               test_kv_defer_not_loss);
    t.test("kv_permit_crash_recovery",        test_kv_permit_crash_recovery);
    t.test("kv_permit_release_foreign_thread", test_kv_permit_release_foreign_thread);
    t.test("kv_permit_release_forked_child",   test_kv_permit_release_from_forked_child);
    t.test("kv_permit_ticket_alignment",       test_kv_permit_ticket_file_alignment);
    t.test("kv_permit_dormancy",              test_kv_permit_dormancy);
    t.test("kv_permit_fd_cloexec",            test_kv_permit_fd_cloexec);
    t.test("kv_permit_generations",           test_kv_permit_generations);
    t.test("kv_permit_fairness",              test_kv_permit_fairness);
    t.test("kv_permit_cap_children",          test_kv_permit_cap_children);
    t.test("kv_q3_wakeup_overhead",           test_kv_q3_wakeup_overhead);
    t.test("kv_q3_crash_recovery_latency",    test_kv_q3_crash_recovery_latency);
    t.test("kv_handoff_claim_drops_before_callback", test_kv_handoff_claim_drops_before_callback);
    t.test("kv_defer_gate_contract",           test_kv_defer_gate_contract);
    t.test("kv_dropped_handoff_reports",       test_kv_dropped_handoff_reports);
    // exercises the real resize plumbing with a test-supplied gate, not the production
    // deferral predicate; see the note above kv_body_resize_callback_sees_claim_lifetime
    t.test("kv_resize_callback_sees_claim_lifetime", test_kv_resize_callback_sees_claim_lifetime);
    // times the writer's entry into a queued handoff body against the queue_handoff() call
    t.test("kv_handoff_pickup_latency",     test_kv_handoff_pickup_latency);
    t.test("kv_shutdown_during_teardown",   test_kv_shutdown_during_teardown);
    t.test("kv_sleeping_held_through_reload", test_kv_sleeping_held_through_reload);
    t.test("kv_fork_reports_signal_death",  test_kv_fork_reports_signal_death);
    t.test("kv_permit_thread_exclusivity",  test_kv_permit_thread_exclusivity);
    t.test("kv_permit_overlap_detector_selftest", test_kv_permit_overlap_detector_selftest);
    t.test("kv_disk_stale_unlink_removes_valid_file", test_kv_disk_stale_unlink_removes_valid_file);
    t.test("kv_disk_dedup_gate_ignores_replaced_file", test_kv_disk_dedup_gate_ignores_replaced_file);
    t.test("kv_disk_suspect_keeps_valid_replacement", test_kv_disk_suspect_keeps_valid_replacement);
    t.test("kv_disk_suspect_reclaims_without_replacement", test_kv_disk_suspect_reclaims_without_replacement);
    t.test("kv_disk_refresh_keeps_newer_recency", test_kv_disk_refresh_keeps_newer_recency);
    t.test("cache_disk_refresh_replacement",      test_cache_disk_refresh_replacement);
    t.test("cache_disk_refresh_deletion",         test_cache_disk_refresh_deletion);
    t.test("kv_disk_restore_serialization",  test_kv_disk_restore_serialization);
    t.test("kv_lock_same_object_double_hold", test_kv_lock_same_object_double_hold);
    t.test("kv_lock_premature_unlock_crosses_process", test_kv_lock_premature_unlock_crosses_process);
    t.test("kv_lock_handoff_preserves_cross_process_exclusion", test_kv_lock_handoff_preserves_cross_process_exclusion);
#endif

    return t.summary();
}
