#pragma once
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Common::ProtectedFileRead {
// Keep the ordinary direct read. A kernel copy cannot deliver the GPU page
// tracking fault to our user-mode handler. Resume only an EFAULT through a
// bounded host buffer, using ordinary stores to the original destination.
inline size_t Read(FILE* file, void* data, size_t size, bool& bounced) {
    bounced = false;
    if (!size) return 0;
    const size_t got = std::fread(data, 1, size, file);
    if (got == size || !std::ferror(file) || std::feof(file) || errno != EFAULT) return got;
    std::clearerr(file);
    bounced = true;
    constexpr size_t limit = 1u << 20;
    thread_local std::vector<uint8_t> scratch;
    const auto capacity = std::min(limit, size - got);
    if (scratch.size() < capacity) scratch.resize(capacity);
    size_t total = got;
    while (total < size) {
        const size_t request = std::min(capacity, size - total);
        const size_t n = std::fread(scratch.data(), 1, request, file);
        if (n) std::memcpy(static_cast<uint8_t*>(data) + total, scratch.data(), n);
        total += n;
        if (n != request) break;
    }
    return total;
}
}
