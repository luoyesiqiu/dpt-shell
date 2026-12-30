//
// Created by luoyesiqiu
//

#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>
#include <cstring>
#include <sys/system_properties.h>
#include <unistd.h>
#include <sys/uio.h>
#include <sys/syscall.h>
#include "dex/CodeItemStore.h"
#include "dex/art_matrix.h"
#include "dex/dex_bounds.h"
#include "common/dpt_string.h"
#include "dpt_hook.h"
#include "dpt_risk.h"
#include "dpt_util.h"
#include "bytehook.h"
extern "C" {
#include "external/xz/xz.h"
}

using namespace dpt;

extern data::CodeItemStore g_codeItemStore;
static pthread_mutex_t g_patch_method_mutex = PTHREAD_MUTEX_INITIALIZER;
// Keyed by the physical mapping (dataBegin) plus method index, so
// the same dex shared by several class loaders is decrypted once,
// while a second physical copy gets patched separately.
struct PatchKey {
    uintptr_t dataBegin;
    uint32_t methodIdx;
    bool operator==(const PatchKey &o) const {
        return dataBegin == o.dataBegin && methodIdx == o.methodIdx;
    }
};
struct PatchKeyHash {
    size_t operator()(const PatchKey &k) const {
        return std::hash<uintptr_t>{}(k.dataBegin) ^
               (std::hash<uint32_t>{}(k.methodIdx) << 1);
    }
};
static std::unordered_set<PatchKey, PatchKeyHash> g_patchedMethods;
int g_sdkLevel = 0;
static art_matrix::Support g_artSupport;
static bool g_artHookInstalled = false;
extern ShellConfig g_shell_config;

const char *GetArtLibPath();
const char *GetClassLinkerDefineClassLibPath();

void dpt_hook() {
    bytehook_init(BYTEHOOK_MODE_AUTOMATIC,false);
    g_sdkLevel = android_get_device_api_level();
    g_artSupport = art_matrix::Select(g_sdkLevel);
    DLOGI("sdkLevel=%d, artPath=%s", g_sdkLevel, GetArtLibPath());

    if (!g_artSupport.supported) {
        // Unknown ART: a guessed DefineClass signature or DexFile
        // layout would corrupt arguments or read outside the dex
        // mapping. Protected methods stay nop/native without the
        // hook, so fail closed instead of running unpatched.
        DLOGE("unsupported ART API level: %d", g_sdkLevel);
        dpt_crash();
        return;
    }

    hook_execve();
    hook_mmap();
    hook_write();
    g_artHookInstalled = hook_DefineClass();
    if (!g_artHookInstalled) {
        g_artHookInstalled = hook_LoadClass();
    }
    if (!g_artHookInstalled) {
        DLOGE("cannot install ART class hook for API level: %d", g_sdkLevel);
        dpt_crash();
    }
}

// Resolve the actually-loaded SO path. maps is preferred so Dobby's
// strstr(module.path, image_name) hits the same ELF we parse, not another
// same-named file that merely exists on disk (e.g. art vs art.compatible).
static const char *resolveLibPathCached(const char *so_name,
                                        const char *const *candidates,
                                        size_t candidate_count,
                                        std::string &cached,
                                        bool &resolved) {
    if (resolved) {
        return cached.c_str();
    }

    std::string from_maps = find_so_path(so_name);
    if (!from_maps.empty()) {
        cached = std::move(from_maps);
        resolved = true;
        DLOGI("resolve %s from maps: %s", so_name, cached.c_str());
        return cached.c_str();
    }

    for (size_t i = 0; i < candidate_count; i++) {
        const char *candidate = candidates[i];
        if (candidate == nullptr) {
            continue;
        }
        if (access(candidate, R_OK) == 0) {
            cached.assign(candidate);
            resolved = true;
            DLOGI("resolve %s: %s", so_name, cached.c_str());
            return cached.c_str();
        }
    }

    if (candidate_count > 0 && candidates[0] != nullptr) {
        cached.assign(candidates[0]);
    } else if (so_name != nullptr) {
        cached.assign(so_name);
    } else {
        cached.clear();
    }
    resolved = true;
    DLOGW("resolve %s fallback: %s", so_name, cached.c_str());
    return cached.c_str();
}

const char *GetArtLibPath() {
    // HyperOS/MIUI may ship libart under com.android.art.compatible.
    // Prefer the in-process mapping; cache after first resolve.
    static std::string art_path;
    static bool art_resolved = false;
    if (art_resolved) {
        return art_path.c_str();
    }

    const char *candidates[] = {
            "/apex/com.android.art.compatible/" LIB_DIR "/libart.so",
            "/apex/com.android.art/" LIB_DIR "/libart.so",
            "/apex/com.android.runtime/" LIB_DIR "/libart.so",
            "/system/" LIB_DIR "/libart.so",
    };
    return resolveLibPathCached("libart.so", candidates, ARRAY_LENGTH(candidates),
                                art_path, art_resolved);
}

const char *GetClassLinkerDefineClassLibPath(){
    return GetArtLibPath();
}

// Ranges already made writable, keyed by base address. A second
// physical copy of the same dex (another class loader) has a
// different base and is protected separately.
static std::unordered_set<uintptr_t> g_writableRanges;

static bool protectRange(uint8_t *begin, uint64_t size) {
    if (begin == nullptr || size == 0) {
        return false;
    }
    uintptr_t key = reinterpret_cast<uintptr_t>(begin);
    if (g_writableRanges.find(key) != g_writableRanges.end()) {
        return true;
    }
    if (dpt_mprotect(begin, begin + size, PROT_READ | PROT_WRITE) != 0) {
        DLOGE("mprotect fail, address: %p, size: %llu", begin,
              (unsigned long long) size);
        return false;
    }
    g_writableRanges.insert(key);
    return true;
}

static constexpr uint32_t kCodeItemHeaderSize = 16;
static constexpr uint32_t kAccNative = 0x100;

static uint32_t minUleb128Length(uint32_t value) {
    uint32_t len = 1;
    while (value >= 0x80) {
        value >>= 7;
        len++;
    }
    return len;
}

// Write value as a fixed-width uleb128 of len bytes.
static bool writeUleb128Fixed(uint8_t *ptr, uint32_t len, uint32_t value) {
    if (ptr == nullptr || len == 0 || len > 5) {
        return false;
    }
    if (len < 5 && (value >> (7 * len)) != 0) {
        return false;
    }
    for (uint32_t i = 0; i < len; i++) {
        uint8_t b = static_cast<uint8_t>((value >> (7 * i)) & 0x7f);
        if (i < len - 1) {
            b |= 0x80;
        }
        ptr[i] = b;
    }
    return true;
}

// Encode one encoded_method (method_idx_diff, access_flags, code_off) into
// exactly regionLen bytes using padded uleb128 fields, so the class_data_item
// layout does not shift.
static bool encodeMethodEntry(uint32_t idxDiff,
                              uint32_t accessFlags,
                              uint32_t codeOff,
                              uint32_t regionLen,
                              uint8_t *out) {
    if (out == nullptr || regionLen == 0 || regionLen > 15) {
        return false;
    }
    uint32_t wDiff = minUleb128Length(idxDiff);
    uint32_t wFlags = minUleb128Length(accessFlags);
    uint32_t wCode = minUleb128Length(codeOff);
    uint32_t minTotal = wDiff + wFlags + wCode;
    if (minTotal > regionLen) {
        return false;
    }
    uint32_t extra = regionLen - minTotal;
    while (extra > 0 && wDiff < 5) {
        wDiff++;
        extra--;
    }
    while (extra > 0 && wFlags < 5) {
        wFlags++;
        extra--;
    }
    while (extra > 0 && wCode < 5) {
        wCode++;
        extra--;
    }
    if (extra != 0) {
        return false;
    }
    if (!writeUleb128Fixed(out, wDiff, idxDiff)) {
        return false;
    }
    if (!writeUleb128Fixed(out + wDiff, wFlags, accessFlags)) {
        return false;
    }
    return writeUleb128Fixed(out + wDiff + wFlags, wCode, codeOff);
}

// Per-DexFile metadata resolved from the API-specific DexFile layout
// (see dex/art_matrix.h). ART defines many classes from the same
// DexFile, so caching it avoids rebuilding the location string and
// re-parsing the dex index for every class.
//
// Offset bases, per official libdexfile semantics:
// - standard dex: header offsets (string data, class data, code) are
//   file offsets relative to begin. On API 28+ dataBegin/dataSize is
//   only the header data section (begin + header.data_off_,
//   header.data_size_), not the offset base.
// - compact dex (API 28+): id-table section offsets are relative to
//   begin (the header), all other offsets are relative to dataBegin,
//   the shared-data range.
// - DEX container v41 (API 35+): begin is this dex header inside the
//   container, dataBegin is the container start and header offsets
//   are container-relative, i.e. dataBegin-relative.
// offsetBase/offsetSize below select that base by dex format, so the
// same code path serves every API 21-36 layout era.
struct DexFileInfo {
    uint8_t *begin = nullptr;
    uint64_t dexSize = 0;
    uint8_t *dataBegin = nullptr;
    uint64_t dataSize = 0;
    uint8_t *offsetBase = nullptr;
    uint64_t offsetSize = 0;
    const dex::Header *header = nullptr;
    const dex::StringId *stringIds = nullptr;
    const dex::TypeId *typeIds = nullptr;
    const dex::ClassDef *classDefs = nullptr;
    mutable int dexIndex = 0;
    mutable bool protectedDex = false;
    bool valid = false;
    std::string location;
    uint32_t checksum = 0;
    uint32_t locationChecksum = 0;
    bool signatureMatch = false;
    mutable bool storeMatched = false;
    mutable int storeMatchScore = 0;
    mutable std::string protectedReason;
};

struct DexFileView {
    uint8_t *begin = nullptr;
    uint64_t size = 0;
    uint8_t *dataBegin = nullptr;
    uint64_t dataSize = 0;
    uint8_t *offsetBase = nullptr;
    uint64_t offsetSize = 0;
    const dex::Header *header = nullptr;
    const dex::StringId *stringIds = nullptr;
    const dex::TypeId *typeIds = nullptr;
    const dex::ClassDef *classDefs = nullptr;
    const std::string *location = nullptr;
    uint32_t locationChecksum = 0;
};

