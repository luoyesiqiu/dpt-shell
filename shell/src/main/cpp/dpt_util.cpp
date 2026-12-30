//
// Created by luoyesiqiu
//

#include <libgen.h>
#include <ctime>
#include <elf.h>
#include <pthread.h>
#include <errno.h>
#include <dlfcn.h>
#include <mz_strm.h>
#include <string>
#include <algorithm>
#include <cctype>
#include <vector>
#include <optional>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <dirent.h>
#include <sys/stat.h>

#include "dpt_util.h"
// getSourceDir 的回退需要 g_shell_config.app_package_name 来挑出本应用的 APK。
// dpt_util.h 为了避开循环依赖没有 include dpt.h，这里补上。
#include "dpt.h"
#include "common/dpt_log.h"

using namespace dpt;

DPT_DATA_SECTION uint8_t DATA_R_FLAG[] = "r";

static const char *path_basename(const char *path) {
    if (path == nullptr) {
        return "";
    }
    const char *slash = strrchr(path, '/');
    return slash != nullptr ? slash + 1 : path;
}

// Match by basename so "libart.so" does not hit libartbase.so / another apex copy
// whose path merely contains the same substring.
std::string find_so_path(const char *so_name) {
    const int MAX_READ_LINE = 10 * 1024;
    char maps_path[128] = {0};
    snprintf(maps_path, ARRAY_LENGTH(maps_path), AY_OBFUSCATE("/proc/%d/maps"), getpid());
    FILE *fp = fopen(maps_path, "r");

#ifdef __LP64__
    const char* maps_line_fmt = AY_OBFUSCATE("%*llx-%*llx %*s %*llx %*s %*s %511s");
#else
    const char *maps_line_fmt = AY_OBFUSCATE("%*x-%*x %*s %*x %*s %*s %511s");
#endif

    const char *want_base = path_basename(so_name);
    if (want_base[0] == '\0') {
        return {};
    }

    std::string so_path_result = {};
    if (fp != nullptr) {
        char line[512] = {0};
        int read_line = 0;
        while (fgets(line, sizeof(line), fp) != nullptr) {
            if (read_line++ >= MAX_READ_LINE) {
                break;
            }
            char item_name[512] = {0};

            int ret = sscanf(line, maps_line_fmt, item_name);

            if (ret != 1) {
                continue;
            }

            if (strcmp(path_basename(item_name), want_base) == 0) {
                so_path_result = item_name;
                break;
            }
        } // while
        fclose(fp);
    }

    return so_path_result;
}

bool checkWebViewInFilename(const std::string &path) {
    size_t lastSlashPos = path.find_last_of("\\/");
    std::string filename;

    if (lastSlashPos != std::string::npos) {
        filename = path.substr(lastSlashPos + 1);
    } else {
        filename = path;
    }

    std::string lowercaseFilename;
    lowercaseFilename.resize(filename.size());
    std::transform(
            filename.begin(), filename.end(),
            lowercaseFilename.begin(),
            [](unsigned char c) { return std::tolower(c); }
    );

    return lowercaseFilename.find("webview") != std::string::npos &&
           lowercaseFilename.find("vdex") != std::string::npos;;
}

size_t dpt_readlink(int fd, char *result_path, size_t path_max_len) {
    char link_path[128] = {0};
    snprintf(link_path, sizeof(link_path), "/proc/%d/fd/%d", getpid(), fd);
    return readlink(link_path, result_path, path_max_len);
}

int dpt_mprotect(void *start, void *end, int prot) {
    uintptr_t start_addr = DPT_PAGE_START((uintptr_t) start);
    uintptr_t end_addr = DPT_PAGE_START((uintptr_t) end - 1) + get_cache_page_size();
    size_t size = end_addr - start_addr;

    if (0 != mprotect((void *) start_addr, size, prot)) {
        DLOGW("mprotect 0x%" PRIxPTR "-0x%" PRIxPTR " fail, pagesize: %d, err: %s", start_addr,
              end_addr,
              get_cache_page_size(),
              strerror(errno));
        return -1;
    }
    return 0;
}

