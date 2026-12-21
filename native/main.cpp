// XiaomiPlayStoreFix: Zygisk module that disables Play Store's Cronet path (no Xposed framework needed).
//
// preAppSpecialize (still zygote context): for Play Store processes only, load the embedded
// LSPlant library from a memfd and initialise it against libart.
// postAppSpecialize: load the embedded dex and let its Java code install the hooks.

#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>

#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <string>
#include <string_view>

#include "elf_symbols.hpp"
#include "third_party/And64InlineHook.hpp"
#include "third_party/lsplant.hpp"
#include "third_party/zygisk.hpp"

#define TAG "XiaomiPlayStoreFix"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

// Embedded payloads (paths supplied by the build script).
#define INCBIN(name, path)                                                     \
    __asm__(".section .rodata\n.balign 16\n.global " #name "_start\n" #name   \
            "_start:\n.incbin \"" path "\"\n.global " #name "_end\n" #name    \
            "_end:\n.byte 0\n.previous\n");                                    \
    extern "C" const unsigned char name##_start[];                             \
    extern "C" const unsigned char name##_end[];

INCBIN(lsplant_so, LSPLANT_SO_PATH)
INCBIN(classes_dex, CLASSES_DEX_PATH)

namespace {

constexpr std::string_view kTargetPackage = "com.android.vending";

using InitFn = bool (*)(JNIEnv *, const lsplant::InitInfo &);
using HookFn = jobject (*)(JNIEnv *, jobject, jobject, jobject);

HookFn g_hook = nullptr;

// LSPlant 6.4 requests the target's DEX shorty synchronously while building its hook stub.
// Some ART builds expose neither spelling of this private helper.
constexpr std::string_view kShorty = "_ZN3art15GetMethodShortyEP7_JNIEnvP10_jmethodID";
constexpr std::string_view kLocalShorty = "_ZN3artL15GetMethodShortyEP7_JNIEnvP10_jmethodID";
bool g_use_reflected_shorty = false;
struct HookSignature {
    jmethodID method;
    const char *shorty;
};
thread_local HookSignature current_signature{};

const char *ReflectedShorty(JNIEnv *, jmethodID method) {
    if (method && method == current_signature.method) return current_signature.shorty;
    LOGE("unexpected method in GetMethodShorty fallback");
    return "";  // LSPlant rejects an empty signature.
}

// ---------- libart symbol resolution (.symtab and .dynsym from the file on disk) ----------

class ElfSymbols {
public:
    bool Open() {
        dl_iterate_phdr(
            [](dl_phdr_info *info, size_t, void *self) -> int {
                std::string_view name = info->dlpi_name ? info->dlpi_name : "";
                if (name.size() >= 10 && name.substr(name.size() - 10) == "/libart.so") {
                    auto *s = static_cast<ElfSymbols *>(self);
                    s->bias_ = info->dlpi_addr;
                    s->path_ = name;
                    return 1;
                }
                return 0;
            },
            this);
        if (path_.empty()) return false;

        int fd = open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        struct stat st {};
        if (fstat(fd, &st) != 0 || st.st_size <= 0) {
            close(fd);
            return false;
        }
        size_t size = st.st_size;
        void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (map == MAP_FAILED) return false;
        if (!ReadArtSymbols({static_cast<const char *>(map), size}, bias_, symbols_)) {
            munmap(map, size);
            return false;
        }
        // LSPlant may look up names in this mapping for the rest of the process.
        return true;
    }

    void *Find(std::string_view name) const {
        auto it = symbols_.find(name);
        if (it != symbols_.end()) return reinterpret_cast<void *>(it->second);

        // Clang can append .__uniq.<decimal> to internal ART functions. Never
        // substitute an overload, a compiler clone, or an ambiguous local symbol.
        if (!name.starts_with("_ZN3artL")) return nullptr;
        uintptr_t match = 0;
        for (const auto &[symbol, addr] : symbols_) {
            if (!symbol.starts_with(name)) continue;
            auto suffix = symbol.substr(name.size());
            if (!suffix.starts_with(".__uniq.")) continue;
            suffix.remove_prefix(8);
            if (suffix.empty() || suffix.find_first_not_of("0123456789") != suffix.npos) continue;
            if (match && match != addr) return nullptr;
            match = addr;
        }
        if (match) LOGI("resolved compiler-suffixed ART symbol: %.*s", int(name.size()), name.data());
        return reinterpret_cast<void *>(match);
    }