static bool readDexFileView(const void *dex_file, DexFileView *view) {
    if (dex_file == nullptr || view == nullptr || !g_artSupport.supported) {
        return false;
    }
    switch (g_artSupport.layout) {
        case art_matrix::DexFileLayout::kV21To27: {
            auto *f = (V21_27::DexFile *) dex_file;
            view->begin = (uint8_t *) f->begin_;
            view->size = f->size_;
            view->dataBegin = view->begin;
            view->dataSize = view->size;
            view->header = f->header_;
            view->stringIds = f->string_ids_;
            view->typeIds = f->type_ids_;
            view->classDefs = f->class_defs_;
            view->location = &f->location_;
            view->locationChecksum = f->location_checksum_;
            break;
        }
        case art_matrix::DexFileLayout::kV28To33: {
            auto *f = (V28_33::DexFile *) dex_file;
            view->begin = (uint8_t *) f->begin_;
            view->size = f->size_;
            view->dataBegin = (uint8_t *) f->data_begin_;
            view->dataSize = f->data_size_;
            view->header = f->header_;
            view->stringIds = f->string_ids_;
            view->typeIds = f->type_ids_;
            view->classDefs = f->class_defs_;
            view->location = &f->location_;
            view->locationChecksum = f->location_checksum_;
            break;
        }
        case art_matrix::DexFileLayout::kV34: {
            auto *f = (V34::DexFile *) dex_file;
            view->begin = (uint8_t *) f->begin_;
            view->size = f->size_;
            view->dataBegin = (uint8_t *) f->data_.array_;
            view->dataSize = f->data_.size_;
            view->header = f->header_;
            view->stringIds = f->string_ids_;
            view->typeIds = f->type_ids_;
            view->classDefs = f->class_defs_;
            view->location = &f->location_;
            view->locationChecksum = f->location_checksum_;
            break;
        }
        case art_matrix::DexFileLayout::kV35To36: {
            auto *f = (V35_36::DexFile *) dex_file;
            view->begin = (uint8_t *) f->begin_;
            // size_ is gone; Size() is header_->file_size_.
            view->size = f->header_ != nullptr ? f->header_->file_size_ : 0;
            view->dataBegin = (uint8_t *) f->data_.array_;
            view->dataSize = f->data_.size_;
            view->header = f->header_;
            view->stringIds = f->string_ids_;
            view->typeIds = f->type_ids_;
            view->classDefs = f->class_defs_;
            view->location = &f->location_;
            view->locationChecksum = f->location_checksum_;
            break;
        }
        default:
            return false;
    }
    if (view->begin == nullptr || view->header == nullptr ||
        view->location == nullptr) {
        return false;
    }
    // MIUI API 33 raw DexFile: size_ word is 0 while data_size_ and
    // header file_size_ carry the real dex size (53007 in tes4 log).
    // A zero size_ must not invalidate an otherwise exact layout.
    if (view->size == 0) {
        view->size = view->header->file_size_ != 0
                ? view->header->file_size_ : view->dataSize;
    }
    if (view->dataSize == 0) {
        view->dataSize = view->size;
    }
    if (view->dataBegin == nullptr) {
        view->dataBegin = view->begin;
    }
    bool compact = memcmp(view->header->magic_, "cdex", 4) == 0;
    if (compact || (view->dataBegin != nullptr &&
                    view->dataBegin < view->begin)) {
        // Compact shared data, or a DEX container whose data range
        // starts before this dex header: offsets are dataBegin-relative.
        view->offsetBase = view->dataBegin;
        view->offsetSize = view->dataSize;
    } else {
        // Standard dex in every era: offsets are begin-relative file
        // offsets. API 28+ dataBegin points at the data section and
        // must not be used as the base.
        view->offsetBase = view->begin;
        view->offsetSize = view->size;
    }
    return view->offsetBase != nullptr && view->offsetSize != 0;
}

// Validate the resolved view against the mapped ranges before any
// field is trusted. A layout mismatch shows up here as an impossible
// magic, size, location length or id-table pointer.
static bool validateDexFileView(const DexFileView &view) {
    if (view.location->size() > 8192) {
        return false;
    }
    if (!dex_bounds::RangeContains(view.begin, view.size, view.header,
                                   sizeof(dex::Header)) &&
        !dex_bounds::RangeContains(view.dataBegin, view.dataSize, view.header,
                                   sizeof(dex::Header))) {
        return false;
    }
    const uint8_t *magic = view.header->magic_;
    bool standard = memcmp(magic, "dex\n", 4) == 0;
    bool compact = memcmp(magic, "cdex", 4) == 0;
    if (!standard && !compact) {
        return false;
    }
    if (view.header->header_size_ < sizeof(dex::Header) ||
        view.header->file_size_ < view.header->header_size_) {
        return false;
    }
    uint64_t mapped = view.size > view.dataSize ? view.size : view.dataSize;
    if (view.header->file_size_ > mapped) {
        return false;
    }
    if (view.dataBegin == nullptr || view.dataSize == 0) {
        return false;
    }
    struct Table { const void *ptr; uint32_t count; size_t elem; };
    const Table tables[] = {
            {view.stringIds, view.header->string_ids_size_, sizeof(dex::StringId)},
            {view.typeIds, view.header->type_ids_size_, sizeof(dex::TypeId)},
            {view.classDefs, view.header->class_defs_size_, sizeof(dex::ClassDef)},
    };
    for (const Table &t : tables) {
        if (t.count == 0) {
            continue;
        }
        uint64_t bytes = static_cast<uint64_t>(t.count) * t.elem;
        if (!dex_bounds::RangeContains(view.begin, view.size, t.ptr, bytes) &&
            !dex_bounds::RangeContains(view.dataBegin, view.dataSize, t.ptr, bytes)) {
            return false;
        }
    }
    return true;
}


// Layout-independent fallback: scan the DexFile object words for a
// pointer to a sane dex header and for the location string, then
// derive every table from header offsets. OEM ART builds have been
// seen where the assumed field layout does not validate (POCO F3 /
// MIUI API 33: patchClass dexInfo=0 on every class), and deriving
// from the header is exact for standard dex regardless of where
// ART keeps begin_/location_ inside the object. All candidate
// dereferences go through process_vm_readv so a garbage word can
// never fault the process.
static bool safeReadMem(const void *addr, void *out, size_t len) {
    struct iovec local { out, len };
    struct iovec remote { const_cast<void *>(addr), len };
    ssize_t n = syscall(__NR_process_vm_readv, getpid(), &local, 1, &remote, 1, 0);
    return n == static_cast<ssize_t>(len);
}

static bool scanDexFileObject(const void *dex_file, DexFileView *view,
                              std::string *locationOut) {
    uintptr_t words[24] = {0};
    if (!safeReadMem(dex_file, words, sizeof(words))) {
        return false;
    }
    const uint8_t *begin = nullptr;
    dex::Header headerCopy;
    for (uintptr_t w : words) {
        if (w < 0x10000 || (w & 3) != 0) continue;
        dex::Header h;
        if (!safeReadMem(reinterpret_cast<const void *>(w), &h, sizeof(h))) {
            continue;
        }
        bool standard = memcmp(h.magic_, "dex\n", 4) == 0;
        bool compact = memcmp(h.magic_, "cdex", 4) == 0;
        if (!standard && !compact) continue;
        if (h.header_size_ < sizeof(dex::Header) ||
            h.file_size_ < h.header_size_ || h.file_size_ > (512u << 20) ||
            h.string_ids_off_ >= h.file_size_ ||
            h.type_ids_off_ >= h.file_size_ ||
            h.class_defs_off_ >= h.file_size_) {
            continue;
        }
        begin = reinterpret_cast<const uint8_t *>(w);
        headerCopy = h;
        break;
    }
    if (begin == nullptr) {
        return false;
    }
    // Location: libc++ std::string is (cap|long-flag, size, ptr) in
    // long form, or (size<<1 | inline bytes) SSO short form. The old
    // scan assumed (ptr, len), which never matches: tes4 raw words
    // 5..7 were 0x61, 0x59, heap-ptr (cap 96, size 89, data ptr).
    std::string best;
    for (size_t i = 0; i + 2 < 24; i++) {
        std::string cand;
        if (words[i] & 1) {
            uintptr_t len = words[i + 1];
            uintptr_t ptr = words[i + 2];
            if (ptr < 0x10000 || len < 4 || len > 8192) continue;
            cand.assign(len, '\0');
            if (!safeReadMem(reinterpret_cast<const void *>(ptr),
                             cand.data(), len)) {
                continue;
            }
        } else {
            // SSO: first byte is size<<1, inline data follows it and
            // spans the rest of the 24-byte object representation.
            size_t len = static_cast<uint8_t>(words[i]) >> 1;
            if (len < 4 || len > 22) continue;
            uint8_t raw[24];
            memcpy(raw, &words[i], sizeof(raw));
            cand.assign(reinterpret_cast<const char *>(raw + 1), len);
        }
        bool printable = true;
        for (char c : cand) {
            if (c < 0x20 || c > 0x7e) { printable = false; break; }
        }
        if (!printable || cand.find('/') == std::string::npos) continue;
        if (cand.find(DEXES_ZIP_NAME) != std::string::npos) {
            best = cand;
            break;
        }
        if (best.empty()) best = cand;
    }
    *locationOut = best;
    bool compact = memcmp(headerCopy.magic_, "cdex", 4) == 0;
    view->begin = const_cast<uint8_t *>(begin);
    view->size = headerCopy.file_size_;
    view->header = reinterpret_cast<const dex::Header *>(begin);
    view->stringIds = reinterpret_cast<const dex::StringId *>(
            begin + headerCopy.string_ids_off_);
    view->typeIds = reinterpret_cast<const dex::TypeId *>(
            begin + headerCopy.type_ids_off_);
    view->classDefs = reinterpret_cast<const dex::ClassDef *>(
            begin + headerCopy.class_defs_off_);
    if (compact) {
        view->dataBegin = const_cast<uint8_t *>(begin + headerCopy.data_off_);
        view->dataSize = headerCopy.data_size_;
        view->offsetBase = view->dataBegin;
        view->offsetSize = view->dataSize;
    } else {
        view->dataBegin = view->begin;
        view->dataSize = view->size;
        view->offsetBase = view->begin;
        view->offsetSize = view->size;
    }
    return true;
}

