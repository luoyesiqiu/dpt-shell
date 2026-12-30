// Host-side tests for the ART support matrix and bounded dex readers.
// Build: g++ -std=c++17 -I shell/src/main/cpp
//   shell/src/test/cpp/art_matrix_test.cpp
//   shell/src/main/cpp/dex/dex_file.cpp -o /tmp/art_matrix_test
#include <cassert>
#include <cstring>
#include <string>

#include "dex/art_matrix.h"
#include "dex/dex_bounds.h"
#include "dex/dex_file.h"

using namespace dpt;

static bool Contains(const char *haystack, const char *needle) {
    return haystack != nullptr && strstr(haystack, needle) != nullptr;
}

int main() {
    using namespace art_matrix;

    // Unsupported outside 21-36, fail closed.
    for (int api : {0, 19, 20, 37, 40, 100}) {
        Support s = Select(api);
        assert(!s.supported);
        assert(s.define_symbol_lp64 == nullptr);
    }
    for (int api = 21; api <= 36; api++) {
        assert(Select(api).supported);
    }

    // DefineClass eras.
    assert(Select(21).define_class == DefineClassKind::kV21);
    assert(!Contains(Select(21).define_symbol_lp64, "Thread"));
    for (int api = 22; api <= 25; api++) {
        assert(Select(api).define_class == DefineClassKind::kV22To25);
        assert(Contains(Select(api).define_symbol_lp64, "NS9_8ClassDefE"));
        assert(Contains(Select(api).define_symbol_lp64, "EPKcm"));
        assert(Contains(Select(api).define_symbol_ilp32, "EPKcj"));
    }
    for (int api = 26; api <= 35; api++) {
        assert(Select(api).define_class == DefineClassKind::kV26To35);
        assert(Contains(Select(api).define_symbol_lp64, "NS_3dex8ClassDefE"));
    }
    assert(Select(36).define_class == DefineClassKind::kV36);
    assert(Contains(Select(36).define_symbol_lp64, "EPKcmm"));
    assert(Contains(Select(36).define_symbol_ilp32, "EPKcjj"));

    // LoadClass eras; API 22 probes both exact forms.
    assert(Select(21).load_class == LoadClassKind::kV21);
    assert(Select(22).load_class == LoadClassKind::kV23To25);
    assert(Select(22).load_alt_class == LoadClassKind::kV21);
    assert(Select(22).load_alt_symbol != nullptr);
    // API 36 probes the pre-descriptor_length form as alternate.
    assert(Select(36).define_alt_class == DefineClassKind::kV26To35);
    assert(Contains(Select(36).define_alt_symbol_lp64, "EPKcm"));
    assert(Contains(Select(36).define_alt_symbol_ilp32, "EPKcj"));
    for (int api = 23; api <= 25; api++) {
        assert(Select(api).load_class == LoadClassKind::kV23To25);
    }
    for (int api = 26; api <= 36; api++) {
        assert(Select(api).load_class == LoadClassKind::kV26To36);
        assert(Contains(Select(api).load_symbol, "NS_3dex8ClassDefE"));
    }

    // DexFile layouts.
    for (int api = 21; api <= 27; api++) {
        assert(Select(api).layout == DexFileLayout::kV21To27);
    }
    for (int api = 28; api <= 33; api++) {
        assert(Select(api).layout == DexFileLayout::kV28To33);
    }
    assert(Select(34).layout == DexFileLayout::kV34);
    assert(Select(35).layout == DexFileLayout::kV35To36);
    assert(Select(36).layout == DexFileLayout::kV35To36);

    // Layout field order: location after data range on 28+, header
    // after location, id tables field/method before proto.
    assert(offsetof(V21_27::DexFile, begin_) < offsetof(V21_27::DexFile, location_));
    assert(offsetof(V28_33::DexFile, data_begin_) < offsetof(V28_33::DexFile, location_));
    assert(offsetof(V34::DexFile, data_) < offsetof(V34::DexFile, location_));
    assert(offsetof(V35_36::DexFile, data_) < offsetof(V35_36::DexFile, location_));
    // AOSP: container_ is at the end of DexFile, after oat_dex_file_;
    // header_ follows location_checksum_ directly. On LP64 with the
    // 24-byte libc++ std::string that puts header_ at offset 72.
#if (defined(__LP64__) || defined(_LP64)) && defined(_LIBCPP_VERSION)
    assert(offsetof(V28_33::DexFile, begin_) == 8);
    assert(offsetof(V28_33::DexFile, location_) == 40);
    assert(offsetof(V28_33::DexFile, header_) == 72);
    assert(offsetof(V28_33::DexFile, class_defs_) == 112);
#endif
    assert(offsetof(V35_36::DexFile, field_ids_) < offsetof(V35_36::DexFile, proto_ids_));
    assert(offsetof(V35_36::DexFile, method_ids_) < offsetof(V35_36::DexFile, proto_ids_));

    // Bounds helpers.
    uint8_t buf[16] = {0};
    assert(dex_bounds::RangeContains(buf, 16, buf + 4, 12));
    assert(!dex_bounds::RangeContains(buf, 16, buf + 4, 13));
    assert(!dex_bounds::RangeContains(buf, 16, buf - 1, 1));
    assert(dex_bounds::OffsetInRange(16, 16, 0));
    assert(!dex_bounds::OffsetInRange(16, 17, 0));

    uint32_t value = 0;
    size_t read = 0;
    const uint8_t ok[] = {0x80, 0x01};  // 128
    assert(dex_bounds::ReadUleb128(ok, ok + 2, &value, &read));
    assert(value == 128 && read == 2);
    const uint8_t truncated[] = {0x80};
    assert(!dex_bounds::ReadUleb128(truncated, truncated + 1, &value, &read));
    const uint8_t overflow[] = {0xff, 0xff, 0xff, 0xff, 0x7f};
    assert(!dex_bounds::ReadUleb128(overflow, overflow + 5, &value, &read));
    const uint8_t max32[] = {0xff, 0xff, 0xff, 0xff, 0x0f};
    assert(dex_bounds::ReadUleb128(max32, max32 + 5, &value, &read));
    assert(value == 0xffffffffu);
    const uint8_t padded[] = {0x80, 0x80, 0x80, 0x80, 0x00};
    assert(dex_bounds::ReadUleb128(padded, padded + 5, &value, &read));
    assert(value == 0 && read == 5);

    size_t length = 0;
    assert(dex_bounds::BoundedStringLength("abc", "abc" + 4, &length));
    assert(length == 3);
    const char no_nul[] = {'a', 'b', 'c'};
    assert(!dex_bounds::BoundedStringLength(no_nul, no_nul + 3, &length));

    // Bounded class_data readers.
    const uint8_t fields[] = {1, 2, 3, 4};
    assert(DexFileUtils::readFieldsBounded(fields, fields + 4, 2, &read));
    assert(read == 4);
    assert(!DexFileUtils::readFieldsBounded(fields, fields + 3, 2, &read));

    const uint8_t methods[] = {5, 1, 0x40, 2, (0x101 & 0x7f) | 0x80, 0x02, 0x80, 0x01};
    dex::ClassDataMethod out[2];
    assert(DexFileUtils::readMethodsBounded(methods, methods + sizeof(methods),
                                            out, 2, &read));
    assert(out[0].method_idx_delta_ == 5 && out[0].code_off_ == 0x40);
    assert(out[1].method_idx_delta_ == 7 && out[1].access_flags_ == 0x101);
    assert(out[1].code_off_ == 128);
    assert(!DexFileUtils::readMethodsBounded(methods, methods + 4, out, 2, &read));

    return 0;
}
