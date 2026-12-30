// SPDX-License-Identifier: 0BSD
// Userspace config for the bundled XZ decoder (xz-embedded,
// Lasse Collin). Lets .gnu_debugdata symbol resolution work on
// devices without liblzma.so.
#ifndef XZ_CONFIG_H
#define XZ_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xz.h"

#define XZ_DEC_ANY_CHECK
#define XZ_DEC_X86
#define XZ_DEC_POWERPC
#define XZ_DEC_IA64
#define XZ_DEC_ARM
#define XZ_DEC_ARMTHUMB
#define XZ_DEC_SPARC
#define XZ_DEC_ARM64
#define XZ_DEC_RISCV
#define XZ_DEC_MICROLZMA

static inline uint32_t get_le32(const uint8_t *p) {
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
           ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

#define kmalloc(size, flags) malloc(size)
#define kfree(ptr) free(ptr)
#define GFP_KERNEL 0
#define min_t(type, a, b) ((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#define max_t(type, a, b) ((type)(a) > (type)(b) ? (type)(a) : (type)(b))
#define fallthrough __attribute__((fallthrough))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define vmalloc(size) malloc(size)
#define vfree(ptr) free(ptr)
static inline uint32_t get_unaligned_le32(const uint8_t *p) { return get_le32(p); }
static inline void put_unaligned_le32(uint32_t v, uint8_t *p) {
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}
static inline uint32_t get_unaligned_be32(const uint8_t *p) {
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
           ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}
static inline void put_unaligned_be32(uint32_t v, uint8_t *p) {
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}
#define memeq(a, b, size) (memcmp(a, b, size) == 0)
#define memzero(buf, size) memset(buf, 0, size)

#endif