// Check whether [addr, addr + len) is readable without risking a SIGSEGV from
// directly dereferencing it: process_vm_readv fails with EFAULT instead of
// crashing when the remote range is not mapped/readable.
bool isMemReadable(const void *addr, size_t len) {
    struct iovec local_iov{};
    struct iovec remote_iov{};
    void *local_buffer = malloc(len);
    if (local_buffer == nullptr) {
        return false;
    }

    local_iov.iov_base = local_buffer;
    local_iov.iov_len = len;

    remote_iov.iov_base = const_cast<void *>(addr);
    remote_iov.iov_len = len;

    ssize_t nread = syscall(__NR_process_vm_readv, getpid(), &local_iov, 1, &remote_iov, 1, 0);
    free(local_buffer);

    return nread == static_cast<ssize_t>(len);
}

static int separate_dex_number(std::string &str) {
    int sum = 0;
    int mul = 1;
    bool seen_digit = false;
    for (size_t i = str.size(); i > 0; i--) {
        unsigned char c = static_cast<unsigned char>(str[i - 1]);
        if (isdigit(c)) {
            seen_digit = true;
            int number = c - '0';
            sum += (number * mul);
            mul *= 10;
        } else {
            if (seen_digit) {
                break;
            }
        }
    }
    return sum;
}

/**
 * 从 dex location 解析出 multidex 下标(与 dexMap 的 key 对齐)。
 * 兼容两种格式:
 *   旧格式: base.apk!classes2.dex  → 1   (classes.dex 主 dex → 0)
 *   新格式(Android 16/17): base.zip!4 → 4 (主 dex 无后缀 → 0)
 * Android 17 起,multidex 后缀从 "!classesN.dex" 变成了纯数字 "!N",N 即 0-based 下标,
 * 旧逻辑因为只在出现 ".dex" 时才解析,会把所有 dex 都算成 0,导致只有 dex0 被正确还原。
 */
int parse_dex_number(std::string &location) {
    size_t sep = location.rfind('!');
    if (sep == std::string::npos) {
        sep = location.rfind(':');
    }
    if (sep == std::string::npos) {
        return 0;  // 主 dex,无 multidex 后缀
    }

    std::string suffix = location.substr(sep + 1);   // 如 "classes2.dex" 或 "4"
    int num = separate_dex_number(suffix);

    if (suffix.find(".dex") != std::string::npos) {
        // 旧格式 base!classesN.dex:classes.dex 无数字(num=0)→ 0;classesN.dex → N-1
        return num <= 0 ? 0 : (num - 1);
    }
    // 新格式 base!N:N 本身就是 0-based multidex 下标
    return num;
}

void parseClassName(const char *src, char *dest, size_t dest_size) {
    if (src == nullptr || dest == nullptr || dest_size == 0) {
        return;
    }
    dest[0] = '\0';
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < dest_size; i++) {
        dest[i + 1] = '\0';
        if (*(src + i) == '.') {
            dest[i] = '/';
        } else {
            *(dest + i) = *(src + i);
        }
    }
}

void getClassName(JNIEnv *env, jobject obj, char *destClassName, size_t max_len) {
    jclass objCls = env->GetObjectClass(obj);
    reflect::java_lang_Class cls(env, objCls);
    jstring classNameInner = cls.getName();

    const char *classNameInnerChs = env->GetStringUTFChars(classNameInner, nullptr);

    snprintf(destClassName, max_len, "%s", classNameInnerChs);

    env->ReleaseStringUTFChars(classNameInner, classNameInnerChs);
}

jclass getContextClass(JNIEnv *env) {
    if (g_ContextClass == nullptr) {
        jclass ContextClass = env->FindClass("android/content/Context");
        g_ContextClass = (jclass) env->NewGlobalRef(ContextClass);
    }
    return g_ContextClass;
}

AAssetManager *getAssetMgr(JNIEnv *env, jobject assetManager) {
    if (g_AssetMgrInstance == nullptr) {
        g_AssetMgrInstance = AAssetManager_fromJava(env, assetManager);
    }
    return g_AssetMgrInstance;
}

