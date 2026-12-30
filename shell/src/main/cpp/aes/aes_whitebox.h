// Copyright 2019 AES WBC Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DPT_AES_WHITEBOX_H_
#define DPT_AES_WHITEBOX_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>

#if defined(__GNUC__) || defined(__clang__)
#define DPT_WHITEBOX_VISIBILITY __attribute__((visibility("hidden")))
#else
#define DPT_WHITEBOX_VISIBILITY
#endif

DPT_WHITEBOX_VISIBILITY void dpt_aes_encrypt_ctr(const uint8_t nonce[16],
    const uint8_t* m, size_t len, uint8_t* c);
DPT_WHITEBOX_VISIBILITY void dpt_aes_decrypt_ctr(const uint8_t nonce[16],
    const uint8_t* c, size_t len, uint8_t* m);

#ifdef __cplusplus
}
#endif

#endif  // DPT_AES_WHITEBOX_H_