static void logDexFileRawOnce(const void *dex_file, const char *why) {
    (void) why;
    static std::unordered_set<const void *> logged;
    static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mutex);
    bool first = logged.insert(dex_file).second;
    pthread_mutex_unlock(&mutex);
    if (!first) return;
    uintptr_t words[24] = {0};
    bool ok = safeReadMem(dex_file, words, sizeof(words));
    DLOGW("DexFile raw dump dex_file=%p why=%s read=%d sdk=%d layout=%d",
          dex_file, why, (int) ok, g_sdkLevel,
          (int) g_artSupport.layout);
    if (!ok) return;
    for (int i = 0; i < 24; i += 4) {
        DLOGW("DexFile word[%02d..%02d]=%p %p %p %p", i, i + 3,
              (void *) words[i], (void *) words[i + 1],
              (void *) words[i + 2], (void *) words[i + 3]);
    }
}

static pthread_mutex_t g_dex_info_mutex = PTHREAD_MUTEX_INITIALIZER;
// Entries are never freed so callers can keep using a raw pointer after the
// lock is released. An entry is only replaced if ART reuses the same address
// for a different dex, which does not happen during normal process lifetime.
static std::unordered_map<const void *, DexFileInfo *> g_dexInfoCache;
static thread_local const void *t_lastDexFile = nullptr;
static thread_local const DexFileInfo *t_lastDexInfo = nullptr;

static bool matchesDexFileView(const DexFileInfo *info, const DexFileView &view) {
    return info->begin == view.begin &&
           info->dexSize == view.size &&
           info->dataBegin == view.dataBegin &&
           info->dataSize == view.dataSize &&
           info->offsetBase == view.offsetBase &&
           info->offsetSize == view.offsetSize &&
           info->location == *view.location;
}

static const DexFileInfo *getDexFileInfo(const void *dex_file) {
    DexFileView view;
    std::string scanLocation;
    bool layoutOk = readDexFileView(dex_file, &view) &&
                    validateDexFileView(view);
    if (!layoutOk) {
        DexFileView scanned;
        scanned.location = &scanLocation;
        if (scanDexFileObject(dex_file, &scanned, &scanLocation) &&
            validateDexFileView(scanned)) {
            logDexFileRawOnce(dex_file, "layout view invalid, header scan used");
            DLOGI("DexFile header scan begin=%p size=%llu location=%s",
                  (void *) scanned.begin,
                  (unsigned long long) scanned.size, scanLocation.c_str());
            view = scanned;
            view.location = &scanLocation;
        } else if (!readDexFileView(dex_file, &view)) {
            logDexFileRawOnce(dex_file, "layout view unreadable, scan failed");
            return nullptr;
        } else {
            logDexFileRawOnce(dex_file, "layout view invalid, scan failed");
        }
    }

    // Consecutive DefineClass calls on one thread usually target the same dex.
    if (t_lastDexFile == dex_file && t_lastDexInfo != nullptr &&
        matchesDexFileView(t_lastDexInfo, view)) {
        return t_lastDexInfo;
    }

    DexFileInfo *info = nullptr;
    pthread_mutex_lock(&g_dex_info_mutex);
    auto it = g_dexInfoCache.find(dex_file);
    if (it != g_dexInfoCache.end() && matchesDexFileView(it->second, view)) {
        info = it->second;
    } else {
        info = new DexFileInfo();
        info->begin = view.begin;
        info->dexSize = view.size;
        info->dataBegin = view.dataBegin;
        info->dataSize = view.dataSize;
        info->offsetBase = view.offsetBase;
        info->offsetSize = view.offsetSize;
        info->header = view.header;
        info->stringIds = view.stringIds;
        info->typeIds = view.typeIds;
        info->classDefs = view.classDefs;
        if (view.location->size() <= 8192) {
            info->location = *view.location;
        }
        info->checksum = view.header != nullptr ? view.header->checksum_ : 0;
        info->locationChecksum = view.locationChecksum;
        // Protected detection must not depend on location alone:
        // OEM ART may report an empty/short location. The shell
        // config carries the main dex signature (bytes at dex+9,
        // the packer's getDexSignature convention), which identifies
        // classes.dex exactly; multidex entries are resolved later
        // by sealed-method store matching in patchClass.
        bool locationMatch =
                info->location.rfind(DEXES_ZIP_NAME) != std::string::npos;
        if (view.header != nullptr && g_shell_config.dex_sign.size() >= 40) {
            std::string hex = to_hex(
                    reinterpret_cast<const uint8_t *>(view.header) + 9, 20);
            info->signatureMatch =
                    dpt_strncasecmp(hex.c_str(),
                                    g_shell_config.dex_sign.c_str(), 40) == 0;
        }
        info->protectedDex = locationMatch || info->signatureMatch;
        info->dexIndex = locationMatch ? parse_dex_number(info->location) : 0;
        info->protectedReason = locationMatch ? "location"
                : (info->signatureMatch ? "dex-sign" : "none");
        DLOGI("DexFileInfo begin=%p size=%llu checksum=0x%x locChecksum=0x%x "
              "protected=%d reason=%s dexIndex=%d location=%s",
              (void *) info->begin, (unsigned long long) info->dexSize,
              info->checksum, info->locationChecksum,
              (int) info->protectedDex, info->protectedReason.c_str(),
              info->dexIndex, info->location.c_str());
        info->valid = validateDexFileView(view);
        g_dexInfoCache[dex_file] = info;
    }
    pthread_mutex_unlock(&g_dex_info_mutex);

    t_lastDexFile = dex_file;
    t_lastDexInfo = info;
    return info;
}

DPT_ENCRYPT
ALWAYS_INLINE
int patchMethod(const DexFileInfo *dexInfo,
                 const data::CodeItemStore::MethodCodeMap &methodMap,
                 const dex::ClassDataMethod &method) {

    uint32_t methodIdx = method.method_idx_delta_;
    if (methodIdx >= dexInfo->header->method_ids_size_) {
        DLOGE("method index out of range: %u, method_ids_size = %u",
              methodIdx, dexInfo->header->method_ids_size_);
        return 0;
    }
    auto methodIt = methodMap.find(methodIdx);
    if (methodIt == methodMap.end()) {
        // Abstract/native method or a method that was not protected.
        return 0;
    }

    const auto &methodCode = methodIt->second;
    uint32_t originalCodeOff = methodCode.code_off;
    // Code offsets use the format-selected offset base (see DexFileInfo).
    if (!dex_bounds::OffsetInRange(dexInfo->offsetSize, originalCodeOff,
                                   kCodeItemHeaderSize)) {
        DLOGE("invalid code_off: 0x%x, dataSize = %llu, dexIndex = %d, methodIndex = %u",
              originalCodeOff, (unsigned long long) dexInfo->offsetSize,
              dexInfo->dexIndex, methodIdx);
        return 0;
    }

    auto *dexCodeItem = (dex::CodeItem *)(dexInfo->offsetBase + originalCodeOff);
    uint64_t insnsSize = static_cast<uint64_t>(dexCodeItem->insns_size_in_code_units_) * 2;
    if (insnsSize == 0 ||
        !dex_bounds::OffsetInRange(dexInfo->offsetSize,
                                   originalCodeOff + kCodeItemHeaderSize,
                                   insnsSize)) {
        DLOGE("invalid insns_size: %llu, dataSize = %llu, dexIndex = %d, methodIndex = %u",
              (unsigned long long)insnsSize,
              (unsigned long long) dexInfo->offsetSize, dexInfo->dexIndex, methodIdx);
        return 0;
    }
    // Validate everything before mutating the dex, so a mismatch
    // cannot leave a restored entry pointing at nop/encrypted code.
    if (methodCode.encrypted_insns != nullptr &&
        methodCode.encrypted_insns_size > 0 &&
        methodCode.encrypted_insns_size != insnsSize) {
        DLOGE("encrypted insns size mismatch, methodIndex = %u, expected = %llu, actual = %llu",
              methodIdx, (unsigned long long)insnsSize,
              (unsigned long long)methodCode.encrypted_insns_size);
        return 0;
    }
    if (method.method_ptr_ != nullptr &&
        !dex_bounds::RangeContains(dexInfo->offsetBase, dexInfo->offsetSize,
                                   method.method_ptr_, method.method_len_) &&
        !dex_bounds::RangeContains(dexInfo->begin, dexInfo->dexSize,
                                   method.method_ptr_, method.method_len_)) {
        DLOGE("method entry outside dex mapping, methodIndex = %u", methodIdx);
        return 0;
    }

    PatchKey patchKey{reinterpret_cast<uintptr_t>(dexInfo->offsetBase), methodIdx};
    pthread_mutex_lock(&g_patch_method_mutex);
    if (g_patchedMethods.find(patchKey) != g_patchedMethods.end()) {
        pthread_mutex_unlock(&g_patch_method_mutex);
        return 0;
    }

    // The dex mapping is usually read-only. If it cannot be made
    // writable, do not write and do not mark the method patched.
    if (!protectRange(dexInfo->offsetBase, dexInfo->offsetSize) ||
        !protectRange(dexInfo->begin, dexInfo->dexSize)) {
        pthread_mutex_unlock(&g_patch_method_mutex);
        DLOGE("cannot make dex writable, dexIndex = %d, methodIndex = %u",
              dexInfo->dexIndex, methodIdx);
        return 0;
    }

    // Restore the original access_flags (clear ACC_NATIVE) and code_off in
    // place for normal methods. Constructors and interface methods are not
    // marked native and keep their original entry untouched.
    if ((method.access_flags_ & kAccNative) != 0) {
        uint32_t originalAccessFlags = method.access_flags_ & ~kAccNative;
        uint8_t methodEntry[16];
        if (method.method_ptr_ == nullptr || method.method_len_ > sizeof(methodEntry) ||
            !encodeMethodEntry(method.method_idx_diff_, originalAccessFlags, originalCodeOff,
                               method.method_len_, methodEntry)) {
            pthread_mutex_unlock(&g_patch_method_mutex);
            DLOGE("restore method entry failed, methodIndex = %u, flags = 0x%x, codeOff = 0x%x, len = %u",
                  methodIdx, originalAccessFlags, originalCodeOff, method.method_len_);
            return 0;
        }
        memcpy(method.method_ptr_, methodEntry, method.method_len_);
    }

    auto *realInsnsPtr = (uint8_t *)(dexCodeItem->insns_);
    NLOG("restore method entry and decrypt insns, methodIndex = %u, codeOff = 0x%x, insnsSize = %llu >>> %p",
         methodIdx, originalCodeOff, (unsigned long long)insnsSize, realInsnsPtr);

    uint8_t rc4_key[sizeof(g_shell_config.aes_key) + sizeof(uint32_t)];
    memcpy(rc4_key, g_shell_config.aes_key, sizeof(g_shell_config.aes_key));
    uint32_t methodIndex = methodIdx;
    memcpy(rc4_key + sizeof(g_shell_config.aes_key), &methodIndex, sizeof(methodIndex));

    struct rc4_state state;
    rc4_init(&state, rc4_key, static_cast<int>(sizeof(rc4_key)));
    if (methodCode.encrypted_insns != nullptr && methodCode.encrypted_insns_size > 0) {
        // Constructors and interface methods carry the encrypted original
        // insns in metadata because the dex code item was replaced with nop.
        rc4_crypt(&state, methodCode.encrypted_insns, realInsnsPtr, static_cast<int>(insnsSize));
    } else {
        rc4_crypt(&state, realInsnsPtr, realInsnsPtr, static_cast<int>(insnsSize));
    }

    g_patchedMethods.insert(patchKey);
    pthread_mutex_unlock(&g_patch_method_mutex);
    return 1;
}