AAsset *getAsset(JNIEnv *env, jobject context, const char *filename) {
    if (context != nullptr) {
        jclass contextClass = getContextClass(env);
        jmethodID getAssetsId = env->GetMethodID(contextClass, "getAssets",
                                                 "()Landroid/content/res/AssetManager;");
        jobject assetManagerObj = env->CallObjectMethod(context, getAssetsId);
        AAssetManager *aAssetManager = getAssetMgr(env, assetManagerObj);
        if (aAssetManager != nullptr) {
            AAsset *aAsset = AAssetManager_open(g_AssetMgrInstance,
                                                filename,
                                                AASSET_MODE_BUFFER);
            return aAsset;
        }
    }
    return nullptr;
}

// ---- 读 java 系统属性 ----
static std::string propGet(JNIEnv *env, const char *key) {
    std::string out;
    jclass sysCls = env->FindClass("java/lang/System");
    if (sysCls == nullptr) { env->ExceptionClear(); return out; }
    jmethodID mid = env->GetStaticMethodID(sysCls, "getProperty",
                                           "(Ljava/lang/String;)Ljava/lang/String;");
    if (mid == nullptr) { env->ExceptionClear(); return out; }
    jstring jKey = env->NewStringUTF(key);
    jstring jVal = (jstring) env->CallStaticObjectMethod(sysCls, mid, jKey);
    if (jVal != nullptr) {
        const char *chs = env->GetStringUTFChars(jVal, nullptr);
        if (chs != nullptr) { out.assign(chs); env->ReleaseStringUTFChars(jVal, chs); }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); }
    return out;
}

// ---- 回退 1: java.class.path 里找 apk（app_process 用户服务进程）----
//
// 必须按应用包名过滤，不能直接取第一个 .apk。
//
// 原因：Shizuku 的 user service 由 app_process 拉起，进程的 java.class.path
// 指向的是 **Shizuku 自己的 APK**：
//   /data/app/.../moe.shizuku.privileged.api-.../base.apk
// 而不是被托管应用的 APK。若直接返回它：
//   1) 壳会算出 Shizuku 的签名证书摘要
//   2) 加密用的密钥绑定的是应用包名 + 应用证书，认证必然失败
//   3) 壳初始化失败，进程静默退出
//
// 包名来自壳配置（随 assets 下发，不单独导出 .so 符号）。
static std::string findApkInClassPath(JNIEnv *env) {
    std::string cp = propGet(env, "java.class.path");
    if (cp.empty()) { return cp; }

    const std::string &wantPkg = g_shell_config.app_package_name;
    bool havePkg = !wantPkg.empty();

    std::string firstApk;
    size_t pos = 0;
    while (pos <= cp.size()) {
        size_t sep = cp.find(':', pos);
        std::string item = cp.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos);
        if (item.size() > 4 && item.compare(item.size() - 4, 4, ".apk") == 0) {
            if (havePkg && item.find(wantPkg) != std::string::npos) {
                DLOGD("source dir from java.class.path (pkg match): %s", item.c_str());
                return item;
            }
            if (firstApk.empty()) { firstApk = item; }
        }
        if (sep == std::string::npos) { break; }
        pos = sep + 1;
    }

    if (!firstApk.empty()) {
        // 没有包名时只能退回旧行为；有包名却都没命中则返回空，
        // 让上层继续走 maps 回退，而不是拿错 APK 去算证书。
        if (!havePkg) {
            DLOGW("source dir from java.class.path (no pkg in config): %s", firstApk.c_str());
            return firstApk;
        }
        DLOGW("no classpath apk matches pkg '%s', skip: %s", wantPkg.c_str(), firstApk.c_str());
    }
    return std::string();
}

