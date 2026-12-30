//
// Created by luoyesiqiu on 2025/11/26.
//

#include "dpt_crypto.h"
#include "aes/aes_whitebox.h"
#include <cstring>

std::vector<uint8_t> hmac_sha256(const uint8_t *key,
                                 size_t key_len,
                                 const uint8_t *input,
                                 size_t input_len) {
    if (key == nullptr || key_len == 0 || input == nullptr || input_len == 0) {
        DLOGE("invalid hmac input");
        return {};
    }

    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md_info == nullptr) {
        DLOGE("mbedtls sha256 unavailable");
        return {};
    }

    std::vector<uint8_t> out(32);
    int ret = mbedtls_md_hmac(md_info, key, key_len, input, input_len, out.data());
    if (ret != 0) {
        DLOGE("hmac-sha256 failed: %d", ret);
        return {};
    }
    return out;
}

std::vector<uint8_t> whitebox_ctr_decrypt(const uint8_t *nonce,
                                          const uint8_t *in,
                                          size_t inlen) {
    if (nonce == nullptr || in == nullptr || inlen == 0) {
        DLOGE("invalid whitebox ctr input");
        return {};
    }

    std::vector<uint8_t> out(inlen);
    dpt_aes_decrypt_ctr(nonce, in, inlen, out.data());
    return out;
}
