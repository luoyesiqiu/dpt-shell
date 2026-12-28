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
#include "dex/CodeItemStore.h"
#include "dex/art_matrix.h"
#include "dex/dex_bounds.h"
#include "common/dpt_string.h"
#include "dpt_hook.h"
#include "dpt_risk.h"
#include "dpt_util.h"
#include "bytehook.h"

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
// - standard dex: dataBegin == begin, every offset is begin-relative.
// - compact dex (API 28+): id-table section offsets are relative to
//   begin (the header), all other offsets (string data, class data,
//   code) are relative to dataBegin, the shared-data range.
// - DEX container v41 (API 35+): begin is this dex header inside the
//   container, dataBegin is the container start and header offsets
//   are container-relative, i.e. dataBegin-relative.
struct DexFileInfo {
    uint8_t *begin = nullptr;
    uint64_t dexSize = 0;
    uint8_t *dataBegin = nullptr;
    uint64_t dataSize = 0;
    const dex::Header *header = nullptr;
    const dex::StringId *stringIds = nullptr;
    const dex::TypeId *typeIds = nullptr;
    const dex::ClassDef *classDefs = nullptr;
    int dexIndex = 0;
    bool protectedDex = false;
    bool valid = false;
    std::string location;
};

struct DexFileView {
    uint8_t *begin = nullptr;
    uint64_t size = 0;
    uint8_t *dataBegin = nullptr;
    uint64_t dataSize = 0;
    const dex::Header *header = nullptr;
    const dex::StringId *stringIds = nullptr;
    const dex::TypeId *typeIds = nullptr;
    const dex::ClassDef *classDefs = nullptr;
    const std::string *location = nullptr;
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
            break;
        }
        default:
            return false;
    }
    return view->begin != nullptr && view->header != nullptr &&
           view->location != nullptr;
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
           info->location == *view.location;
}