// ---- 回退 2: 自身 /proc/self/maps 里被映射的 apk ----
// 注意：maps 行里 inode 与路径之间可能有多个空格，不能按「第 N 个空格」定位。
// 直接在行内找路径起点，遇到空白即结束（顺带正确处理 " (deleted)" 后缀）。
static std::string findApkInSelfMaps() {
    std::string found;
    std::string anyApk;
    const std::string &wantPkg = g_shell_config.app_package_name;
    FILE *fp = fopen("/proc/self/maps", "r");
    if (fp == nullptr) { return found; }
    char line[2048];
    while (fgets(line, sizeof(line), fp) != nullptr) {
        if (strstr(line, ".apk") == nullptr) { continue; }
        char *p = strstr(line, "/data/");
        if (p == nullptr) { p = strstr(line, "/mnt/"); }
        if (p == nullptr) { continue; }
        char *e = p;
        while (*e != '\0' && *e != '\n' && *e != ' ' && *e != '\t') { e++; }
        if (e <= p) { continue; }
        std::string cand(p, (size_t)(e - p));
        if (cand.size() <= 4 || cand.compare(cand.size() - 4, 4, ".apk") != 0) { continue; }
        // 优先选属于本应用的那个（路径里含包名）
        if (!wantPkg.empty() && cand.find(wantPkg) != std::string::npos) {
            found = cand;
            break;
        }
        if (cand.find("base.apk") != std::string::npos && anyApk.empty()) { anyApk = cand; }
    }
    fclose(fp);
    if (found.empty()) { found = anyApk; }
    if (!found.empty()) { DLOGD("source dir from maps: %s", found.c_str()); }
    return found;
}

std::string getSourceDir(JNIEnv *env) {
    reflect::android_app_ActivityThread activityThread(env);
    jobject mBoundApplicationObj = activityThread.getBoundApplication();

    reflect::android_app_ActivityThread::AppBindData appBindData(env, mBoundApplicationObj);
    jobject appInfoObj = appBindData.getAppInfo();

    reflect::android_content_pm_ApplicationInfo applicationInfo(env, appInfoObj);
    auto sourceDir = applicationInfo.getSourceDir();

    // 判空：app_process 进程里这条反射链返回 null，
    // 直接把 null 传给 GetStringUTFChars 是未定义行为（ART 上 abort）。
    if (sourceDir != nullptr) {
        const char *sourceDirChs = env->GetStringUTFChars(sourceDir, nullptr);
        if (sourceDirChs != nullptr) {
            DLOGD("source dir: %s", sourceDirChs);
            std::string sourceDirStr{sourceDirChs};
            env->ReleaseStringUTFChars(sourceDir, sourceDirChs);
            return sourceDirStr;
        }
    }
    env->ExceptionClear();

    // app_process 拉起的进程没有正常 bindApplication，上面的反射链返回 null，
    // 回退到 classpath 与自身 maps。找不到时返回空串（调用方须判空）。
    DLOGW("ActivityThread reflection unavailable, falling back");
    std::string fromCp = findApkInClassPath(env);
    if (!fromCp.empty()) { return fromCp; }
    return findApkInSelfMaps();
}

std::string getDataDir(JNIEnv *env) {
    reflect::android_app_ActivityThread activityThread(env);
    jobject mBoundApplicationObj = activityThread.getBoundApplication();

    reflect::android_app_ActivityThread::AppBindData appBindData(env, mBoundApplicationObj);
    jobject appInfoObj = appBindData.getAppInfo();

    reflect::android_content_pm_ApplicationInfo applicationInfo(env, appInfoObj);
    auto dataDir = applicationInfo.getDataDir();

    const char *dataDirChs = env->GetStringUTFChars(dataDir, nullptr);

    DLOGD("data dir: %s", dataDirChs);

    auto dataDirStr = std::string{dataDirChs};

    env->ReleaseStringUTFChars(dataDir, dataDirChs);

    return dataDirStr;
}

jstring getSourceDirExport(JNIEnv *env, jclass __unused) {
    std::string sourceDir = getSourceDir(env);
    return env->NewStringUTF(sourceDir.c_str());
}

void getCompressedDexesPath(JNIEnv *env, char *outDexZipPath, size_t max_len) {
    std::string dataDir = getDataDir(env);
    snprintf(outDexZipPath, max_len, "%s/%s/%s", dataDir.c_str(), CACHE_DIR, DEXES_ZIP_NAME);
}

void getCodeCachePath(JNIEnv *env, char *outCodeCachePath, size_t max_len) {
    std::string dataDir = getDataDir(env);
    snprintf(outCodeCachePath, max_len, "%s/%s/", dataDir.c_str(), CACHE_DIR);
}

jstring getCompressedDexesPathExport(JNIEnv *env, jclass __unused) {
    char dexesPath[256] = {0};
    getCompressedDexesPath(env, dexesPath, ARRAY_LENGTH(dexesPath));
    return env->NewStringUTF(dexesPath);
}

