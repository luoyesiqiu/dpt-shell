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
#include "common/dpt_string.h"
#include "dpt_hook.h"
#include "dpt_risk.h"
#include "dpt_util.h"
#include "bytehook.h"

using namespace dpt;

extern data::CodeItemStore g_codeItemStore;
std::map<int,uint8_t *> dexMemMap;
static pthread_mutex_t g_patch_method_mutex = PTHREAD_MUTEX_INITIALIZER;
// Key is ((uint64_t)dexIndex << 32) | methodIdx. Prevents decrypting twice when
// the same dex method is defined by more than one class loader.
static std::unordered_set<uint64_t> g_patchedMethods;
int g_sdkLevel = 0;
extern ShellConfig g_shell_config;

const char *GetArtLibPath();
const char *GetClassLinkerDefineClassLibPath();

void dpt_hook() {
    bytehook_init(BYTEHOOK_MODE_AUTOMATIC,false);
    g_sdkLevel = android_get_device_api_level();
    DLOGI("sdkLevel=%d, artPath=%s", g_sdkLevel, GetArtLibPath());

    hook_execve();
    hook_mmap();
    hook_write();
    bool hookSuccess = hook_DefineClass();
    if(!hookSuccess) {
        hook_LoadClass();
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

void change_dex_protective(uint8_t * begin,int dexSize,int dexIndex){
    if (begin == nullptr || dexSize <= 0) {
        DLOGW("skip mprotect dex[%d], begin=%p, dexSize=%d", dexIndex, begin, dexSize);
        return;
    }

    for(int i = 0;i < 10;) {
        int ret = dpt_mprotect(begin, begin + dexSize, PROT_READ | PROT_WRITE);

        if (ret != 0) {
            DLOGE("mprotect fail, address: %p, reason: %d!", begin, ret);
            i++;
        } else {
            dexMemMap.insert(std::pair<int,uint8_t *>(dexIndex,begin));
            DLOGD("mprotect success, address: %p.", begin);
            break;
        }
    }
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

// Per-DexFile metadata resolved from the SDK-specific DexFile layout. ART
// defines many classes from the same DexFile, so caching it avoids rebuilding
// the location string and re-parsing the dex index for every class.
struct DexFileInfo {
    uint8_t *begin = nullptr;
    uint64_t dexSize = 0;
    int dexIndex = 0;
    bool protectedDex = false;
    std::string location;
};

struct DexFileView {
    uint8_t *begin = nullptr;
    uint64_t size = 0;
    const std::string *location = nullptr;
};

static DexFileView readDexFileView(const void *dex_file) {
    DexFileView view;
    if (g_sdkLevel >= 35) {
        auto *dexFileV35 = (V35::DexFile *) dex_file;
        view.begin = (uint8_t *) dexFileV35->begin_;
        view.size = dexFileV35->header_->file_size_;
        view.location = &dexFileV35->location_;
    } else if (g_sdkLevel >= __ANDROID_API_P__) {
        auto *dexFileV28 = (V28::DexFile *) dex_file;
        view.begin = (uint8_t *) dexFileV28->begin_;
        view.size = dexFileV28->size_ == 0 ? dexFileV28->header_->file_size_ : dexFileV28->size_;
        view.location = &dexFileV28->location_;
    } else {
        auto *dexFileV21 = (V21::DexFile *) dex_file;
        view.begin = (uint8_t *) dexFileV21->begin_;
        view.size = dexFileV21->size_ == 0 ? dexFileV21->header_->file_size_ : dexFileV21->size_;
        view.location = &dexFileV21->location_;
    }
    return view;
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
           info->location == *view.location;
}

static const DexFileInfo *getDexFileInfo(const void *dex_file) {
    const DexFileView view = readDexFileView(dex_file);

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
        info->location = *view.location;
        info->protectedDex = info->location.rfind(DEXES_ZIP_NAME) != std::string::npos;
        info->dexIndex = info->protectedDex ? parse_dex_number(info->location) : 0;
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
    auto methodIt = methodMap.find(methodIdx);
    if (methodIt == methodMap.end()) {
        // Abstract/native method or a method that was not protected.
        return;
    }

    uint8_t *begin = dexInfo->begin;
    uint32_t dexSize = static_cast<uint32_t>(dexInfo->dexSize);
    int dexIndex = dexInfo->dexIndex;
    const auto &methodCode = methodIt->second;
    uint32_t originalCodeOff = methodCode.code_off;
    if (begin == nullptr ||
        originalCodeOff > dexSize ||
        dexSize - originalCodeOff < kCodeItemHeaderSize) {
        DLOGE("invalid code_off: 0x%x, dexSize = %u, dexIndex = %d, methodIndex = %u",
              originalCodeOff, dexSize, dexIndex, methodIdx);
        return;
    }

    auto *dexCodeItem = (dex::CodeItem *)(begin + originalCodeOff);
    uint64_t insnsSize = static_cast<uint64_t>(dexCodeItem->insns_size_in_code_units_) * 2;
    if (insnsSize == 0 || insnsSize > dexSize - originalCodeOff - kCodeItemHeaderSize) {
        DLOGE("invalid insns_size: %llu, dexSize = %u, dexIndex = %d, methodIndex = %u",
              (unsigned long long)insnsSize, dexSize, dexIndex, methodIdx);
        return;
    }

    uint64_t patchKey = (static_cast<uint64_t>(static_cast<uint32_t>(dexIndex)) << 32) |
                        methodIdx;
    pthread_mutex_lock(&g_patch_method_mutex);
    if (g_patchedMethods.find(patchKey) != g_patchedMethods.end()) {
        pthread_mutex_unlock(&g_patch_method_mutex);
        return;
    }

    // The dex mapping is usually read-only, make it writable before modifying it.
    auto dexMemIt = dexMemMap.find(dexIndex);
    if (UNLIKELY(dexMemIt == dexMemMap.end())) {
        change_dex_protective(begin, dexSize, dexIndex);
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
        if (methodCode.encrypted_insns_size != insnsSize) {
            pthread_mutex_unlock(&g_patch_method_mutex);
            DLOGE("encrypted insns size mismatch, methodIndex = %u, expected = %llu, actual = %llu",
                  methodIdx, (unsigned long long)insnsSize,
                  (unsigned long long)methodCode.encrypted_insns_size);
            return;
        }
        rc4_crypt(&state, methodCode.encrypted_insns, realInsnsPtr, static_cast<int>(insnsSize));
    } else {
        rc4_crypt(&state, realInsnsPtr, realInsnsPtr, static_cast<int>(insnsSize));
    }

    g_patchedMethods.insert(patchKey);
    pthread_mutex_unlock(&g_patch_method_mutex);
}

// Resolve the class descriptor string from a DexFile + ClassDef, since
// ClassLinker::LoadClass does not pass the descriptor as a parameter.
static const char* getClassDescriptor(const void* dex_file, const void* dex_class_def) {
    if(dex_file == nullptr || dex_class_def == nullptr) {
        return nullptr;
    }

    const uint8_t *begin = nullptr;
    const dex::TypeId *type_ids = nullptr;
    const dex::StringId *string_ids = nullptr;

    if(g_sdkLevel >= 35) {
        auto *dexFileV35 = (V35::DexFile *) dex_file;
        begin = dexFileV35->begin_;
        type_ids = dexFileV35->type_ids_;
        string_ids = dexFileV35->string_ids_;
    }
    else if(g_sdkLevel >= __ANDROID_API_P__) {
        auto *dexFileV28 = (V28::DexFile *) dex_file;
        begin = dexFileV28->begin_;
        type_ids = dexFileV28->type_ids_;
        string_ids = dexFileV28->string_ids_;
    }
    else {
        auto *dexFileV21 = (V21::DexFile *) dex_file;
        begin = dexFileV21->begin_;
        type_ids = dexFileV21->type_ids_;
        string_ids = dexFileV21->string_ids_;
    }

    if(begin == nullptr || type_ids == nullptr || string_ids == nullptr) {
        return nullptr;
    }

    auto *class_def = (dex::ClassDef *) dex_class_def;
    uint32_t descriptor_idx = type_ids[class_def->class_idx_].descriptor_idx_;
    const uint8_t *str_data = begin + string_ids[descriptor_idx].string_data_off_;

    // string_data_item is prefixed with a uleb128 utf16 length; skip it.
    uint64_t utf16_length = 0;
    str_data += DexFileUtils::readUleb128(str_data, &utf16_length);
    return (const char *) str_data;
}

DPT_ENCRYPT void patchClass(const char* descriptor,
                 const void* dex_file,
                 const void* dex_class_def) {

    const char *junkClassName = g_shell_config.junk_class_name.empty()
            ? AY_OBFUSCATE(JUNK_CLASS_FULL_NAME)
            : g_shell_config.junk_class_name.c_str();
    if(descriptor != nullptr && UNLIKELY(dpt_strstr(descriptor, junkClassName) != nullptr)) {
        size_t descriptorLength = dpt_strlen(descriptor);
        char ch = descriptor[descriptorLength - 2];
        DLOGD("Attempt patch junk class %s ,char is '%c'",descriptor,ch);
        if(isdigit(ch)) {
            DLOGE("Find illegal call, desc: %s!", descriptor);
            dpt_crash();
            return;
        }

    }

    if(UNLIKELY(dex_file == nullptr) || dex_class_def == nullptr){
        return;
    }

    const DexFileInfo *dexInfo = getDexFileInfo(dex_file);
    if(!dexInfo->protectedDex){
        return;
    }

    const auto *methodMap = g_codeItemStore.findDex(static_cast<uint32_t>(dexInfo->dexIndex));
    if (methodMap == nullptr) {
        DLOGW("cannot find dex: '%s' in code item store", dexInfo->location.c_str());
        return;
    }

    uint8_t *begin = dexInfo->begin;
    auto* class_def = (dex::ClassDef *)dex_class_def;
    NLOG("class_desc = '%s', class_idx_ = 0x%x, class data off = 0x%x",descriptor,class_def->class_idx_,class_def->class_data_off_);

    if(LIKELY(class_def->class_data_off_ != 0)) {
        size_t read = 0;
        auto *class_data = (uint8_t *) (begin + class_def->class_data_off_);

        uint64_t static_fields_size = 0;
        read += DexFileUtils::readUleb128(class_data, &static_fields_size);

        uint64_t instance_fields_size = 0;
        read += DexFileUtils::readUleb128(class_data + read, &instance_fields_size);

        uint64_t direct_methods_size = 0;
        read += DexFileUtils::readUleb128(class_data + read, &direct_methods_size);

        uint64_t virtual_methods_size = 0;
        read += DexFileUtils::readUleb128(class_data + read, &virtual_methods_size);

        // staticFields
        read += DexFileUtils::getFieldsSize(class_data + read, static_fields_size);

        // instanceFields
        read += DexFileUtils::getFieldsSize(class_data + read, instance_fields_size);

        // Most classes fit into the stack buffers; larger ones fall back to the heap.
        constexpr uint64_t kStackMethodCount = 64;
        dex::ClassDataMethod directStack[kStackMethodCount];
        dex::ClassDataMethod virtualStack[kStackMethodCount];
        std::vector<dex::ClassDataMethod> directHeap;
        std::vector<dex::ClassDataMethod> virtualHeap;

        dex::ClassDataMethod *directMethods = directStack;
        if (UNLIKELY(direct_methods_size > kStackMethodCount)) {
            directHeap.resize(static_cast<size_t>(direct_methods_size));
            directMethods = directHeap.data();
        }

        dex::ClassDataMethod *virtualMethods = virtualStack;
        if (UNLIKELY(virtual_methods_size > kStackMethodCount)) {
            virtualHeap.resize(static_cast<size_t>(virtual_methods_size));
            virtualMethods = virtualHeap.data();
        }

        read += DexFileUtils::readMethods(class_data + read, directMethods,
                                          direct_methods_size);

        read += DexFileUtils::readMethods(class_data + read, virtualMethods,
                                          virtual_methods_size);

        for (uint64_t i = 0; i < direct_methods_size; i++) {
            patchMethod(dexInfo, *methodMap, directMethods[i]);
        }

        for (uint64_t i = 0; i < virtual_methods_size; i++) {
            patchMethod(dexInfo, *methodMap, virtualMethods[i]);
        }
    }
    else {
        NLOG("class_def->class_data_off_ is zero");
    }
}

DPT_ENCRYPT void LoadClassV23(void* thiz,
                               const void* self,
                               const void* dex_file,
                               const void* dex_class_def,
                               const char* klass) {
    if(LIKELY(g_originLoadClassV23 != nullptr)) {

        const char *descriptor = getClassDescriptor(dex_file, dex_class_def);

        patchClass(descriptor, dex_file, dex_class_def);
        g_originLoadClassV23(thiz, self, dex_file, dex_class_def, klass);
    }
}

DPT_ENCRYPT bool hook_LoadClass() {
    if(g_sdkLevel < __ANDROID_API_M__) {
        return false;
    }

    void* loadClassAddress = nullptr;
    const char *classLinkerPath = GetClassLinkerDefineClassLibPath();

    char sym[256] = {0};
    find_symbol_in_elf_file(classLinkerPath, sym, ARRAY_LENGTH(sym), 2, "ClassLinker", "LoadClass");

    if(strlen(sym) == 0) {
        DLOGW("cannot find symbol: LoadClass");
        return false;
    }

    DLOGI("DobbySymbolResolver(LoadClass) image=%s sym=%s", classLinkerPath, sym);
    loadClassAddress = DobbySymbolResolver(classLinkerPath, sym);

    if(loadClassAddress == nullptr) {
        DLOGE("LoadClass address is null, sym: %s", sym);
        return false;
    }

    int hookResult = DobbyHook(loadClassAddress, (dobby_dummy_func_t) LoadClassV23, (dobby_dummy_func_t *) &g_originLoadClassV23);
    DLOGD("hook_LoadClass result: %d", hookResult);
    return hookResult == 0;
}

DPT_ENCRYPT void *DefineClassV22(void* thiz,void* self,
                 const char* descriptor,
                 size_t hash,
                 void* class_loader,
                 const void* dex_file,
                 const void* dex_class_def) {

    if(LIKELY(g_originDefineClassV22 != nullptr)) {

        patchClass(descriptor,dex_file,dex_class_def);

        return g_originDefineClassV22( thiz,self,descriptor,hash,class_loader, dex_file, dex_class_def);

    }
    return nullptr;
}

DPT_ENCRYPT void *DefineClassV21(void* thiz,
                     const char* descriptor,
                     void* class_loader,
                     const void* dex_file,
                     const void* dex_class_def) {

    if(LIKELY(g_originDefineClassV21 != nullptr)) {
        patchClass(descriptor,dex_file,dex_class_def);
        return g_originDefineClassV21( thiz,descriptor,class_loader, dex_file, dex_class_def);

    }
    return nullptr;
}

DPT_ENCRYPT bool hook_DefineClass() {
    const char *classLinkerPath = GetClassLinkerDefineClassLibPath();

    char sym[256] = {0};
    find_symbol_in_elf_file(classLinkerPath, sym, ARRAY_LENGTH(sym), 2, "ClassLinker", "DefineClass");

    if(strlen(sym) == 0) {
        DLOGW("cannot find symbol: DefineClass");
        return false;
    }

    DLOGI("DobbySymbolResolver(DefineClass) image=%s", classLinkerPath);
    void* defineClassAddress = DobbySymbolResolver(classLinkerPath, sym);

    if(defineClassAddress == nullptr) {
        DLOGE("defineClass address is null, sym: %s", sym);
        return false;
    }

    int hookResult;
    if(g_sdkLevel >= __ANDROID_API_L_MR1__) {
        hookResult = DobbyHook(defineClassAddress, (dobby_dummy_func_t) DefineClassV22, (dobby_dummy_func_t *) &g_originDefineClassV22);
    }
    else {
        hookResult = DobbyHook(defineClassAddress, (dobby_dummy_func_t) DefineClassV21, (dobby_dummy_func_t *) &g_originDefineClassV21);
    }

    if(hookResult == 0) {
        DLOGD("hook success.");
        return true;
    }
    else {
        DLOGE("hook fail!");
        return false;
    }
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
