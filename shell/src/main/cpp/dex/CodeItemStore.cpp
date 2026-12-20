//
// Created by luoyesiqiu
//

#include "CodeItemStore.h"

#include <utility>

namespace dpt {
    namespace data {

        namespace {

            // Minimal protobuf wire format reader. The payload is produced by
            // dpt/src/main/proto/code_items.proto, so only varint and
            // length-delimited fields are needed here.
            class ProtoReader {
            public:
                ProtoReader(const uint8_t *data, size_t size) : data_(data), size_(size) {}

                bool readVarint(uint64_t *value) {
                    uint64_t result = 0;
                    int shift = 0;
                    while (shift < 64) {
                        if (pos_ >= size_) {
                            return false;
                        }
                        uint8_t b = data_[pos_++];
                        result |= static_cast<uint64_t>(b & 0x7f) << shift;
                        if ((b & 0x80) == 0) {
                            *value = result;
                            return true;
                        }
                        shift += 7;
                    }
                    return false;
                }

                bool readTag(uint32_t *fieldNumber, uint32_t *wireType) {
                    uint64_t tag = 0;
                    if (!readVarint(&tag) || tag > 0xffffffffULL) {
                        return false;
                    }
                    *fieldNumber = static_cast<uint32_t>(tag >> 3);
                    *wireType = static_cast<uint32_t>(tag & 0x7);
                    return *fieldNumber != 0;
                }

                bool readLengthDelimited(const uint8_t **data, size_t *length) {
                    uint64_t len = 0;
                    if (!readVarint(&len) || len > size_ - pos_) {
                        return false;
                    }
                    *data = data_ + pos_;
                    *length = static_cast<size_t>(len);
                    pos_ += static_cast<size_t>(len);
                    return true;
                }

                bool skipField(uint32_t wireType) {
                    switch (wireType) {
                        case 0: {
                            uint64_t ignored = 0;
                            return readVarint(&ignored);
                        }
                        case 1: {
                            if (size_ - pos_ < 8) {
                                return false;
                            }
                            pos_ += 8;
                            return true;
                        }
                        case 2: {
                            const uint8_t *ignored = nullptr;
                            size_t length = 0;
                            return readLengthDelimited(&ignored, &length);
                        }
                        case 5: {
                            if (size_ - pos_ < 4) {
                                return false;
                            }
                            pos_ += 4;
                            return true;
                        }
                        default:
                            // Groups (3/4) and invalid wire types are not used.
                            return false;
                    }
                }

                bool atEnd() const {
                    return pos_ >= size_;
                }

            private:
                const uint8_t *data_;
                size_t size_;
                size_t pos_ = 0;
            };

            bool parseMethodCode(const uint8_t *data, size_t size,
                                 CodeItemStore::MethodCodeMap *out) {
                ProtoReader reader(data, size);
                uint32_t methodId = 0;
                uint32_t codeOff = 0;
                const uint8_t *encryptedInsns = nullptr;
                size_t encryptedInsnsSize = 0;

                while (!reader.atEnd()) {
                    uint32_t fieldNumber = 0;
                    uint32_t wireType = 0;
                    if (!reader.readTag(&fieldNumber, &wireType)) {
                        return false;
                    }
                    if (fieldNumber == 1 && wireType == 0) {
                        uint64_t value = 0;
                        if (!reader.readVarint(&value) || value > 0xffffffffULL) {
                            return false;
                        }
                        methodId = static_cast<uint32_t>(value);
                    } else if (fieldNumber == 2 && wireType == 0) {
                        uint64_t value = 0;
                        if (!reader.readVarint(&value) || value > 0xffffffffULL) {
                            return false;
                        }
                        codeOff = static_cast<uint32_t>(value);
                    } else if (fieldNumber == 3 && wireType == 2) {
                        if (!reader.readLengthDelimited(&encryptedInsns, &encryptedInsnsSize)) {
                            return false;
                        }
                    } else if (!reader.skipField(wireType)) {
                        return false;
                    }
                }

                if (codeOff != 0) {
                    CodeItemStore::MethodCode methodCode;
                    methodCode.code_off = codeOff;
                    methodCode.encrypted_insns = encryptedInsns;
                    methodCode.encrypted_insns_size = encryptedInsnsSize;
                    (*out)[methodId] = methodCode;
                }
                return true;
            }

            bool parseDexCode(const uint8_t *data, size_t size,
                              uint32_t *dexNoOut, CodeItemStore::MethodCodeMap *out) {
                ProtoReader reader(data, size);
                // proto3 omits default values, so dex_no = 0 has no field on the wire.
                uint32_t dexNo = 0;

                while (!reader.atEnd()) {
                    uint32_t fieldNumber = 0;
                    uint32_t wireType = 0;
                    if (!reader.readTag(&fieldNumber, &wireType)) {
                        return false;
                    }
                    if (fieldNumber == 1 && wireType == 0) {
                        uint64_t value = 0;
                        if (!reader.readVarint(&value) || value > 0xffffffffULL) {
                            return false;
                        }
                        dexNo = static_cast<uint32_t>(value);
                    } else if (fieldNumber == 2 && wireType == 2) {
                        const uint8_t *methodData = nullptr;
                        size_t methodSize = 0;
                        if (!reader.readLengthDelimited(&methodData, &methodSize)) {
                            return false;
                        }
                        if (!parseMethodCode(methodData, methodSize, out)) {
                            return false;
                        }
                    } else if (!reader.skipField(wireType)) {
                        return false;
                    }
                }

                *dexNoOut = dexNo;
                return true;
            }

        } // namespace

        bool CodeItemStore::parse(const uint8_t *data, size_t size) {
            mVersion = 0;
            mDexMap.clear();

            if (data == nullptr || size == 0) {
                return false;
            }

            ProtoReader reader(data, size);
            while (!reader.atEnd()) {
                uint32_t fieldNumber = 0;
                uint32_t wireType = 0;
                if (!reader.readTag(&fieldNumber, &wireType)) {
                    mDexMap.clear();
                    return false;
                }
                if (fieldNumber == 1 && wireType == 0) {
                    uint64_t value = 0;
                    if (!reader.readVarint(&value) || value > 0xffffffffULL) {
                        mDexMap.clear();
                        return false;
                    }
                    mVersion = static_cast<uint32_t>(value);
                } else if (fieldNumber == 2 && wireType == 2) {
                    const uint8_t *dexData = nullptr;
                    size_t dexSize = 0;
                    if (!reader.readLengthDelimited(&dexData, &dexSize)) {
                        mDexMap.clear();
                        return false;
                    }

                    uint32_t dexNo = 0;
                    MethodCodeMap methods;
                    if (!parseDexCode(dexData, dexSize, &dexNo, &methods)) {
                        mDexMap.clear();
                        return false;
                    }
                    mDexMap[dexNo] = std::move(methods);
                } else if (!reader.skipField(wireType)) {
                    mDexMap.clear();
                    return false;
                }
            }
            return true;
        }

        uint32_t CodeItemStore::getVersion() const {
            return mVersion;
        }

        size_t CodeItemStore::getDexCount() const {
            return mDexMap.size();
        }

        const CodeItemStore::MethodCodeMap *CodeItemStore::findDex(uint32_t dexNo) const {
            auto it = mDexMap.find(dexNo);
            if (it == mDexMap.end()) {
                return nullptr;
            }
            return &it->second;
        }

    } // namespace data
} // namespace dpt