static uint32_t readZipLength(const uint8_t *data, size_t size) {
    if (size < 4) return 0;

    uint32_t length = 0;
    memcpy(&length, data + size - 4, 4);

    // Byte swapping for little-endian format
    length = (length >> 24) | ((length & 0x00FF0000) >> 8) | ((length & 0x0000FF00) << 8) |
             (length << 24);

    return length;
}

static uint32_t dexCrc32(const uint8_t *data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return crc ^ 0xffffffffu;
}

static void removeTree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *dir = opendir(path);
    if (dir != nullptr) {
        struct dirent *entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            char child[512];
            snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
            removeTree(child);
        }
        closedir(dir);
    }
    rmdir(path);
}

DPT_ENCRYPT void extractDexesInNeeded(JNIEnv *env, void *package_addr, size_t package_size) {
    char compressedDexesPathChs[256] = {0};
    getCompressedDexesPath(env, compressedDexesPathChs, ARRAY_LENGTH(compressedDexesPathChs));

    char codeCachePathChs[256] = {0};
    getCodeCachePath(env, codeCachePathChs, ARRAY_LENGTH(codeCachePathChs));

    if (access(codeCachePathChs, F_OK) != 0 &&
        mkdir(codeCachePathChs, 0775) != 0) {
        DLOGE("WTF! extractDexes cannot make code_cache directory!");
        return;
    }

    // Extract the dex archive embedded at the end of classes.dex.
    auto entry = read_zip_file_entry(package_addr, package_size, COMBINE_DEX_FILES_NAME_IN_ZIP);
    if (!entry.has_value()) {
        DLOGE("Failed to read classes.dex.");
        return;
    }
    auto [entry_data, entry_size] = entry.value();
    uint32_t zipDataLen = readZipLength((uint8_t *) entry_data, entry_size);
    if (zipDataLen == 0 || entry_size <= zipDataLen + 4) {
        DLOGE("Invalid zip data length: %u. dex_files_size: %lu",
              (unsigned int) zipDataLen, (unsigned long) entry_size);
        delete[] entry_data;
        return;
    }
    uint8_t *zipDataStart = (uint8_t *) entry_data + (entry_size - zipDataLen - 4);
    uint32_t newCrc = dexCrc32(zipDataStart, zipDataLen);

    // Reuse the cached archive only when size and CRC match. The old
    // exists-only check kept a stale dex (and its oat/vdex) after an
    // update installed over the previous build.
    bool upToDate = false;
    FILE *existing = fopen(compressedDexesPathChs, "rb");
    if (existing != nullptr) {
        fseek(existing, 0, SEEK_END);
        long existingSize = ftell(existing);
        if (existingSize == (long) zipDataLen) {
            fseek(existing, 0, SEEK_SET);
            uint8_t *buf = new uint8_t[existingSize];
            if (fread(buf, 1, existingSize, existing) == (size_t) existingSize &&
                dexCrc32(buf, existingSize) == newCrc) {
                upToDate = true;
            }
            delete[] buf;
        }
        fclose(existing);
    }
    if (upToDate) {
        DLOGI("dex files is achieved! crc=%08x", newCrc);
        delete[] entry_data;
        return;
    }

    DLOGI("dex archive changed, rewriting %s crc=%08x",
          compressedDexesPathChs, newCrc);
    chmod(compressedDexesPathChs, 0644);
    FILE *fp = fopen(compressedDexesPathChs, "wb");
    if (fp == nullptr) {
        DLOGE("WTF! zipCode write fail: %s", strerror(errno));
        delete[] entry_data;
        return;
    }
    fwrite(zipDataStart, 1, zipDataLen, fp);
    fclose(fp);
    chmod(compressedDexesPathChs, 0444);
    delete[] entry_data;

    // Drop compiled oat/vdex for the old dex so ART re-verifies the
    // new one instead of reusing stale verification state.
    char oatPath[320] = {0};
    snprintf(oatPath, sizeof(oatPath), "%soat", codeCachePathChs);
    removeTree(oatPath);
    DLOGI("%s write finish, oat cache purged", compressedDexesPathChs);
}