    void *FindPrefix(std::string_view prefix) const {
        for (auto &[name, addr] : symbols_) {
            if (name.substr(0, prefix.size()) == prefix) return reinterpret_cast<void *>(addr);
        }
        return nullptr;
    }

private:
    std::string path_;
    uintptr_t bias_ = 0;
    SymbolIndex symbols_;
};

// ---------- LSPlant loading ----------

bool LoadLsplant(JNIEnv *env) {
    size_t len = lsplant_so_end - lsplant_so_start;
    int fd = memfd_create("xiaomiplaystorefix-lsplant", MFD_CLOEXEC);
    if (fd < 0 || write(fd, lsplant_so_start, len) != static_cast<ssize_t>(len)) {
        LOGE("memfd for lsplant failed: %s", strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    android_dlextinfo ext{};
    ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD;
    ext.library_fd = fd;
    void *handle = android_dlopen_ext("libxiaomiplaystorefix_lsplant.so", RTLD_NOW, &ext);
    close(fd);
    if (!handle) {
        LOGE("dlopen lsplant failed: %s", dlerror());
        return false;
    }

    auto init = reinterpret_cast<InitFn>(
        dlsym(handle, "_ZN7lsplant2v24InitEP7_JNIEnvRKNS0_8InitInfoE"));
    g_hook = reinterpret_cast<HookFn>(
        dlsym(handle, "_ZN7lsplant2v24HookEP7_JNIEnvP8_jobjectS4_S4_"));
    if (!init || !g_hook) {
        LOGE("lsplant symbols missing");
        return false;
    }

    // LSPlant may resolve symbols after Init returns, so the table lives for the process.
    static ElfSymbols art;
    if (!art.Open()) {
        LOGE("cannot read libart symbols");
        return false;
    }
    g_use_reflected_shorty = !art.Find(kShorty) && !art.Find(kLocalShorty);
    if (g_use_reflected_shorty) LOGI("ART GetMethodShorty unavailable; using reflection");
    lsplant::InitInfo info{
        .inline_hooker =
            [](void *target, void *hooker) -> void * {
                void *backup = nullptr;
                A64HookFunction(target, hooker, &backup);
                return backup;
            },
        .inline_unhooker = [](void *) { return false; },
        .art_symbol_resolver = [](std::string_view name) {
            if (g_use_reflected_shorty && (name == kShorty || name == kLocalShorty))
                return reinterpret_cast<void *>(ReflectedShorty);
            return art.Find(name);
        },
        .art_symbol_prefix_resolver = [](std::string_view p) { return art.FindPrefix(p); },
        .generated_class_name = "XiaomiPlayStoreFixHooker_",
        .generated_source_name = "XiaomiPlayStoreFix",
    };
    bool ok = init(env, info);
    if (!ok) LOGE("lsplant init failed");
    return ok;
}

// ---------- JNI bridge for xiaomiplaystorefix.Main ----------

jobject JNICALL NativeHook(JNIEnv *env, jclass main, jobject target, jobject hooker, jobject callback) {
    if (!target || !hooker || !callback) return nullptr;
    if (!g_use_reflected_shorty) return g_hook(env, target, hooker, callback);

    auto method = env->FromReflectedMethod(target);
    if (!method || env->ExceptionCheck()) return nullptr;
    auto get_shorty = env->GetStaticMethodID(
        main, "shorty", "(Ljava/lang/reflect/Method;)Ljava/lang/String;");
    if (!get_shorty) return nullptr;
    auto signature = static_cast<jstring>(env->CallStaticObjectMethod(main, get_shorty, target));
    if (env->ExceptionCheck() || !signature) return nullptr;
    const char *shorty = env->GetStringUTFChars(signature, nullptr);
    if (!shorty) return nullptr;
    auto previous = current_signature;
    current_signature = {method, shorty};
    auto backup = g_hook(env, target, hooker, callback);
    current_signature = previous;
    env->ReleaseStringUTFChars(signature, shorty);
    return backup;
}

bool ClearException(JNIEnv *env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}

class XiaomiPlayStoreFix : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api *api, JNIEnv *env) override {
        api_ = api;
        env_ = env;
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
        if (!IsTarget(args->nice_name)) {
            api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }
        CacheHiddenApiExemption();
        active_ = LoadLsplant(env_);
        if (ClearException(env_)) active_ = false;
        LOGI("pre-specialize: lsplant %s", active_ ? "ready" : "unavailable");
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
        if (!active_) return;
        ExemptHiddenApis();
        LoadDexAndInit();
    }

private:
    bool CheckJni(bool success, const char *operation) {
        if (!ClearException(env_) && success) return true;
        LOGE("JNI failure: %s", operation);
        return false;
    }

    bool IsTarget(jstring nice_name) {
        if (!nice_name) return false;
        const char *name = env_->GetStringUTFChars(nice_name, nullptr);
        if (!CheckJni(name != nullptr, "read process name")) return false;
        std::string_view n(name);
        bool match = n == kTargetPackage ||
                     (n.size() > kTargetPackage.size() && n.substr(0, kTargetPackage.size()) ==
                          kTargetPackage && n[kTargetPackage.size()] == ':');
        env_->ReleaseStringUTFChars(nice_name, name);
        return match;
    }

    // Hidden API checks happen at lookup time, so resolve VMRuntime before the app policy applies.
    void CacheHiddenApiExemption() {
        jclass cls = env_->FindClass("dalvik/system/VMRuntime");
        if (!CheckJni(cls != nullptr, "find VMRuntime")) return;
        get_runtime_ = env_->GetStaticMethodID(cls, "getRuntime", "()Ldalvik/system/VMRuntime;");
        if (!CheckJni(get_runtime_ != nullptr, "resolve VMRuntime.getRuntime")) return;
        set_exemptions_ =
            env_->GetMethodID(cls, "setHiddenApiExemptions", "([Ljava/lang/String;)V");
        if (!CheckJni(set_exemptions_ != nullptr, "resolve setHiddenApiExemptions")) return;
        vm_runtime_ = static_cast<jclass>(env_->NewGlobalRef(cls));
        CheckJni(vm_runtime_ != nullptr, "retain VMRuntime");
    }

    void ExemptHiddenApis() {
        if (!vm_runtime_ || !get_runtime_ || !set_exemptions_) return;
        jobject runtime = env_->CallStaticObjectMethod(vm_runtime_, get_runtime_);
        if (!CheckJni(runtime != nullptr, "call VMRuntime.getRuntime")) return;
        jclass string_class = env_->FindClass("java/lang/String");
        if (!CheckJni(string_class != nullptr, "find String")) return;
        jstring prefix = env_->NewStringUTF("L");
        if (!CheckJni(prefix != nullptr, "allocate exemption prefix")) return;
        jobjectArray prefixes = env_->NewObjectArray(1, string_class, prefix);
        if (!CheckJni(prefixes != nullptr, "allocate exemption array")) return;
        env_->CallVoidMethod(runtime, set_exemptions_, prefixes);
        CheckJni(true, "call setHiddenApiExemptions");
    }

    void LoadDexAndInit() {
        JNIEnv *env = env_;
        size_t len = classes_dex_end - classes_dex_start;
        // ART copies the dex out of the buffer; the embedded data stays valid regardless.
        jobject buffer =
            env->NewDirectByteBuffer(const_cast<unsigned char *>(classes_dex_start), len);

        if (!CheckJni(buffer != nullptr, "wrap embedded DEX")) return;
        jclass cl_class = env->FindClass("java/lang/ClassLoader");
        if (!CheckJni(cl_class != nullptr, "find ClassLoader")) return;
        auto get_system = env->GetStaticMethodID(cl_class, "getSystemClassLoader", "()Ljava/lang/ClassLoader;");
        if (!CheckJni(get_system != nullptr, "resolve getSystemClassLoader")) return;
        jobject system_cl = env->CallStaticObjectMethod(cl_class, get_system);
        if (!CheckJni(system_cl != nullptr, "get system class loader")) return;
        jclass imcl_class = env->FindClass("dalvik/system/InMemoryDexClassLoader");
        if (!CheckJni(imcl_class != nullptr, "find InMemoryDexClassLoader")) return;
        auto ctor = env->GetMethodID(imcl_class, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
        if (!CheckJni(ctor != nullptr, "resolve DEX loader constructor")) return;
        jobject loader = env->NewObject(imcl_class, ctor, buffer, system_cl);
        if (!CheckJni(loader != nullptr, "create DEX class loader")) return;

        auto load = env->GetMethodID(cl_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (!CheckJni(load != nullptr, "resolve loadClass")) return;
        jstring name = env->NewStringUTF("xiaomiplaystorefix.Main");
        if (!CheckJni(name != nullptr, "allocate Main class name")) return;
        auto main_class = static_cast<jclass>(env->CallObjectMethod(loader, load, name));
        if (!CheckJni(main_class != nullptr, "load xiaomiplaystorefix.Main")) return;

        JNINativeMethod natives[] = {
            {"hook",
             "(Ljava/lang/reflect/Member;Ljava/lang/Object;Ljava/lang/reflect/Method;)"
             "Ljava/lang/reflect/Method;",
             reinterpret_cast<void *>(NativeHook)},
        };
        if (!CheckJni(env->RegisterNatives(main_class, natives, 1) == JNI_OK, "RegisterNatives")) return;
        auto init = env->GetStaticMethodID(main_class, "init", "()V");
        if (!CheckJni(init != nullptr, "resolve Main.init")) return;
        // Retain hook classes before init can install any callbacks.
        if (!CheckJni(env->NewGlobalRef(loader) != nullptr, "retain DEX loader")) return;
        env->CallStaticVoidMethod(main_class, init);
        CheckJni(true, "Main.init");
    }

    zygisk::Api *api_ = nullptr;
    JNIEnv *env_ = nullptr;
    bool active_ = false;
    jclass vm_runtime_ = nullptr;
    jmethodID get_runtime_ = nullptr;
    jmethodID set_exemptions_ = nullptr;
};

}  // namespace

REGISTER_ZYGISK_MODULE(XiaomiPlayStoreFix)