// Resolve the class descriptor string from a DexFile + ClassDef, since
// ClassLinker::LoadClass does not pass the descriptor as a parameter.
// Every index and offset is bounds-checked; nullptr on any mismatch.
static const char* getClassDescriptor(const DexFileInfo *dexInfo,
                                      const void* dex_class_def) {
    if (dexInfo == nullptr || !dexInfo->valid || dex_class_def == nullptr) {
        return nullptr;
    }
    const dex::Header *header = dexInfo->header;
    if (!dex_bounds::RangeContains(dexInfo->classDefs,
                                   static_cast<uint64_t>(header->class_defs_size_) *
                                           sizeof(dex::ClassDef),
                                   dex_class_def, sizeof(dex::ClassDef))) {
        return nullptr;
    }
    auto *class_def = (const dex::ClassDef *) dex_class_def;
    if (class_def->class_idx_ >= header->type_ids_size_) {
        return nullptr;
    }
    uint32_t descriptor_idx = dexInfo->typeIds[class_def->class_idx_].descriptor_idx_;
    if (descriptor_idx >= header->string_ids_size_) {
        return nullptr;
    }
    uint32_t string_off = dexInfo->stringIds[descriptor_idx].string_data_off_;
    if (!dex_bounds::OffsetInRange(dexInfo->offsetSize, string_off, 1)) {
        return nullptr;
    }
    const uint8_t *str_data = dexInfo->offsetBase + string_off;
    const uint8_t *end = dexInfo->offsetBase + dexInfo->offsetSize;
    // string_data_item is prefixed with a uleb128 utf16 length; skip it.
    uint32_t utf16_length = 0;
    size_t read = 0;
    if (!dex_bounds::ReadUleb128(str_data, end, &utf16_length, &read)) {
        return nullptr;
    }
    const char *descriptor = (const char *) (str_data + read);
    size_t length = 0;
    if (!dex_bounds::BoundedStringLength(descriptor, (const char *) end, &length) ||
        length == 0 || length > 8192) {
        return nullptr;
    }
    return descriptor;
}

// Location-independent protected-dex resolution. A dex is protected
// when this class carries a sealed method from the code item store:
// either a normal method marked native with code_off cleared whose
// store entry points inside this dex, or a constructor/interface
// method whose code_off equals the store entry, whose insns are all
// nop, and whose encrypted insns size matches the code item. Boot
// dexes do not carry that combination for a store method index.
// Descriptor, class_def range, header checksum and dex size are all
// validated/logged so the match is auditable from the log alone.
static bool resolveProtectedByStore(const DexFileInfo *dexInfo,
                                    const void *dex_class_def,
                                    const char *descriptor) {
    (void) descriptor;
    if (dexInfo == nullptr || !dexInfo->valid || dex_class_def == nullptr ||
        g_codeItemStore.getDexCount() == 0) {
        return false;
    }
    const dex::Header *header = dexInfo->header;
    if (!dex_bounds::RangeContains(
                dexInfo->classDefs,
                static_cast<uint64_t>(header->class_defs_size_) *
                        sizeof(dex::ClassDef),
                dex_class_def, sizeof(dex::ClassDef))) {
        return false;
    }
    auto *class_def = (const dex::ClassDef *) dex_class_def;
    if (class_def->class_data_off_ == 0 ||
        !dex_bounds::OffsetInRange(dexInfo->offsetSize,
                                   class_def->class_data_off_, 4)) {
        return false;
    }
    const uint8_t *class_data = dexInfo->offsetBase + class_def->class_data_off_;
    const uint8_t *end = dexInfo->offsetBase + dexInfo->offsetSize;
    size_t read = 0;
    uint32_t counts[4] = {0, 0, 0, 0};
    for (uint32_t &count : counts) {
        size_t len = 0;
        if (!dex_bounds::ReadUleb128(class_data + read, end, &count, &len)) {
            return false;
        }
        read += len;
    }
    uint64_t remaining = static_cast<uint64_t>(end - (class_data + read));
    if (static_cast<uint64_t>(counts[0]) + counts[1] > remaining / 2 ||
        static_cast<uint64_t>(counts[2]) + counts[3] > remaining / 3 ||
        static_cast<uint64_t>(counts[2]) + counts[3] >
                header->method_ids_size_) {
        return false;
    }
    size_t fieldsRead = 0;
    if (!DexFileUtils::readFieldsBounded(class_data + read, end, counts[0],
                                         &fieldsRead)) return false;
    read += fieldsRead;
    if (!DexFileUtils::readFieldsBounded(class_data + read, end, counts[1],
                                         &fieldsRead)) return false;
    read += fieldsRead;
    std::vector<dex::ClassDataMethod> methods(counts[2] + counts[3]);
    size_t methodsRead = 0;
    if (counts[2] > 0 &&
        !DexFileUtils::readMethodsBounded(class_data + read, end,
                                          methods.data(), counts[2],
                                          &methodsRead)) return false;
    read += methodsRead;
    if (counts[3] > 0 &&
        !DexFileUtils::readMethodsBounded(class_data + read, end,
                                          methods.data() + counts[2],
                                          counts[3], &methodsRead)) return false;

    int bestDex = -1;
    int bestScore = 0;
    bool ambiguous = false;
    for (uint32_t dexNo = 0; dexNo < 64; dexNo++) {
        const auto *map = g_codeItemStore.findDex(dexNo);
        if (map == nullptr) continue;
        int score = 0;
        for (const auto &m : methods) {
            auto it = map->find(m.method_idx_delta_);
            if (it == map->end()) continue;
            const auto &code = it->second;
            if (!dex_bounds::OffsetInRange(dexInfo->offsetSize, code.code_off,
                                           kCodeItemHeaderSize)) {
                continue;
            }
            auto *item = (const dex::CodeItem *)
                    (dexInfo->offsetBase + code.code_off);
            uint64_t insnsSize =
                    static_cast<uint64_t>(item->insns_size_in_code_units_) * 2;
            if (insnsSize == 0 ||
                !dex_bounds::OffsetInRange(
                        dexInfo->offsetSize,
                        code.code_off + kCodeItemHeaderSize, insnsSize)) {
                continue;
            }
            bool sealedNative = (m.access_flags_ & kAccNative) != 0 &&
                                m.code_off_ == 0;
            bool sealedNop = m.code_off_ == code.code_off &&
                             code.encrypted_insns_size == insnsSize;
            if (sealedNop) {
                const uint16_t *insns = item->insns_;
                for (uint64_t i = 0; i < insnsSize / 2; i++) {
                    if (insns[i] != 0) { sealedNop = false; break; }
                }
            }
            if (sealedNative || sealedNop) score++;
        }
        if (score > bestScore) {
            bestScore = score;
            bestDex = static_cast<int>(dexNo);
            ambiguous = false;
        } else if (score == bestScore && score > 0) {
            ambiguous = true;
        }
    }
    if (bestDex < 0 || bestScore == 0 || ambiguous) {
        return false;
    }
    dexInfo->protectedDex = true;
    dexInfo->storeMatched = true;
    dexInfo->storeMatchScore = bestScore;
    dexInfo->dexIndex = bestDex;
    dexInfo->protectedReason = "store-match";
    DLOGI("protected by store-match desc=%s dexIndex=%d score=%d "
          "checksum=0x%x size=%llu class_def=%p location=%s",
          descriptor != nullptr ? descriptor : "(null)", bestDex, bestScore,
          dexInfo->checksum, (unsigned long long) dexInfo->dexSize,
          dex_class_def, dexInfo->location.c_str());
    return true;
}