DPT_ENCRYPT static size_t align_to_page_size(size_t size) {
    const int page_size = sysconf(_SC_PAGESIZE);
    return (size / page_size) * page_size + page_size;
}

DPT_ENCRYPT static void
load_zip_by_mmap(const char *zip_file_path, void **zip_addr, size_t *zip_size) {
    int fd = open(zip_file_path, O_RDONLY);
    if (fd <= 0) {
        DLOGE("cannot open file!");
        return;
    }
    struct stat fst;
    fstat(fd, &fst);
    const size_t need_zip_size = align_to_page_size(fst.st_size);
    DLOGD("fst.st_size: " FMT_INT64_T ", need size: %zu", fst.st_size, need_zip_size);
    void *mapped = mmap64(nullptr,
                       need_zip_size,
                       PROT_READ,
                       MAP_PRIVATE,
                       fd,
                       0);
    close(fd);

    if (mapped == MAP_FAILED) {
        DLOGE("mmap failed!");
        *zip_addr = nullptr;
        *zip_size = 0;
        return;
    }

    *zip_addr = mapped;
    *zip_size = fst.st_size;

    DLOGD("addr: " FMT_POINTER " size: %zu", (uintptr_t) *zip_addr, *zip_size);
}

static void load_zip(const char *zip_file_path, void **zip_addr, size_t *zip_size) {
    DLOGD("by mmap");
    load_zip_by_mmap(zip_file_path, zip_addr, zip_size);

    DLOGD("start: %p size: %zu", *zip_addr, *zip_size);
}

void load_package(JNIEnv *env, void **package_addr, size_t *package_size) {
    std::string sourceDir = getSourceDir(env);
    load_zip(sourceDir.c_str(), package_addr, package_size);

}

void unload_package(void *package_addr, size_t package_size) {
    if (package_addr != nullptr && package_size > 0) {
        // munmap length must match the page-aligned length used in mmap
        const size_t mapped_size = align_to_page_size(package_size);
        munmap(package_addr, mapped_size);
        DLOGD("addr: " FMT_POINTER " size: %zu (mapped: %zu)", (uintptr_t) package_addr, package_size, mapped_size);
    }
}

DPT_ENCRYPT
std::optional<std::tuple<uint8_t *, size_t>>
read_zip_file_entry(void *zip_addr, off_t zip_size, const char *entry_name) {
    DLOGD("prepare read file: %s", entry_name);

    uint8_t *result_data = nullptr;
    size_t result_size = 0;

    void *mem_stream = mz_stream_mem_create();
    mz_stream_mem_set_buffer(mem_stream, zip_addr, zip_size);
    mz_stream_open(mem_stream, nullptr, MZ_OPEN_MODE_READ);

    void *zip_handle = mz_zip_create();
    int32_t err = mz_zip_open(zip_handle, mem_stream, MZ_OPEN_MODE_READ);

    if (err == MZ_OK) {
        err = mz_zip_goto_first_entry(zip_handle);
        while (err == MZ_OK) {
            mz_zip_file *file_info = nullptr;
            err = mz_zip_entry_get_info(zip_handle, &file_info);

            if (err == MZ_OK) {
                if (strcmp(file_info->filename, entry_name) == 0) {
                    DLOGD("found entry name = %s, file size = " FMT_INT64_T,
                          file_info->filename,
                          file_info->uncompressed_size);
                    if (file_info->uncompressed_size == 0) {
                        break;
                    }

                    err = mz_zip_entry_read_open(zip_handle, 0, nullptr);
                    if (err != MZ_OK) {
                        DLOGW("not prepared: %d", err);
                        continue;
                    }
                    DLOGD("compress method is: %d",
                          file_info->compression_method);

                    uint8_t *entry_data = new uint8_t[file_info->uncompressed_size + 1]();
                    DLOGD("start read: %s", file_info->filename);

                    __unused size_t bytes_read = mz_zip_entry_read(zip_handle, entry_data,
                                                                   file_info->uncompressed_size);

                    DLOGD("read entry finish: %s, read size: %zu", entry_name, bytes_read);
                    result_data = entry_data;
                    result_size = file_info->uncompressed_size;
                    break;
                } // strncmp
            } else {
                DLOGW("get entry info err: %d", err);
                break;
            }
            err = mz_zip_goto_next_entry(zip_handle);
        } // while
    } else {
        DLOGW("zip open fail: %d", err);
    } // zip open

    mz_zip_close(zip_handle);
    mz_zip_delete(&zip_handle);
    mz_stream_mem_delete(&mem_stream);

    if (result_data != nullptr) {
        return {{result_data, result_size}};
    }
    return std::nullopt;
}

