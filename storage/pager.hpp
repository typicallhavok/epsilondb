#pragma once

#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <system_error>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../codec/node_codec.hpp"

constexpr std::size_t DEFAULT_PAGE_SIZE = 4096;

// A file of fixed-size pages: page `id` starts at byte id * page_size.
class Pager {
public:
    explicit Pager(const std::filesystem::path& path, std::size_t page_size = DEFAULT_PAGE_SIZE)
        : page_size_(page_size), file_(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644)) {
        if (file_ == -1) fail("open");
    }

    Pager(const Pager&) = delete;
    Pager& operator=(const Pager&) = delete;

    ~Pager() {
        ::close(file_);
    }

    Bytes read_page(PageId id) const {
        const off_t start = offset_of(id);
        Bytes page(page_size_);
        std::size_t done = 0;
        while (done < page.size()) {
            const ssize_t count = ::pread(file_, page.data() + done, page.size() - done, start + done);
            if (count == -1 && errno == EINTR) continue;
            if (count == -1) fail("pread");
            if (count == 0) throw std::runtime_error("Page is past the end of the file");
            done += count;
        }
        return page;
    }

    // `bytes` may be shorter than a page; the rest of the page is zeroed.
    void write_page(PageId id, std::span<const std::byte> bytes) {
        if (bytes.size() > page_size_) throw std::runtime_error("Data is larger than a page");
        const off_t start = offset_of(id);
        Bytes page(bytes.begin(), bytes.end());
        page.resize(page_size_);

        std::size_t done = 0;
        while (done < page.size()) {
            const ssize_t count = ::pwrite(file_, page.data() + done, page.size() - done, start + done);
            if (count == -1 && errno == EINTR) continue;
            if (count == -1) fail("pwrite");
            done += count;
        }
    }

    std::size_t page_size() const {
        return page_size_;
    }

    // Number of whole pages in the file; 0 for a new database.
    PageId page_count() const {
        struct stat st;
        if (::fstat(file_, &st) != 0) fail("fstat");
        return static_cast<PageId>(st.st_size) / page_size_;
    }

    // Makes every page written so far durable.
    void sync() {
        if (::fdatasync(file_) != 0) fail("fdatasync");
    }

private:
    [[noreturn]] static void fail(const char* what) {
        throw std::system_error(errno, std::generic_category(), what);
    }

    off_t offset_of(PageId id) const {
        if (id >= std::numeric_limits<off_t>::max() / page_size_) throw std::runtime_error("Page id out of range");
        return static_cast<off_t>(id * page_size_);
    }

    std::size_t page_size_;
    int file_;
};

inline void write_node(Pager& pager, const Node& node) {
    pager.write_page(node.page_id, encode_node(node));
}

inline std::shared_ptr<Node> read_node(const Pager& pager, PageId id) {
    auto node = decode_node(pager.read_page(id));
    if (node->page_id != id) throw std::runtime_error("Page holds a different node");
    return node;
}