DPT_ENCRYPT void patchClass(const char* descriptor,
                 const void* dex_file,
                 const void* dex_class_def) {

    if (UNLIKELY(dex_file == nullptr) || dex_class_def == nullptr) {
        return;
    }

    const DexFileInfo *dexInfo = getDexFileInfo(dex_file);
    if (dexInfo != nullptr && !dexInfo->protectedDex) {
        const char *resolved = descriptor != nullptr
                ? descriptor : getClassDescriptor(dexInfo, dex_class_def);
        resolveProtectedByStore(dexInfo, dex_class_def, resolved);
    }
    DLOGI("patchClass desc=%s dex_file=%p class_def=%p dexInfo=%p protected=%d "
          "reason=%s checksum=0x%x size=%llu location=%s",
          descriptor != nullptr ? descriptor : "(null)", dex_file,
          dex_class_def, (void *) dexInfo,
          dexInfo != nullptr ? (int) dexInfo->protectedDex : -1,
          dexInfo != nullptr ? dexInfo->protectedReason.c_str() : "(null)",
          dexInfo != nullptr ? dexInfo->checksum : 0,
          dexInfo != nullptr ? (unsigned long long) dexInfo->dexSize : 0,
          dexInfo != nullptr ? dexInfo->location.c_str() : "(null)");
    if (dexInfo == nullptr || !dexInfo->protectedDex) {
        return;
    }
    if (!dexInfo->valid) {
        // Protected dex whose DexFile view does not validate: the
        // layout assumption is wrong for this ART. Fail closed
        // instead of patching through unchecked pointers.
        DLOGE("invalid DexFile view for protected dex: %s, API %d",
              dexInfo->location.c_str(), g_sdkLevel);
        dpt_crash();
        return;
    }
    if (descriptor == nullptr) {
        descriptor = getClassDescriptor(dexInfo, dex_class_def);
    }

    const char *junkClassName = g_shell_config.junk_class_name.empty()
            ? AY_OBFUSCATE(JUNK_CLASS_FULL_NAME)
            : g_shell_config.junk_class_name.c_str();
    if (descriptor != nullptr && UNLIKELY(dpt_strstr(descriptor, junkClassName) != nullptr)) {
        size_t descriptorLength = dpt_strlen(descriptor);
        if (descriptorLength >= 2) {
            char ch = descriptor[descriptorLength - 2];
            DLOGD("Attempt patch junk class %s ,char is '%c'", descriptor, ch);
            if (isdigit(ch)) {
                DLOGE("Find illegal call, desc: %s!", descriptor);
                dpt_crash();
                return;
            }
        }
    }

    const auto *methodMap = g_codeItemStore.findDex(static_cast<uint32_t>(dexInfo->dexIndex));
    if (methodMap == nullptr) {
        DLOGW("cannot find dex: '%s' in code item store", dexInfo->location.c_str());
        return;
    }

    const dex::Header *header = dexInfo->header;
    if (!dex_bounds::RangeContains(dexInfo->classDefs,
                                   static_cast<uint64_t>(header->class_defs_size_) *
                                           sizeof(dex::ClassDef),
                                   dex_class_def, sizeof(dex::ClassDef))) {
        DLOGE("class_def outside class_defs array: %p", dex_class_def);
        return;
    }
    auto* class_def = (dex::ClassDef *)dex_class_def;
    NLOG("class_desc = '%s', class_idx_ = 0x%x, class data off = 0x%x",
         descriptor != nullptr ? descriptor : "(null)",
         class_def->class_idx_, class_def->class_data_off_);

    if (class_def->class_data_off_ == 0) {
        NLOG("class_def->class_data_off_ is zero");
        return;
    }
    // class_data_off uses the format-selected offset base.
    if (!dex_bounds::OffsetInRange(dexInfo->offsetSize,
                                   class_def->class_data_off_, 4)) {
        DLOGE("class_data_off out of range: 0x%x, dataSize = %llu",
              class_def->class_data_off_,
              (unsigned long long) dexInfo->offsetSize);
        return;
    }
    const uint8_t *class_data = dexInfo->offsetBase + class_def->class_data_off_;
    const uint8_t *end = dexInfo->offsetBase + dexInfo->offsetSize;
    size_t read = 0;
    uint32_t counts[4] = {0, 0, 0, 0};
    for (uint32_t &count : counts) {
        size_t len = 0;
        if (!dex_bounds::ReadUleb128(class_data + read, end, &count, &len)) {
            DLOGE("truncated class_data header");
            return;
        }
        read += len;
    }
    const uint32_t static_fields_size = counts[0];
    const uint32_t instance_fields_size = counts[1];
    const uint32_t direct_methods_size = counts[2];
    const uint32_t virtual_methods_size = counts[3];
    // Each field/method entry needs at least 2/3 bytes, and method
    // counts cannot exceed the method_ids table. Reject impossible
    // counts before allocating anything sized by them.
    uint64_t remaining = static_cast<uint64_t>(end - (class_data + read));
    if (static_cast<uint64_t>(static_fields_size) +
                instance_fields_size > remaining / 2 ||
        static_cast<uint64_t>(direct_methods_size) +
                virtual_methods_size > remaining / 3 ||
        static_cast<uint64_t>(direct_methods_size) +
                virtual_methods_size > header->method_ids_size_) {
        DLOGE("implausible class_data counts: %u %u %u %u",
              static_fields_size, instance_fields_size,
              direct_methods_size, virtual_methods_size);
        return;
    }

    size_t fieldsRead = 0;
    if (!DexFileUtils::readFieldsBounded(class_data + read, end,
                                         static_fields_size, &fieldsRead)) {
        DLOGE("truncated static fields");
        return;
    }
    read += fieldsRead;
    if (!DexFileUtils::readFieldsBounded(class_data + read, end,
                                         instance_fields_size, &fieldsRead)) {
        DLOGE("truncated instance fields");
        return;
    }
    read += fieldsRead;

    // Most classes fit into the stack buffers; larger ones fall back to the heap.
    constexpr uint32_t kStackMethodCount = 64;
    dex::ClassDataMethod directStack[kStackMethodCount];
    dex::ClassDataMethod virtualStack[kStackMethodCount];
    std::vector<dex::ClassDataMethod> directHeap;
    std::vector<dex::ClassDataMethod> virtualHeap;

    dex::ClassDataMethod *directMethods = directStack;
    if (UNLIKELY(direct_methods_size > kStackMethodCount)) {
        directHeap.resize(direct_methods_size);
        directMethods = directHeap.data();
    }
    dex::ClassDataMethod *virtualMethods = virtualStack;
    if (UNLIKELY(virtual_methods_size > kStackMethodCount)) {
        virtualHeap.resize(virtual_methods_size);
        virtualMethods = virtualHeap.data();
    }

    size_t methodsRead = 0;
    if (!DexFileUtils::readMethodsBounded(class_data + read, end, directMethods,
                                          direct_methods_size, &methodsRead)) {
        DLOGE("truncated direct methods");
        return;
    }
    read += methodsRead;
    if (!DexFileUtils::readMethodsBounded(class_data + read, end, virtualMethods,
                                          virtual_methods_size, &methodsRead)) {
        DLOGE("truncated virtual methods");
        return;
    }

    int patched = 0;
    for (uint32_t i = 0; i < direct_methods_size; i++) {
        patched += patchMethod(dexInfo, *methodMap, directMethods[i]);
    }
    for (uint32_t i = 0; i < virtual_methods_size; i++) {
        patched += patchMethod(dexInfo, *methodMap, virtualMethods[i]);
    }
    DLOGI("patchClass done desc=%s dexIndex=%d direct=%u virtual=%u patched=%d",
          descriptor != nullptr ? descriptor : "(null)", dexInfo->dexIndex,
          direct_methods_size, virtual_methods_size, patched);
    (void) patched;
}

// Some OEM builds (MIUI/HyperOS) map more than one libart.so copy
// (e.g. com.android.art and com.android.art.compatible). Hooking only
// the first maps hit can patch a copy the runtime never calls, so
// DefineClass/LoadClass are hooked in every distinct mapped copy and
// the trampoline picks the origin whose mapping contains the return
// address.
struct ArtHookOrigin {
    uintptr_t rangeBegin = 0;
    uintptr_t rangeEnd = 0;
    void *origin = nullptr;
};
static std::vector<ArtHookOrigin> g_defineOrigins;
static std::vector<ArtHookOrigin> g_loadOrigins;

static void *pickOrigin(const std::vector<ArtHookOrigin> &origins, void *ra) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(ra);
    for (const auto &o : origins) {
        if (addr >= o.rangeBegin && addr < o.rangeEnd) {
            return o.origin;
        }
    }
    return origins.empty() ? nullptr : origins[0].origin;
}

struct ArtLibCopy {
    std::string path;
    uintptr_t rangeBegin = 0;
    uintptr_t rangeEnd = 0;
};

static std::vector<ArtLibCopy> collectArtLibCopies() {
    std::vector<ArtLibCopy> copies;
    FILE *fp = fopen("/proc/self/maps", "r");
    if (fp != nullptr) {
        char line[1024];
        while (fgets(line, sizeof(line), fp) != nullptr) {
            unsigned long long start = 0, end = 0, offset = 0;
            char perms[8] = {0};
            char pathname[768] = {0};
            int fields = sscanf(line, "%llx-%llx %7s %llx %*s %*s %767s",
                                &start, &end, perms, &offset, pathname);
            if (fields != 5) {
                continue;
            }
            const char *base = strrchr(pathname, '/');
            base = base != nullptr ? base + 1 : pathname;
            if (strcmp(base, "libart.so") != 0) {
                continue;
            }
            ArtLibCopy *copy = nullptr;
            for (auto &c : copies) {
                if (c.path == pathname) {
                    copy = &c;
                    break;
                }
            }
            if (copy == nullptr) {
                copies.push_back(ArtLibCopy{pathname, 0, 0});
                copy = &copies.back();
            }
            if (copy->rangeBegin == 0 || start < copy->rangeBegin) {
                copy->rangeBegin = static_cast<uintptr_t>(start);
            }
            if (end > copy->rangeEnd) {
                copy->rangeEnd = static_cast<uintptr_t>(end);
            }
        }
        fclose(fp);
    }
    if (copies.empty()) {
        const char *fallback = GetClassLinkerDefineClassLibPath();
        if (fallback != nullptr && fallback[0] != '\0') {
            copies.push_back(ArtLibCopy{fallback, 0, 0});
        }
    }
    for (const auto &c : copies) {
        (void) c;
        DLOGI("libart copy: %s range=%p-%p", c.path.c_str(),
              (void *) c.rangeBegin, (void *) c.rangeEnd);
    }
    return copies;
}

// Trampolines, one per signature era in dex/art_matrix.h. Handle<T>
// and ObjPtr<T> are single-pointer wrappers, so void* matches the
// calling convention; the exact mangled symbol guarantees the
// argument list itself is the one ART exports for this API level.

static void (*g_originLoadClassV21)(void* thiz, const void* dex_file,
                                    const void* dex_class_def,
                                    const void* klass, void* class_loader);
static void (*g_originLoadClass)(void* thiz, const void* self,
                                 const void* dex_file,
                                 const void* dex_class_def,
                                 const void* klass);