void get_elf_section(Elf_Shdr *target, const char *elf_path, const char *sh_name) {
    if (elf_path == NULL) {
        return;
    }

    FILE *elf_fp = fopen(elf_path, (char *) DATA_R_FLAG);
    if (!elf_fp) {
        DLOGW("cannot open elf file: %s", elf_path);
        return;
    }

    fseek(elf_fp, 0L, SEEK_END);
    size_t lib_size = ftell(elf_fp);
    fseek(elf_fp, 0L, SEEK_SET);

    uint8_t *data = (uint8_t *) calloc(lib_size, 1);
    fread(data, 1, lib_size, elf_fp);

    uint8_t *elf_bytes_data = data;

    Elf_Ehdr *ehdr = (Elf_Ehdr *) elf_bytes_data;
    Elf_Shdr *shdr = (Elf_Shdr *) (((uint8_t *) elf_bytes_data) + ehdr->e_shoff);
    Elf_Half shstrndx = ehdr->e_shstrndx;

    //seek to .shstr
    Elf_Shdr *shstr_shdr = (Elf_Shdr *) ((uint8_t *) shdr + sizeof(Elf_Shdr) * shstrndx);

    uint8_t *shstr_addr = elf_bytes_data + shstr_shdr->sh_offset;

    bool found = false;
    for (int i = 0; i < ehdr->e_shnum; i++) {
        const char *section_name = reinterpret_cast<const char *>((char *) shstr_addr +
                                                                  shdr->sh_name);
        if (strcmp(section_name, sh_name) == 0) {
            memcpy(target, shdr, sizeof(Elf_Shdr));
            DLOGD("find section: %s", sh_name);
            found = true;
            break;
        }
        shdr++;
    }

    if (!found) {
        DLOGE("cannot find section: %s", sh_name);
    }
    free(data);
    fclose(elf_fp);
}

DPT_ENCRYPT void
find_symbol_in_elf_file(const char *elf_file, char *symbol_name_out, size_t max_out_len,
                        int keyword_count, ...) {
    FILE *elf_fp = fopen(elf_file, "r");

    char *item_value = nullptr;

    if (elf_fp) {
        fseek(elf_fp, 0L, SEEK_END);
        size_t lib_size = ftell(elf_fp);
        fseek(elf_fp, 0L, SEEK_SET);

        uint8_t *lib_buffer = (uint8_t *) calloc(lib_size, 1);
        fread(lib_buffer, 1, lib_size, elf_fp);

        uint8_t *elf_bytes_data = lib_buffer;
        Elf_Ehdr *ehdr = (Elf_Ehdr *) elf_bytes_data;

        Elf_Shdr *shdr = (Elf_Shdr *) (((uint8_t *) elf_bytes_data) + ehdr->e_shoff);

        va_list kw_list;

        for (int i = 0; i < ehdr->e_shnum; i++) {
            if (shdr->sh_type == SHT_STRTAB) {
                const char *str_base = (char *) ((uint8_t *) elf_bytes_data + shdr->sh_offset);
                char *ptr = (char *) str_base;

                for (; ptr < (str_base + shdr->sh_size);) {
                    item_value = ptr;
                    size_t item_len = strlen(item_value);
                    ptr += (item_len + 1);

                    if (item_len == 0) {
                        continue;
                    }
                    int match_count = 0;
                    va_start(kw_list, keyword_count);
                    for (int n = 0; n < keyword_count; n++) {
                        const char *keyword = va_arg(kw_list, const char*);
                        if (strstr(item_value, keyword)) {
                            match_count++;
                        }
                    }
                    va_end(kw_list);
                    if (match_count == keyword_count) {
                        snprintf(symbol_name_out, max_out_len, "%s", item_value);
                        goto tail;
                    }
                }
                break;
            }

            shdr++;
        } //for
        tail:
        {
            DPT_FREE(lib_buffer);
            fclose(elf_fp);
        };
    } // if
}

