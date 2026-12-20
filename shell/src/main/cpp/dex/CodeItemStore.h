//
// Created by luoyesiqiu
//

#ifndef DPT_CODE_ITEM_STORE_H
#define DPT_CODE_ITEM_STORE_H

#include <stdint.h>
#include <stddef.h>
#include <unordered_map>

namespace dpt {
    namespace data {

        /**
         * Runtime view of the protobuf CodeItemStore payload
         * (see dpt/src/main/proto/code_items.proto).
         *
         * For normal methods the encrypted insns stay in place in the dex.
         * Constructors and interface methods cannot be marked native, so their
         * dex insns are replaced with nop and the encrypted original insns are
         * stored in the payload.
         */
        class CodeItemStore {
        public:
            struct MethodCode {
                uint32_t code_off = 0;
                const uint8_t *encrypted_insns = nullptr;
                size_t encrypted_insns_size = 0;
            };

            using MethodCodeMap = std::unordered_map<uint32_t, MethodCode>;

            bool parse(const uint8_t *data, size_t size);

            uint32_t getVersion() const;

            size_t getDexCount() const;

            const MethodCodeMap *findDex(uint32_t dexNo) const;

        private:
            uint32_t mVersion = 0;
            std::unordered_map<uint32_t, MethodCodeMap> mDexMap;
        };

    } // namespace data
} // namespace dpt

#endif //DPT_CODE_ITEM_STORE_H
