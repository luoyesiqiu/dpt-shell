//
// Created by luoyesiqiu
//
#include "dex_file.h"
#include "dex_bounds.h"

size_t dpt::DexFileUtils::readUleb128(uint8_t const * const data, uint64_t * const val) {
    uint64_t result = 0;
    size_t read = 0;
    for(int i = 0;i < 5;i++){
        uint8_t b = *(data + i);
        uint8_t value =  b & 0x7f;
        result |= (value << (i * 7));
        read++;
        if((b & 0x80) != 0x80){
            break;
        }
    }
    *val = result;
    return read;
}

size_t dpt::DexFileUtils::readFields(uint8_t *data, dpt::dex::ClassDataField *fields, uint64_t count) {
    size_t read = 0;
    uint32_t fieldIndexDelta = 0;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t fieldIndex = 0;
        read += readUleb128(data + read,&fieldIndex);
        fieldIndexDelta += fieldIndex;

        uint64_t accessFlags = 0;
        read += readUleb128(data + read,&accessFlags);
        fields[i].field_idx_delta_ = fieldIndexDelta;
        fields[i].access_flags_ = accessFlags;
    }

    return read;
}

size_t dpt::DexFileUtils::getFieldsSize(uint8_t *data, uint64_t count) {
    size_t read = 0;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t fieldIndex = 0;
        read += readUleb128(data + read, &fieldIndex);

        uint64_t accessFlags = 0;
        read += readUleb128(data + read, &accessFlags);
    }

    return read;
}

size_t dpt::DexFileUtils::readMethods(uint8_t *data, dpt::dex::ClassDataMethod *method, uint64_t count){
    size_t read = 0;
    uint32_t methodIndexDelta = 0;
    for (uint64_t i = 0; i < count; ++i) {
        size_t entryStart = read;

        uint64_t methodIndex = 0;
        read += readUleb128(data + read,&methodIndex);
        methodIndexDelta += methodIndex;

        uint64_t accessFlags = 0;
        read += readUleb128(data + read,&accessFlags);

        uint64_t codeOff = 0;
        read += readUleb128(data + read,&codeOff);

        method[i].method_idx_delta_ = methodIndexDelta;
        method[i].method_idx_diff_ = methodIndex;
        method[i].access_flags_ = accessFlags;
        method[i].code_off_ = codeOff;
        method[i].method_ptr_ = data + entryStart;
        method[i].method_len_ = static_cast<uint32_t>(read - entryStart);
    }

    return read;
}

bool dpt::DexFileUtils::readFieldsBounded(const uint8_t *data, const uint8_t *end,
                                          uint64_t count, size_t *read) {
    size_t offset = 0;
    for (uint64_t i = 0; i < count; ++i) {
        uint32_t value = 0;
        size_t len = 0;
        if (!dex_bounds::ReadUleb128(data + offset, end, &value, &len)) {
            return false;
        }
        offset += len;
        if (!dex_bounds::ReadUleb128(data + offset, end, &value, &len)) {
            return false;
        }
        offset += len;
    }
    *read = offset;
    return true;
}

bool dpt::DexFileUtils::readMethodsBounded(const uint8_t *data, const uint8_t *end,
                                           dpt::dex::ClassDataMethod *method,
                                           uint64_t count, size_t *read) {
    size_t offset = 0;
    uint32_t methodIndexDelta = 0;
    for (uint64_t i = 0; i < count; ++i) {
        size_t entryStart = offset;
        uint32_t methodIndex = 0;
        uint32_t accessFlags = 0;
        uint32_t codeOff = 0;
        size_t len = 0;
        if (!dex_bounds::ReadUleb128(data + offset, end, &methodIndex, &len)) {
            return false;
        }
        offset += len;
        if (!dex_bounds::ReadUleb128(data + offset, end, &accessFlags, &len)) {
            return false;
        }
        offset += len;
        if (!dex_bounds::ReadUleb128(data + offset, end, &codeOff, &len)) {
            return false;
        }
        offset += len;
        if (methodIndex > UINT32_MAX - methodIndexDelta) {
            return false;
        }
        methodIndexDelta += methodIndex;
        method[i].method_idx_delta_ = methodIndexDelta;
        method[i].method_idx_diff_ = methodIndex;
        method[i].access_flags_ = accessFlags;
        method[i].code_off_ = codeOff;
        method[i].method_ptr_ = const_cast<uint8_t *>(data + entryStart);
        method[i].method_len_ = static_cast<uint32_t>(offset - entryStart);
    }
    *read = offset;
    return true;
}