DPT_ENCRYPT int find_in_maps(int count, ...) {
    const int MAX_READ_LINE = 10 * 1024;
    char maps_path[128] = {0};
    snprintf(maps_path, ARRAY_LENGTH(maps_path), AY_OBFUSCATE("/proc/%d/maps"), getpid());
    FILE *fp = fopen(maps_path, "r");
    int found = 0;

#ifdef __LP64__
    const char* maps_line_fmt = AY_OBFUSCATE("%*llx-%*llx %*s %*llx %*s %*s %511s");
#else
    const char *maps_line_fmt = AY_OBFUSCATE("%*x-%*x %*s %*x %*s %*s %511s");
#endif

    if (fp != nullptr) {
        char line[512] = {0};
        int read_line = 0;
        va_list ap;
        while (fgets(line, sizeof(line), fp) != nullptr) {
            if (read_line++ >= MAX_READ_LINE) {
                break;
            }
            char item_name[512] = {0};

            int ret = sscanf(line, maps_line_fmt, item_name);

            if (ret != 1) {
                continue;
            }
            va_start(ap, count);

            for (int i = 0; i < count; i++) {
                const char *arg = va_arg(ap, const char *);
                if (dpt_strstr(item_name, arg) != nullptr) {
                    DLOGD("found %s in %s", arg, item_name);
                    found++;
                }
            }
            va_end(ap);

        }
        fclose(fp);
    }

    return found;
}

DPT_ENCRYPT int find_in_threads_list(int count, ...) {
    char task_path[128] = {0};
    pid_t pid = getpid();
    const char *path_fmt = AY_OBFUSCATE("/proc/%d/task");
    snprintf(task_path, ARRAY_LENGTH(task_path), path_fmt, pid);
    DIR *task_dir;
    if ((task_dir = opendir(task_path)) == nullptr) {
        return 0;
    }

    int match_count = 0;

    struct dirent *de;
    va_list ap;
    const char *stat = AY_OBFUSCATE("stat");
    while ((de = readdir(task_dir)) != nullptr) {
        if (isdigit(de->d_name[0])) {
            int tid = atoi(de->d_name);
            if (tid == pid) {
                continue;
            }
            char stat_path[256] = {0};
            snprintf(stat_path, ARRAY_LENGTH(stat_path), "%s/%d/%s", task_path, tid, stat);
            FILE *fp = fopen(stat_path, "r");
            char buf[256] = {0};
            if (fp) {
                fgets(buf, 256, fp);

                char *t_name = nullptr;
                for (size_t i = 0; i < strnlen(buf, 256); i++) {
                    if (buf[i] == '(') {
                        t_name = &buf[i + 1];
                    }

                    if (buf[i] == ')') {
                        buf[i] = '\0';
                        break;
                    }

                }

                if (t_name != nullptr) {
                    va_start(ap, count);
                    for (int i = 0; i < count; i++) {
                        const char *arg = va_arg(ap, const char *);
                        if (strncmp(t_name, arg, 256) == 0) {
                            DLOGD("match thread name: %s", t_name);
                            match_count++;
                        }
                    }
                    va_end(ap);
                }
                fclose(fp);
            }
        }
    }

    if (task_dir) {
        closedir(task_dir);
    }
    return match_count;
}

void appendLog(const char *log) {
    FILE *fp = fopen("nlog.log", "aw");
    if (NULL != fp) {
        fwrite(log, 1, strlen(log), fp);
        fwrite("\n", 1, 1, fp);
        fclose(fp);
    }
}

void printTime(__unused const char *msg, __unused clock_t start) {
    __unused clock_t end = clock();
    DLOGD("%s %lf", msg, (double) (end - start) / CLOCKS_PER_SEC);
}


std::string to_hex(const uint8_t *data, size_t length) {
    std::stringstream ss;

    ss << std::hex << std::setfill('0');

    for (size_t i = 0; i < length; ++i) {
        ss << std::setw(2) << static_cast<int>(data[i]);
    }

    return ss.str();
}