DPT_ENCRYPT void LoadClassV21(void* thiz, const void* dex_file,
                              const void* dex_class_def, const void* klass,
                              void* class_loader) {
    auto origin = (decltype(g_originLoadClassV21)) pickOrigin(
            g_loadOrigins, __builtin_return_address(0));
    if (origin == nullptr) {
        origin = g_originLoadClassV21;
    }
    if (LIKELY(origin != nullptr)) {
        patchClass(nullptr, dex_file, dex_class_def);
        origin(thiz, dex_file, dex_class_def, klass, class_loader);
    }
}

DPT_ENCRYPT void LoadClass(void* thiz, const void* self,
                           const void* dex_file, const void* dex_class_def,
                           const void* klass) {
    auto origin = (decltype(g_originLoadClass)) pickOrigin(
            g_loadOrigins, __builtin_return_address(0));
    if (origin == nullptr) {
        origin = g_originLoadClass;
    }
    if (LIKELY(origin != nullptr)) {
        patchClass(nullptr, dex_file, dex_class_def);
        origin(thiz, self, dex_file, dex_class_def, klass);
    }
}

// Bounds-checked symbol resolver for the ART library.
//
// DobbySymbolResolver parses section headers of every mapped file
// with no validation. On devices whose libart.so ships with
// stripped or invalid section headers (seen on POCO F3 / MIUI,
// Android 13) that dereferences garbage e_shoff/e_shstrndx values
// and crashes in elf_ctx_init before the app starts. Resolve from
// PT_DYNAMIC instead: DT_SYMTAB/DT_STRTAB are always present in a
// loadable shared library, and every offset, count and string is
// checked against the mapped file size before use. A section
// .symtab fallback runs only when the section table itself passes
// the same bounds checks, for builds that keep a full symtab but
// do not export the symbol dynamically.

namespace {

#ifdef __LP64__
#define DPT_ELFW(type) Elf64_##type
#else
#define DPT_ELFW(type) Elf32_##type
#endif
#define ElfW(type) DPT_ELFW(type)

bool rangeInFile(uint64_t offset, uint64_t size, uint64_t fileSize) {
    return offset <= fileSize && size <= fileSize - offset;
}

struct ElfFileView {
    const uint8_t *base = nullptr;
    size_t size = 0;
    const ElfW(Ehdr) *ehdr = nullptr;
    const ElfW(Phdr) *phdrs = nullptr;
    size_t phnum = 0;

    bool vaddrToOffset(ElfW(Addr) vaddr, uint64_t need, uint64_t *offset) const {
        for (size_t i = 0; i < phnum; i++) {
            const ElfW(Phdr) &ph = phdrs[i];
            if (ph.p_type != PT_LOAD) {
                continue;
            }
            if (vaddr >= ph.p_vaddr &&
                vaddr - ph.p_vaddr <= ph.p_filesz &&
                need <= ph.p_filesz - (vaddr - ph.p_vaddr)) {
                uint64_t off = ph.p_offset + (vaddr - ph.p_vaddr);
                if (!rangeInFile(off, need, size)) {
                    return false;
                }
                *offset = off;
                return true;
            }
        }
        return false;
    }

    bool vaddrInLoad(ElfW(Addr) vaddr) const {
        for (size_t i = 0; i < phnum; i++) {
            const ElfW(Phdr) &ph = phdrs[i];
            if (ph.p_type == PT_LOAD && vaddr >= ph.p_vaddr &&
                vaddr - ph.p_vaddr < ph.p_memsz) {
                return true;
            }
        }
        return false;
    }
};

bool parseElfHeader(const uint8_t *base, size_t size, ElfFileView *view) {
    if (base == nullptr || size < sizeof(ElfW(Ehdr))) {
        return false;
    }
    const ElfW(Ehdr) *ehdr = reinterpret_cast<const ElfW(Ehdr) *>(base);
    if (memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0) {
        return false;
    }
#ifdef __LP64__
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64) {
        return false;
    }
#else
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS32) {
        return false;
    }
#endif
    if (ehdr->e_phentsize != sizeof(ElfW(Phdr)) || ehdr->e_phnum == 0 ||
        ehdr->e_phnum == PN_XNUM) {
        return false;
    }
    uint64_t phBytes = static_cast<uint64_t>(ehdr->e_phnum) * sizeof(ElfW(Phdr));
    if (!rangeInFile(ehdr->e_phoff, phBytes, size)) {
        return false;
    }
    view->base = base;
    view->size = size;
    view->ehdr = ehdr;
    view->phdrs = reinterpret_cast<const ElfW(Phdr) *>(base + ehdr->e_phoff);
    view->phnum = ehdr->e_phnum;
    return true;
}

// Exact-match scan of one symbol table. symtab/strtab ranges and
// every st_name are validated by the caller / here respectively.
ElfW(Addr) scanSymbolTable(const ElfFileView &view, uint64_t symOffset,
                           uint64_t symCount, uint64_t strOffset,
                           uint64_t strSize, const char *symbol) {
    if (symCount == 0 || symCount > (1u << 24)) {
        return 0;
    }
    if (!rangeInFile(symOffset, symCount * sizeof(ElfW(Sym)), view.size) ||
        !rangeInFile(strOffset, strSize, view.size)) {
        return 0;
    }
    const ElfW(Sym) *syms =
            reinterpret_cast<const ElfW(Sym) *>(view.base + symOffset);
    const char *strtab = reinterpret_cast<const char *>(view.base + strOffset);
    size_t symbolLen = strlen(symbol);
    for (uint64_t i = 0; i < symCount; i++) {
        const ElfW(Sym) &sym = syms[i];
        if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0 ||
            sym.st_name >= strSize) {
            continue;
        }
        const char *name = strtab + sym.st_name;
        uint64_t remaining = strSize - sym.st_name;
        if (remaining <= symbolLen ||
            memchr(name, '\0', remaining) == nullptr) {
            continue;
        }
        if (strcmp(name, symbol) == 0 && view.vaddrInLoad(sym.st_value)) {
            return sym.st_value;
        }
    }
    return 0;
}

uint64_t gnuHashSymbolCount(const ElfFileView &view, uint64_t hashOffset) {
    // Elf32_Word nbuckets, symoffset, bloom_size, bloom_shift;
    // bloom[bloom_size] (ElfW(Addr) each); buckets[nbuckets];
    // chain[] indexed from symoffset.
    if (!rangeInFile(hashOffset, 16, view.size)) {
        return 0;
    }
    const uint32_t *hdr =
            reinterpret_cast<const uint32_t *>(view.base + hashOffset);
    uint32_t nbuckets = hdr[0];
    uint32_t symoffset = hdr[1];
    uint32_t bloomSize = hdr[2];
    if (nbuckets == 0 || nbuckets > (1u << 24) || bloomSize > (1u << 20)) {
        return 0;
    }
    uint64_t bucketsOffset = hashOffset + 16 +
            static_cast<uint64_t>(bloomSize) * sizeof(ElfW(Addr));
    if (!rangeInFile(bucketsOffset,
                     static_cast<uint64_t>(nbuckets) * 4, view.size)) {
        return 0;
    }
    const uint32_t *buckets =
            reinterpret_cast<const uint32_t *>(view.base + bucketsOffset);
    uint32_t maxSym = 0;
    for (uint32_t i = 0; i < nbuckets; i++) {
        if (buckets[i] > maxSym) {
            maxSym = buckets[i];
        }
    }
    if (maxSym < symoffset) {
        return symoffset;
    }
    uint64_t chainOffset = bucketsOffset +
            static_cast<uint64_t>(nbuckets) * 4;
    uint64_t chainIndex = maxSym - symoffset;
    // Walk the chain for the highest bucket, bounded by file size.
    for (uint64_t guard = 0; guard < (1u << 24); guard++) {
        uint64_t entryOffset = chainOffset + (chainIndex + guard) * 4;
        if (!rangeInFile(entryOffset, 4, view.size)) {
            return 0;
        }
        uint32_t value = *reinterpret_cast<const uint32_t *>(
                view.base + entryOffset);
        if ((value & 1u) != 0) {
            return maxSym + guard + 1;
        }
    }
    return 0;
}

ElfW(Addr) resolveFromDynamic(const ElfFileView &view, const char *symbol) {
    const ElfW(Dyn) *dyn = nullptr;
    size_t dynCount = 0;
    for (size_t i = 0; i < view.phnum; i++) {
        const ElfW(Phdr) &ph = view.phdrs[i];
        if (ph.p_type != PT_DYNAMIC) {
            continue;
        }
        if (ph.p_filesz % sizeof(ElfW(Dyn)) != 0 ||
            !rangeInFile(ph.p_offset, ph.p_filesz, view.size)) {
            return 0;
        }
        dyn = reinterpret_cast<const ElfW(Dyn) *>(view.base + ph.p_offset);
        dynCount = ph.p_filesz / sizeof(ElfW(Dyn));
        break;
    }
    if (dyn == nullptr) {
        return 0;
    }
    ElfW(Addr) symtabAddr = 0, strtabAddr = 0, hashAddr = 0, gnuHashAddr = 0;
    uint64_t strSize = 0, symEnt = sizeof(ElfW(Sym));
    for (size_t i = 0; i < dynCount; i++) {
        if (dyn[i].d_tag == DT_NULL) {
            break;
        }
        switch (dyn[i].d_tag) {
            case DT_SYMTAB: symtabAddr = dyn[i].d_un.d_ptr; break;
            case DT_STRTAB: strtabAddr = dyn[i].d_un.d_ptr; break;
            case DT_STRSZ: strSize = dyn[i].d_un.d_val; break;
            case DT_SYMENT: symEnt = dyn[i].d_un.d_val; break;
            case DT_HASH: hashAddr = dyn[i].d_un.d_ptr; break;
            case DT_GNU_HASH: gnuHashAddr = dyn[i].d_un.d_ptr; break;
            default: break;
        }
    }
    if (symtabAddr == 0 || strtabAddr == 0 || strSize == 0 ||
        symEnt != sizeof(ElfW(Sym))) {
        return 0;
    }
    uint64_t symOffset = 0, strOffset = 0;
    if (!view.vaddrToOffset(symtabAddr, sizeof(ElfW(Sym)), &symOffset) ||
        !view.vaddrToOffset(strtabAddr, 1, &strOffset) ||
        !rangeInFile(strOffset, strSize, view.size)) {
        return 0;
    }
    uint64_t symCount = 0;
    if (hashAddr != 0) {
        uint64_t hashOffset = 0;
        if (view.vaddrToOffset(hashAddr, 8, &hashOffset)) {
            // DT_HASH: nbucket, nchain; nchain is the symbol count.
            symCount = reinterpret_cast<const uint32_t *>(
                    view.base + hashOffset)[1];
        }
    }
    if (symCount == 0 && gnuHashAddr != 0) {
        uint64_t gnuHashOffset = 0;
        if (view.vaddrToOffset(gnuHashAddr, 16, &gnuHashOffset)) {
            symCount = gnuHashSymbolCount(view, gnuHashOffset);
        }
    }
    if (symCount == 0) {
        return 0;
    }
    return scanSymbolTable(view, symOffset, symCount, strOffset, strSize,
                           symbol);
}

