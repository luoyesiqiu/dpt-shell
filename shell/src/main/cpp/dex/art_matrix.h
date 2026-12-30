//
// ART ClassLinker / DexFile support matrix, API 21-36.
//
// Derived from the official AOSP art tags (android-5.0.0_r1 ..
// android-16.0.0_r1), runtime/class_linker.h and
// runtime/dex_file.h (API 21-27) / libdexfile/dex/dex_file.h (API 28+).
//
// Anything outside API 21-36 is unsupported on purpose: hooking an
// unknown ART with a guessed signature or layout corrupts arguments,
// so callers must fail closed instead of falling back to the newest
// known layout.
//
#ifndef DPT_ART_MATRIX_H
#define DPT_ART_MATRIX_H

namespace dpt {
namespace art_matrix {

enum class DefineClassKind {
    kUnsupported,
    // API 21: DefineClass(descriptor, class_loader, dex_file, dex_class_def)
    // No Thread* self, no hash. ClassDef is DexFile::ClassDef.
    kV21,
    // API 22-25: DefineClass(self, descriptor, hash, class_loader,
    // dex_file, dex_class_def), ClassDef is DexFile::ClassDef.
    kV22To25,
    // API 26-35: same argument list, ClassDef moved to dex::ClassDef.
    kV26To35,
    // API 36: DefineClass(self, descriptor, descriptor_length, hash,
    // class_loader, dex_file, dex_class_def).
    kV36,
};

enum class LoadClassKind {
    kUnsupported,
    // API 21: LoadClass(dex_file, dex_class_def, klass, class_loader)
    // No Thread* self. API 22 is not listed: its LoadClass signature
    // could not be verified from the official tag, so the fallback
    // stays disabled there and DefineClass must succeed.
    kV21,
    // API 23-25: LoadClass(self, dex_file, dex_class_def, klass),
    // ClassDef is DexFile::ClassDef.
    kV23To25,
    // API 26-36: same argument list, ClassDef is dex::ClassDef.
    kV26To36,
};

enum class DexFileLayout {
    kUnsupported,
    // API 21-27: begin_, size_, location_, location_checksum_,
    // mem_map_, header_, string/type/field/method/proto ids, class_defs_.
    // No data range, no compact dex. All offsets relative to begin_.
    kV21To27,
    // API 28-33: begin_, size_, data_begin_, data_size_, location_, ...
    // Compact dex exists; data range is the shared-data range.
    kV28To33,
    // API 34: data_begin_/data_size_ replaced by data_ ArrayRef.
    kV34,
    // API 35-36: size_ replaced by unused_size_ (layout preserved for
    // DRM, b/305203031); Size() is header_->file_size_. DEX container
    // format v41 exists; data_ spans the whole container.
    kV35To36,
};

struct Support {
    bool supported = false;
    DefineClassKind define_class = DefineClassKind::kUnsupported;
    LoadClassKind load_class = LoadClassKind::kUnsupported;
    DexFileLayout layout = DexFileLayout::kUnsupported;
    // Exact Itanium-mangled symbols. size_t mangles as 'm' on LP64
    // and 'j' on ILP32, so DefineClass differs per pointer width.
    // LoadClass has no size_t parameter in any era.
    const char *define_symbol_lp64 = nullptr;
    const char *define_symbol_ilp32 = nullptr;
    const char *load_symbol = nullptr;
    // Alternate exact symbols to probe when the primary is absent.
    // API 36 ART mainline/OEM builds ship both DefineClass forms
    // (with and without descriptor_length), so selection there is
    // by symbol presence, not SDK level alone. API 22 LoadClass
    // may be either the API 21 or the API 23 form.
    DefineClassKind define_alt_class = DefineClassKind::kUnsupported;
    const char *define_alt_symbol_lp64 = nullptr;
    const char *define_alt_symbol_ilp32 = nullptr;
    LoadClassKind load_alt_class = LoadClassKind::kUnsupported;
    const char *load_alt_symbol = nullptr;
};

inline Support Select(int api_level) {
    Support s;
    if (api_level < 21 || api_level > 36) {
        return s;
    }
    s.supported = true;

    if (api_level == 21) {
        s.define_class = DefineClassKind::kV21;
        s.define_symbol_lp64 =
                "_ZN3art11ClassLinker11DefineClassEPKcNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS7_8ClassDefE";
        s.define_symbol_ilp32 = s.define_symbol_lp64;
        s.load_class = LoadClassKind::kV21;
        s.load_symbol =
                "_ZN3art11ClassLinker9LoadClassERKNS_7DexFileERKNS1_8ClassDefENS_6HandleINS_6mirror5ClassEEEPNS8_11ClassLoaderE";
    } else if (api_level <= 25) {
        s.define_class = DefineClassKind::kV22To25;
        s.define_symbol_lp64 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcmNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS9_8ClassDefE";
        s.define_symbol_ilp32 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcjNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS9_8ClassDefE";
        s.load_class = LoadClassKind::kV23To25;
        s.load_symbol =
                "_ZN3art11ClassLinker9LoadClassEPNS_6ThreadERKNS_7DexFileERKNS3_8ClassDefENS_6HandleINS_6mirror5ClassEEE";
        if (api_level == 22) {
            s.load_alt_class = LoadClassKind::kV21;
            s.load_alt_symbol =
                    "_ZN3art11ClassLinker9LoadClassERKNS_7DexFileERKNS1_8ClassDefENS_6HandleINS_6mirror5ClassEEEPNS8_11ClassLoaderE";
        }
    } else if (api_level <= 35) {
        s.define_class = DefineClassKind::kV26To35;
        s.define_symbol_lp64 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcmNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS_3dex8ClassDefE";
        s.define_symbol_ilp32 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcjNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS_3dex8ClassDefE";
        s.load_class = LoadClassKind::kV26To36;
        s.load_symbol =
                "_ZN3art11ClassLinker9LoadClassEPNS_6ThreadERKNS_7DexFileERKNS_3dex8ClassDefENS_6HandleINS_6mirror5ClassEEE";
    } else {
        s.define_class = DefineClassKind::kV36;
        s.define_symbol_lp64 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcmmNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS_3dex8ClassDefE";
        s.define_symbol_ilp32 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcjjNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS_3dex8ClassDefE";
        s.load_class = LoadClassKind::kV26To36;
        s.load_symbol =
                "_ZN3art11ClassLinker9LoadClassEPNS_6ThreadERKNS_7DexFileERKNS_3dex8ClassDefENS_6HandleINS_6mirror5ClassEEE";
        s.define_alt_class = DefineClassKind::kV26To35;
        s.define_alt_symbol_lp64 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcmNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS_3dex8ClassDefE";
        s.define_alt_symbol_ilp32 =
                "_ZN3art11ClassLinker11DefineClassEPNS_6ThreadEPKcjNS_6HandleINS_6mirror11ClassLoaderEEERKNS_7DexFileERKNS_3dex8ClassDefE";
    }

    if (api_level <= 27) {
        s.layout = DexFileLayout::kV21To27;
    } else if (api_level <= 33) {
        s.layout = DexFileLayout::kV28To33;
    } else if (api_level == 34) {
        s.layout = DexFileLayout::kV34;
    } else {
        s.layout = DexFileLayout::kV35To36;
    }
    return s;
}

}  // namespace art_matrix
}  // namespace dpt

#endif  // DPT_ART_MATRIX_H
