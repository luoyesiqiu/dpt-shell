//
// Created by luoyesiqiu on 2025/11/26.
//

#ifndef DPT_DPT_CRYPTO_H
#define DPT_DPT_CRYPTO_H

#include <vector>
#include <stdint.h>
#include <stddef.h>
#include <mbedtls/md.h>
#include "common/dpt_log.h"

std::vector<uint8_t> hmac_sha256(const uint8_t *key,
                                 size_t key_len,
                                 const uint8_t *input,
                                 size_t input_len);

std::vector<uint8_t> whitebox_ctr_decrypt(const uint8_t *nonce,
                                          const uint8_t *in,
                                          size_t inlen);
#endif //DPT_DPT_CRYPTO_H
