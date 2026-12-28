#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

// Everything that can be tuned. The first three shape the tree: they are fixed when
// a database is created and read back from the file from then on. The rest can be
// changed every time the database is opened.
//
// Which shape to pick, by the size of your values. Measured with 16 byte keys and
// about 100 to 200 MB of data on one machine; bench/tune.sh repeats it on yours.
//
//   values          profile   page_size   max_children   value limit
//   up to 1 KiB     small     4 KiB       16             1 KiB
//   up to 4 KiB     medium    16 KiB      32             4 KiB    (the default)
//   up to 8 KiB     large     32 KiB      64             8 KiB
//   up to 16 KiB    -         64 KiB      64             16 KiB
//
// The default scans 1.5 to 2 times faster than "small" and reads about as fast.
// "small" writes and stores slightly less, which only matters for tiny values.
struct Options {
    // ---- shape of the tree (fixed at creation) ----

    // Size of one node on disk: a power of two from 4 KiB to 64 KiB. It also sets the
    // largest key (page_size / 32, at most 256) and value (page_size / 4).
    std::size_t page_size = 16384;

    // Most children an internal node may have before it splits (the fanout).
    // A small fanout leaves more room for buffered messages: cheaper writes,
    // taller tree. A large fanout gives a shorter tree: cheaper cold reads.
    std::size_t max_children = 32;

    // Most bytes of buffered messages an internal node holds. 0 means half a page,
    // or less if that many children leave less room.
    std::size_t buffer_bytes = 0;

    // ---- can change on every open ----

    // Memory for cached nodes; a small database uses only what it needs. Changed nodes
    // can exceed it until the next checkpoint. Point reads of small values were 1.8
    // times faster with 256 MiB than with 64 MiB, and no faster with 1 GiB.
    std::size_t cache_bytes = 256 * 1024 * 1024;

    // The log is folded into the tree (a checkpoint) when it grows past this.
    // Larger: less rewriting of pages, but more memory, a longer recovery and longer
    // checkpoints. Bytes written per byte stored, for 100 byte values: 13.5 at 4 MiB,
    // 8.4 at 16 MiB, 4.7 at 64 MiB, 4.0 at 128 MiB.
    std::size_t wal_limit_bytes = 64 * 1024 * 1024;

    // true: put and del return only when the write is on disk.
    // false: they return once the OS has it. It survives a crash of the database,
    // but the last moments of writes can be lost if the machine loses power.
    bool sync_writes = true;

    // Small in-memory filters that answer "this leaf does not have that key"
    // without reading the leaf from disk. About 10 bits per key. They matter most for
    // lookups of missing keys when the data is larger than the cache.
    bool bloom_filters = true;

    // Which free page a write takes: false takes the one freed longest ago, true the
    // one freed last. No difference could be measured on an SSD, so it is here to
    // try on other disks.
    bool reuse_newest_first = false;

    // Ready-made shapes by typical value size: "small", "medium" or "large".
    static Options profile(const std::string& name) {
        Options options;
        if (name == "small") {
            options.page_size = 4096;
            options.max_children = 16;
        } else if (name == "large") {
            options.page_size = 32768;
            options.max_children = 64;
        } else if (name != "medium") {
            throw std::invalid_argument("profile must be small, medium or large");
        }
        return options;
    }

    std::size_t max_key_size() const { return std::min<std::size_t>(page_size / 32, 256); }
    std::size_t max_value_size() const { return page_size / 4; }

    std::size_t buffer_limit() const {
        if (buffer_bytes != 0) return buffer_bytes;
        return std::min(page_size / 2, page_size > pivot_area() ? page_size - pivot_area() : 0);
    }

    // Room a full internal node needs besides its buffer: header and counts, child
    // ids, and pivot keys of the largest size.
    std::size_t pivot_area() const { return 40 + max_children * 8 + (max_children - 1) * (4 + max_key_size()); }

    // Throws std::invalid_argument if the shape cannot work.
    void validate() const {
        if (page_size < 4096 || page_size > 65536 || (page_size & (page_size - 1)) != 0) {
            throw std::invalid_argument("page_size must be a power of two from 4096 to 65536");
        }
        if (max_children < 4 || max_children > 512) {
            throw std::invalid_argument("max_children must be from 4 to 512");
        }
        // The largest single message must fit in a buffer, and a full node in a page.
        const std::size_t largest_message = 9 + max_key_size() + max_value_size();
        if (buffer_limit() < largest_message || pivot_area() > page_size || buffer_limit() > page_size - pivot_area()) {
            throw std::invalid_argument(
                "max_children " + std::to_string(max_children) + " with a buffer of " +
                std::to_string(buffer_limit()) + " bytes does not work with a page of " + std::to_string(page_size) +
                " (the buffer must be at least " + std::to_string(largest_message) + ")");
        }
    }
};
