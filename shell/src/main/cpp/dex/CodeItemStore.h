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
         * Only method_id -> code_off is stored. The method insns remain
         * encrypted in place in the dex file.
         */
        class CodeItemStore {
        public:
            using MethodCodeMap = std::unordered_map<uint32_t, uint32_t>;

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