ElfW(Addr) resolveFromSections(const ElfFileView &view, const char *symbol) {
    const ElfW(Ehdr) *ehdr = view.ehdr;
    if (ehdr->e_shoff == 0 || ehdr->e_shnum == 0 ||
        ehdr->e_shentsize != sizeof(ElfW(Shdr)) ||
        ehdr->e_shstrndx >= ehdr->e_shnum) {
        return 0;
    }
    uint64_t shBytes =
            static_cast<uint64_t>(ehdr->e_shnum) * sizeof(ElfW(Shdr));
    if (!rangeInFile(ehdr->e_shoff, shBytes, view.size)) {
        return 0;
    }
    const ElfW(Shdr) *shdrs =
            reinterpret_cast<const ElfW(Shdr) *>(view.base + ehdr->e_shoff);
    const ElfW(Shdr) &shstr = shdrs[ehdr->e_shstrndx];
    if (shstr.sh_type != SHT_STRTAB ||
        !rangeInFile(shstr.sh_offset, shstr.sh_size, view.size)) {
        return 0;
    }
    const char *shstrtab =
            reinterpret_cast<const char *>(view.base + shstr.sh_offset);
    for (size_t i = 0; i < ehdr->e_shnum; i++) {
        const ElfW(Shdr) &sh = shdrs[i];
        if (sh.sh_type != SHT_SYMTAB || sh.sh_link >= ehdr->e_shnum ||
            sh.sh_entsize != sizeof(ElfW(Sym))) {
            continue;
        }
        const ElfW(Shdr) &strSh = shdrs[sh.sh_link];
        if (strSh.sh_type != SHT_STRTAB ||
            !rangeInFile(sh.sh_offset, sh.sh_size, view.size) ||
            !rangeInFile(strSh.sh_offset, strSh.sh_size, view.size) ||
            sh.sh_name >= shstr.sh_size ||
            memchr(shstrtab + sh.sh_name, '\0',
                   shstr.sh_size - sh.sh_name) == nullptr ||
            strcmp(shstrtab + sh.sh_name, ".symtab") != 0) {
            continue;
        }
        ElfW(Addr) value = scanSymbolTable(
                view, sh.sh_offset, sh.sh_size / sizeof(ElfW(Sym)),
                strSh.sh_offset, strSh.sh_size, symbol);
        if (value != 0) {
            return value;
        }
    }
    return 0;
}

// .gnu_debugdata fallback: XZ-compressed mini ELF with .symtab, present
// in many stripped Android system libraries. Decoded with the bundled
// 0BSD xz-embedded decoder (external/xz) because Android does not ship
// liblzma.so; every range is bounds-checked.
ElfW(Addr) resolveFromDebugData(const ElfFileView &view, const char *symbol) {
    const ElfW(Ehdr) *ehdr = view.ehdr;
    if (ehdr->e_shoff == 0 || ehdr->e_shnum == 0 ||
        ehdr->e_shentsize != sizeof(ElfW(Shdr)) ||
        ehdr->e_shstrndx >= ehdr->e_shnum ||
        !rangeInFile(ehdr->e_shoff,
                     (uint64_t)ehdr->e_shnum * sizeof(ElfW(Shdr)), view.size)) {
        return 0;
    }
    const ElfW(Shdr) *shdrs =
        reinterpret_cast<const ElfW(Shdr) *>(view.base + ehdr->e_shoff);
    const ElfW(Shdr) &shstr = shdrs[ehdr->e_shstrndx];
    if (!rangeInFile(shstr.sh_offset, shstr.sh_size, view.size)) return 0;
    const char *shstrtab =
        reinterpret_cast<const char *>(view.base + shstr.sh_offset);
    const ElfW(Shdr) *debugData = nullptr;
    const ElfW(Shdr) *debugLink = nullptr;
    for (size_t i = 0; i < ehdr->e_shnum; i++) {
        const ElfW(Shdr) &sh = shdrs[i];
        if (sh.sh_name >= shstr.sh_size ||
            memchr(shstrtab + sh.sh_name, '\0', shstr.sh_size - sh.sh_name) == nullptr) {
            continue;
        }
        if (strcmp(shstrtab + sh.sh_name, ".gnu_debugdata") == 0) debugData = &sh;
        if (strcmp(shstrtab + sh.sh_name, ".gnu_debuglink") == 0) debugLink = &sh;
    }
    if (debugLink != nullptr && rangeInFile(debugLink->sh_offset, debugLink->sh_size, view.size)) {
        DLOGI("gnu_debuglink present size=%llu", (unsigned long long)debugLink->sh_size);
    }
    if (debugData == nullptr ||
        !rangeInFile(debugData->sh_offset, debugData->sh_size, view.size) ||
        debugData->sh_size == 0 || debugData->sh_size > (64u << 20)) {
        return 0;
    }
    size_t outCap = (size_t)debugData->sh_size * 20 + (1u << 20);
    if (outCap > (256u << 20)) outCap = 256u << 20;
    std::vector<uint8_t> out(outCap);
    xz_crc32_init();
    struct xz_dec *dec = xz_dec_init(XZ_DYNALLOC, 64u << 20);
    if (dec == nullptr) return 0;
    struct xz_buf buf;
    buf.in = view.base + debugData->sh_offset;
    buf.in_pos = 0;
    buf.in_size = (size_t)debugData->sh_size;
    buf.out = out.data();
    buf.out_pos = 0;
    buf.out_size = outCap;
    enum xz_ret ret = xz_dec_run(dec, &buf);
    if (ret == XZ_UNSUPPORTED_CHECK) {
        // Check type not verified by xz-embedded; decoding continues.
        ret = xz_dec_run(dec, &buf);
    }
    xz_dec_end(dec);
    DLOGI("gnu_debugdata xz ret=%d in=%zu/%llu out=%zu", (int) ret, buf.in_pos,
          (unsigned long long)debugData->sh_size, buf.out_pos);
    if (ret != XZ_STREAM_END || buf.out_pos == 0) return 0;
    ElfFileView mini;
    if (!parseElfHeader(out.data(), buf.out_pos, &mini)) return 0;
    ElfW(Addr) value = resolveFromSections(mini, symbol);
    if (value == 0) value = resolveFromDynamic(mini, symbol);
    return value;
}

uintptr_t moduleLoadBase(const char *path) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (fp == nullptr) {
        return 0;
    }
    uintptr_t best = 0;
    char line[1024];
    while (fgets(line, sizeof(line), fp) != nullptr) {
        unsigned long long start = 0, end = 0, offset = 0;
        char perms[8] = {0};
        char pathname[768] = {0};
        int fields = sscanf(line, "%llx-%llx %7s %llx %*s %*s %767s",
                            &start, &end, perms, &offset, pathname);
        if (fields != 5 || strcmp(pathname, path) != 0) {
            continue;
        }
        uintptr_t base = static_cast<uintptr_t>(start - offset);
        if (best == 0 || base < best) {
            best = base;
        }
    }
    fclose(fp);
    return best;
}

void *resolveSymbolInLibrary(const char *path, const char *symbol) {
    if (path == nullptr || symbol == nullptr) {
        return nullptr;
    }
    // Fast path when the symbol is exported dynamically.
    void *handle = dlopen(path, RTLD_NOW | RTLD_NOLOAD);
    if (handle != nullptr) {
        void *address = dlsym(handle, symbol);
        dlclose(handle);
        if (address != nullptr) {
            return address;
        }
    }
    uintptr_t loadBase = moduleLoadBase(path);
    if (loadBase == 0) {
        DLOGE("resolve %s: %s not mapped", symbol, path);
        return nullptr;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        DLOGE("resolve %s: open %s failed", symbol, path);
        return nullptr;
    }
    struct stat st;
    void *address = nullptr;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        size_t fileSize = static_cast<size_t>(st.st_size);
        void *mapped = mmap(nullptr, fileSize, PROT_READ, MAP_PRIVATE, fd, 0);
        if (mapped != MAP_FAILED) {
            ElfFileView view;
            if (parseElfHeader(static_cast<const uint8_t *>(mapped),
                               fileSize, &view)) {
                ElfW(Addr) value = resolveFromDynamic(view, symbol);
                if (value == 0) {
                    value = resolveFromSections(view, symbol);
                }
                if (value == 0) {
                    value = resolveFromDebugData(view, symbol);
                }
                if (value != 0) {
                    address = reinterpret_cast<void *>(loadBase + value);
                }
            } else {
                DLOGE("resolve %s: invalid ELF header in %s", symbol, path);
            }
            munmap(mapped, fileSize);
        }
    }
    close(fd);
    return address;
}

}  // namespace


static void* resolveExactSymbolIn(const char *path, const char *symbol) {
    if (path == nullptr || symbol == nullptr) {
        return nullptr;
    }
    void *address = resolveSymbolInLibrary(path, symbol);
    DLOGI("resolve %s in %s: %p", symbol, path, address);
    return address;
}