static const DexFileInfo *getDexFileInfo(const void *dex_file) {
    DexFileView view;
    if (!readDexFileView(dex_file, &view)) {
        return nullptr;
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
        info->header = view.header;
        info->stringIds = view.stringIds;
        info->typeIds = view.typeIds;
        info->classDefs = view.classDefs;
        if (view.location->size() <= 8192) {
            info->location = *view.location;
        }
        info->protectedDex = info->location.rfind(DEXES_ZIP_NAME) != std::string::npos;
        info->dexIndex = info->protectedDex ? parse_dex_number(info->location) : 0;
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
void patchMethod(const DexFileInfo *dexInfo,
                 const data::CodeItemStore::MethodCodeMap &methodMap,
                 const dex::ClassDataMethod &method) {

    uint32_t methodIdx = method.method_idx_delta_;
    if (methodIdx >= dexInfo->header->method_ids_size_) {
        DLOGE("method index out of range: %u, method_ids_size = %u",
              methodIdx, dexInfo->header->method_ids_size_);
        return;
    }
    auto methodIt = methodMap.find(methodIdx);
    if (methodIt == methodMap.end()) {
        // Abstract/native method or a method that was not protected.
        return;
    }

    const auto &methodCode = methodIt->second;
    uint32_t originalCodeOff = methodCode.code_off;
    // Code offsets are dataBegin-relative (see DexFileInfo). For the
    // standard dex this packer emits, dataBegin == begin.
    if (!dex_bounds::OffsetInRange(dexInfo->dataSize, originalCodeOff,
                                   kCodeItemHeaderSize)) {
        DLOGE("invalid code_off: 0x%x, dataSize = %llu, dexIndex = %d, methodIndex = %u",
              originalCodeOff, (unsigned long long) dexInfo->dataSize,
              dexInfo->dexIndex, methodIdx);
        return;
    }

    auto *dexCodeItem = (dex::CodeItem *)(dexInfo->dataBegin + originalCodeOff);
    uint64_t insnsSize = static_cast<uint64_t>(dexCodeItem->insns_size_in_code_units_) * 2;
    if (insnsSize == 0 ||
        !dex_bounds::OffsetInRange(dexInfo->dataSize,
                                   originalCodeOff + kCodeItemHeaderSize,
                                   insnsSize)) {
        DLOGE("invalid insns_size: %llu, dataSize = %llu, dexIndex = %d, methodIndex = %u",
              (unsigned long long)insnsSize,
              (unsigned long long) dexInfo->dataSize, dexInfo->dexIndex, methodIdx);
        return;
    }
    // Validate everything before mutating the dex, so a mismatch
    // cannot leave a restored entry pointing at nop/encrypted code.
    if (methodCode.encrypted_insns != nullptr &&
        methodCode.encrypted_insns_size > 0 &&
        methodCode.encrypted_insns_size != insnsSize) {
        DLOGE("encrypted insns size mismatch, methodIndex = %u, expected = %llu, actual = %llu",
              methodIdx, (unsigned long long)insnsSize,
              (unsigned long long)methodCode.encrypted_insns_size);
        return;
    }
    if (method.method_ptr_ != nullptr &&
        !dex_bounds::RangeContains(dexInfo->dataBegin, dexInfo->dataSize,
                                   method.method_ptr_, method.method_len_) &&
        !dex_bounds::RangeContains(dexInfo->begin, dexInfo->dexSize,
                                   method.method_ptr_, method.method_len_)) {
        DLOGE("method entry outside dex mapping, methodIndex = %u", methodIdx);
        return;
    }

    PatchKey patchKey{reinterpret_cast<uintptr_t>(dexInfo->dataBegin), methodIdx};
    pthread_mutex_lock(&g_patch_method_mutex);
    if (g_patchedMethods.find(patchKey) != g_patchedMethods.end()) {
        pthread_mutex_unlock(&g_patch_method_mutex);
        return;
    }

    // The dex mapping is usually read-only. If it cannot be made
    // writable, do not write and do not mark the method patched.
    if (!protectRange(dexInfo->dataBegin, dexInfo->dataSize) ||
        !protectRange(dexInfo->begin, dexInfo->dexSize)) {
        pthread_mutex_unlock(&g_patch_method_mutex);
        DLOGE("cannot make dex writable, dexIndex = %d, methodIndex = %u",
              dexInfo->dexIndex, methodIdx);
        return;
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
            return;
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
    if (!dex_bounds::OffsetInRange(dexInfo->dataSize, string_off, 1)) {
        return nullptr;
    }
    const uint8_t *str_data = dexInfo->dataBegin + string_off;
    const uint8_t *end = dexInfo->dataBegin + dexInfo->dataSize;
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

DPT_ENCRYPT void patchClass(const char* descriptor,
                 const void* dex_file,
                 const void* dex_class_def) {

    if (UNLIKELY(dex_file == nullptr) || dex_class_def == nullptr) {
        return;
    }

    const DexFileInfo *dexInfo = getDexFileInfo(dex_file);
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
    // class_data_off is dataBegin-relative (standard dex: begin).
    if (!dex_bounds::OffsetInRange(dexInfo->dataSize,
                                   class_def->class_data_off_, 4)) {
        DLOGE("class_data_off out of range: 0x%x, dataSize = %llu",
              class_def->class_data_off_,
              (unsigned long long) dexInfo->dataSize);
        return;
    }
    const uint8_t *class_data = dexInfo->dataBegin + class_def->class_data_off_;
    const uint8_t *end = dexInfo->dataBegin + dexInfo->dataSize;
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

    for (uint32_t i = 0; i < direct_methods_size; i++) {
        patchMethod(dexInfo, *methodMap, directMethods[i]);
    }
    for (uint32_t i = 0; i < virtual_methods_size; i++) {
        patchMethod(dexInfo, *methodMap, virtualMethods[i]);
    }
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
    if (LIKELY(g_originLoadClassV21 != nullptr)) {
        patchClass(nullptr, dex_file, dex_class_def);
        g_originLoadClassV21(thiz, dex_file, dex_class_def, klass, class_loader);
    }
}

DPT_ENCRYPT void LoadClass(void* thiz, const void* self,
                           const void* dex_file, const void* dex_class_def,
                           const void* klass) {
    if (LIKELY(g_originLoadClass != nullptr)) {
        patchClass(nullptr, dex_file, dex_class_def);
        g_originLoadClass(thiz, self, dex_file, dex_class_def, klass);
    }
}

static void* resolveExactSymbol(const char *symbol) {
    if (symbol == nullptr) {
        return nullptr;
    }
    const char *classLinkerPath = GetClassLinkerDefineClassLibPath();
    void *address = DobbySymbolResolver(classLinkerPath, symbol);
    DLOGI("resolve %s in %s: %p", symbol, classLinkerPath, address);
    return address;
}

DPT_ENCRYPT bool hook_LoadClass() {
    void *address = resolveExactSymbol(g_artSupport.load_symbol);
    art_matrix::LoadClassKind kind = g_artSupport.load_class;
    if (address == nullptr && g_artSupport.load_alt_symbol != nullptr) {
        address = resolveExactSymbol(g_artSupport.load_alt_symbol);
        kind = g_artSupport.load_alt_class;
    }
    if (address == nullptr) {
        DLOGE("LoadClass symbol not found for API %d", g_sdkLevel);
        return false;
    }
    int hookResult;
    if (kind == art_matrix::LoadClassKind::kV21) {
        hookResult = DobbyHook(address, (dobby_dummy_func_t) LoadClassV21,
                               (dobby_dummy_func_t *) &g_originLoadClassV21);
    } else {
        hookResult = DobbyHook(address, (dobby_dummy_func_t) LoadClass,
                               (dobby_dummy_func_t *) &g_originLoadClass);
    }
    DLOGD("hook_LoadClass result: %d", hookResult);
    return hookResult == 0;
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
    if (LIKELY(g_originDefineClassV21 != nullptr)) {
        patchClass(descriptor, dex_file, dex_class_def);
        return g_originDefineClassV21(thiz, descriptor, class_loader,
                                      dex_file, dex_class_def);
    }
    return nullptr;
}

DPT_ENCRYPT void *DefineClass(void* thiz, void* self,
                              const char* descriptor, size_t hash,
                              void* class_loader, const void* dex_file,
                              const void* dex_class_def) {
    if (LIKELY(g_originDefineClass != nullptr)) {
        patchClass(descriptor, dex_file, dex_class_def);
        return g_originDefineClass(thiz, self, descriptor, hash,
                                   class_loader, dex_file, dex_class_def);
    }
    return nullptr;
}

DPT_ENCRYPT void *DefineClassV36(void* thiz, void* self,
                                 const char* descriptor,
                                 size_t descriptor_length, size_t hash,
                                 void* class_loader, const void* dex_file,
                                 const void* dex_class_def) {
    if (LIKELY(g_originDefineClassV36 != nullptr)) {
        patchClass(descriptor, dex_file, dex_class_def);
        return g_originDefineClassV36(thiz, self, descriptor,
                                      descriptor_length, hash, class_loader,
                                      dex_file, dex_class_def);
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
    void *address = resolveExactSymbol(symbol);
    art_matrix::DefineClassKind kind = g_artSupport.define_class;
    if (address == nullptr && altSymbol != nullptr) {
        // API 36 ART mainline/OEM variation: both DefineClass forms
        // exist on SDK 36 devices, select by symbol presence.
        address = resolveExactSymbol(altSymbol);
        kind = g_artSupport.define_alt_class;
    }
    if (address == nullptr) {
        DLOGE("DefineClass symbol not found for API %d", g_sdkLevel);
        return false;
    }
    int hookResult;
    switch (kind) {
        case art_matrix::DefineClassKind::kV21:
            hookResult = DobbyHook(address, (dobby_dummy_func_t) DefineClassV21,
                                   (dobby_dummy_func_t *) &g_originDefineClassV21);
            break;
        case art_matrix::DefineClassKind::kV36:
            hookResult = DobbyHook(address, (dobby_dummy_func_t) DefineClassV36,
                                   (dobby_dummy_func_t *) &g_originDefineClassV36);
            break;
        default:
            hookResult = DobbyHook(address, (dobby_dummy_func_t) DefineClass,
                                   (dobby_dummy_func_t *) &g_originDefineClass);
            break;
    }
    DLOGD("hook_DefineClass result: %d", hookResult);
    return hookResult == 0;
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
