//
// Bounded readers for dex structures coming from ART. Every offset,
// count and pointer taken from a DexFile or a dex header is checked
// against the mapped range before it is dereferenced, so a layout
// mismatch or a malformed dex fails closed instead of reading or
// writing outside the mapping.
//
#ifndef DPT_DEX_BOUNDS_H
#define DPT_DEX_BOUNDS_H

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dpt {
namespace dex_bounds {

// True if [ptr, ptr + len) lies inside [base, base + size).
inline bool RangeContains(const void *base, uint64_t size,
                          const void *ptr, uint64_t len) {
    if (base == nullptr || ptr == nullptr) {
        return false;
    }
    uintptr_t b = reinterpret_cast<uintptr_t>(base);
    uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    if (p < b) {
        return false;
    }
    uint64_t off = static_cast<uint64_t>(p - b);
    return off <= size && len <= size - off;
}

// True if [offset, offset + len) lies inside a range of `size` bytes.
inline bool OffsetInRange(uint64_t size, uint64_t offset, uint64_t len) {
    return offset <= size && len <= size - offset;
}

// Read a dex uleb128 (max 5 bytes, 32-bit value) from [ptr, end).
// Rejects truncated, overlong-for-32-bit and overflowing encodings.
// Padded encodings within 5 bytes are accepted, matching ART.
inline bool ReadUleb128(const uint8_t *ptr, const uint8_t *end,
                        uint32_t *value, size_t *read) {
    if (ptr == nullptr || end == nullptr || ptr >= end ||
        value == nullptr || read == nullptr) {
        return false;
    }
    uint64_t result = 0;
    for (int i = 0; i < 5; i++) {
        if (ptr + i >= end) {
            return false;
        }
        uint8_t byte = ptr[i];
        if (i == 4 && (byte & 0x7f) > 0x0f) {
            return false;
        }
        result |= static_cast<uint64_t>(byte & 0x7f) << (7 * i);
        if ((byte & 0x80) == 0) {
            *value = static_cast<uint32_t>(result);
            *read = static_cast<size_t>(i + 1);
            return true;
        }
    }
    return false;
}

// Length of the NUL-terminated string at ptr, bounded by end.
// Returns false if no terminator exists inside the range.
inline bool BoundedStringLength(const char *ptr, const char *end,
                                size_t *length) {
    if (ptr == nullptr || end == nullptr || ptr >= end || length == nullptr) {
        return false;
    }
    const void *nul = memchr(ptr, '\0', static_cast<size_t>(end - ptr));
    if (nul == nullptr) {
        return false;
    }
    *length = static_cast<size_t>(static_cast<const char *>(nul) - ptr);
    return true;
}

}  // namespace dex_bounds
}  // namespace dpt

#endif  // DPT_DEX_BOUNDS_H