DPT_ENCRYPT bool hook_LoadClass() {
    bool hooked = false;
    for (const auto &copy : collectArtLibCopies()) {
        void *address = resolveExactSymbolIn(copy.path.c_str(),
                                             g_artSupport.load_symbol);
        art_matrix::LoadClassKind kind = g_artSupport.load_class;
        if (address == nullptr && g_artSupport.load_alt_symbol != nullptr) {
            address = resolveExactSymbolIn(copy.path.c_str(),
                                           g_artSupport.load_alt_symbol);
            kind = g_artSupport.load_alt_class;
        }
        if (address == nullptr) {
            DLOGE("LoadClass symbol not found in %s for API %d",
                  copy.path.c_str(), g_sdkLevel);
            continue;
        }
        void *origin = nullptr;
        int hookResult;
        if (kind == art_matrix::LoadClassKind::kV21) {
            hookResult = DobbyHook(address, (dobby_dummy_func_t) LoadClassV21,
                                   (dobby_dummy_func_t *) &origin);
            if (g_originLoadClassV21 == nullptr) {
                g_originLoadClassV21 = (decltype(g_originLoadClassV21)) origin;
            }
        } else {
            hookResult = DobbyHook(address, (dobby_dummy_func_t) LoadClass,
                                   (dobby_dummy_func_t *) &origin);
            if (g_originLoadClass == nullptr) {
                g_originLoadClass = (decltype(g_originLoadClass)) origin;
            }
        }
        DLOGI("hook_LoadClass %s addr=%p origin=%p result=%d",
              copy.path.c_str(), address, origin, hookResult);
        if (hookResult == 0 && origin != nullptr) {
            g_loadOrigins.push_back(
                    ArtHookOrigin{copy.rangeBegin, copy.rangeEnd, origin});
            hooked = true;
        }
    }
    return hooked;
}

static void* (*g_originDefineClassV21)(void* thiz, const char* descriptor,
                                       void* class_loader,
                                       const void* dex_file,
                                       const void* dex_class_def);
static void* (*g_originDefineClass)(void* thiz, void* self,
                                    const char* descriptor, size_t hash,
                                    void* class_loader,
                                    const void* dex_file,
                                    const void* dex_class_def);
static void* (*g_originDefineClassV36)(void* thiz, void* self,
                                       const char* descriptor,
                                       size_t descriptor_length, size_t hash,
                                       void* class_loader,
                                       const void* dex_file,
                                       const void* dex_class_def);

DPT_ENCRYPT void *DefineClassV21(void* thiz, const char* descriptor,
                                 void* class_loader, const void* dex_file,
                                 const void* dex_class_def) {
    auto origin = (decltype(g_originDefineClassV21)) pickOrigin(
            g_defineOrigins, __builtin_return_address(0));
    if (origin == nullptr) {
        origin = g_originDefineClassV21;
    }
    if (LIKELY(origin != nullptr)) {
        patchClass(descriptor, dex_file, dex_class_def);
        return origin(thiz, descriptor, class_loader, dex_file, dex_class_def);
    }
    return nullptr;
}

DPT_ENCRYPT void *DefineClass(void* thiz, void* self,
                              const char* descriptor, size_t hash,
                              void* class_loader, const void* dex_file,
                              const void* dex_class_def) {
    auto origin = (decltype(g_originDefineClass)) pickOrigin(
            g_defineOrigins, __builtin_return_address(0));
    if (origin == nullptr) {
        origin = g_originDefineClass;
    }
    if (LIKELY(origin != nullptr)) {
        patchClass(descriptor, dex_file, dex_class_def);
        return origin(thiz, self, descriptor, hash, class_loader, dex_file,
                      dex_class_def);
    }
    return nullptr;
}

DPT_ENCRYPT void *DefineClassV36(void* thiz, void* self,
                                 const char* descriptor,
                                 size_t descriptor_length, size_t hash,
                                 void* class_loader, const void* dex_file,
                                 const void* dex_class_def) {
    auto origin = (decltype(g_originDefineClassV36)) pickOrigin(
            g_defineOrigins, __builtin_return_address(0));
    if (origin == nullptr) {
        origin = g_originDefineClassV36;
    }
    if (LIKELY(origin != nullptr)) {
        patchClass(descriptor, dex_file, dex_class_def);
        return origin(thiz, self, descriptor, descriptor_length, hash,
                      class_loader, dex_file, dex_class_def);
    }
    return nullptr;
}

DPT_ENCRYPT bool hook_DefineClass() {
#ifdef __LP64__
    const char *symbol = g_artSupport.define_symbol_lp64;
    const char *altSymbol = g_artSupport.define_alt_symbol_lp64;
#else
    const char *symbol = g_artSupport.define_symbol_ilp32;
    const char *altSymbol = g_artSupport.define_alt_symbol_ilp32;
#endif
    bool hooked = false;
    for (const auto &copy : collectArtLibCopies()) {
        void *address = resolveExactSymbolIn(copy.path.c_str(), symbol);
        art_matrix::DefineClassKind kind = g_artSupport.define_class;
        if (address == nullptr && altSymbol != nullptr) {
            // API 36 ART mainline/OEM variation: both DefineClass forms
            // exist on SDK 36 devices, select by symbol presence.
            address = resolveExactSymbolIn(copy.path.c_str(), altSymbol);
            kind = g_artSupport.define_alt_class;
        }
        if (address == nullptr) {
            DLOGE("DefineClass symbol not found in %s for API %d",
                  copy.path.c_str(), g_sdkLevel);
            continue;
        }
        void *origin = nullptr;
        int hookResult;
        switch (kind) {
            case art_matrix::DefineClassKind::kV21:
                hookResult = DobbyHook(address,
                                       (dobby_dummy_func_t) DefineClassV21,
                                       (dobby_dummy_func_t *) &origin);
                if (g_originDefineClassV21 == nullptr) {
                    g_originDefineClassV21 =
                            (decltype(g_originDefineClassV21)) origin;
                }
                break;
            case art_matrix::DefineClassKind::kV36:
                hookResult = DobbyHook(address,
                                       (dobby_dummy_func_t) DefineClassV36,
                                       (dobby_dummy_func_t *) &origin);
                if (g_originDefineClassV36 == nullptr) {
                    g_originDefineClassV36 =
                            (decltype(g_originDefineClassV36)) origin;
                }
                break;
            default:
                hookResult = DobbyHook(address,
                                       (dobby_dummy_func_t) DefineClass,
                                       (dobby_dummy_func_t *) &origin);
                if (g_originDefineClass == nullptr) {
                    g_originDefineClass =
                            (decltype(g_originDefineClass)) origin;
                }
                break;
        }
        DLOGI("hook_DefineClass %s addr=%p origin=%p result=%d",
              copy.path.c_str(), address, origin, hookResult);
        if (hookResult == 0 && origin != nullptr) {
            g_defineOrigins.push_back(
                    ArtHookOrigin{copy.rangeBegin, copy.rangeEnd, origin});
            hooked = true;
        }
    }
    return hooked;
}

const char *getArtLibName() {
    if (g_sdkLevel >= 29) {
        return "libartbase.so";
    }
    return "libart.so";
}

DPT_ENCRYPT void* fake_mmap(void* __addr, size_t __size, int __prot, int __flags, int __fd, off_t __offset){
    BYTEHOOK_STACK_SCOPE();

    int prot = __prot;
    int hasRead = (__prot & PROT_READ) == PROT_READ;
    int hasWrite = (__prot & PROT_WRITE) == PROT_WRITE;

    char fd_path[256] = {0};
    dpt_readlink(__fd,fd_path, ARRAY_LENGTH(fd_path));

    std::string fd_path_str = fd_path;
    if(checkWebViewInFilename(fd_path_str)) {
        DLOGW("link path: %s, no need to change prot",fd_path);
        goto tail;
    }

    if(hasRead && !hasWrite) {
        prot = prot | PROT_WRITE;
        DLOGD("append write flag fd = %d, size = %zu, prot = %d, flag = %d",__fd,__size, prot,__flags);
    }

    if(g_sdkLevel == 30){
        if(strstr(fd_path,"base.vdex") != nullptr){
            DLOGE("want to mmap base.vdex");
            __flags = 0;
        }
    }
    tail:
    void *addr = BYTEHOOK_CALL_PREV(fake_mmap,__addr,  __size, prot,  __flags,  __fd,  __offset);
    return addr;
}

DPT_ENCRYPT void hook_mmap(){
    bytehook_stub_t stub = bytehook_hook_single(
            getArtLibName(),
            "libc.so",
            "mmap",
            (void*)fake_mmap,
            nullptr,
            nullptr);
    if(stub != nullptr){
        DLOGD("mmap hook success!");
    }
    else {
        DLOGE("mmap hook fail!");
    }
}

DPT_ENCRYPT int fake_execve(const char *pathname, char *const argv[], char *const envp[]) {
    BYTEHOOK_STACK_SCOPE();
    DLOGD("execve hooked: %s", pathname);
    if (strstr(pathname, "dex2oat") != nullptr) {
        DLOGD("execve blocked: %s", pathname);
        errno = EACCES;
        return -1;
    }
    return BYTEHOOK_CALL_PREV(fake_execve, pathname, argv, envp);
}

DPT_ENCRYPT ssize_t fake_write(int fd, const void *const buf, size_t count) {
    BYTEHOOK_STACK_SCOPE();

    if(buf != nullptr && count > 0x70) {
        uint8_t dex_magic[] = {0x64, 0x65, 0x78, 0x0a};

        if (UNLIKELY(dpt_memcmp(buf, dex_magic, 4) == 0)) {

            std::string hex = to_hex((uint8_t *) buf + 9, 20);
            DLOGD("dex sign: %s", hex.c_str());
            if (dpt_strncasecmp(hex.c_str(), g_shell_config.dex_sign.c_str(), 40) == 0) {
                dpt_crash();
            }
        }
    }

    return BYTEHOOK_CALL_PREV(fake_write, fd, buf, count);
}


DPT_ENCRYPT void hook_execve(){
    bytehook_stub_t stub = bytehook_hook_single(
            getArtLibName(),
            "libc.so",
            "execve",
            (void *) fake_execve,
            nullptr,
            nullptr);
    if (stub != nullptr) {
        DLOGD("execve hook success!");
    }
    else {
        DLOGE("execve hook fail!");
    }
}


DPT_ENCRYPT void hook_write(){
    bytehook_stub_t stub = bytehook_hook_all(
            "libc.so",
            "write",
            (void *) fake_write,
            nullptr,
            nullptr);
    if (stub != nullptr) {
        DLOGD("write hook success!");
    }
    else {
        DLOGE("write hook fail!");
    }
}
