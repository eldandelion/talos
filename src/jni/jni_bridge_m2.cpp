#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "jni/jni_bridge_m2_internal.hpp"
#include "jni/jni_softfp_hooks.h"
#include "jni/jni_vm_common.hpp"
#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"
#include "loader/ndk_runtime.h"
#include "loader/talos_defaults.h"
#include "loader/talos_engine.h"
#include "loader/talos_jni_runtime.hpp"

#include <jnivm.h>
#include <jnivm/class.h>
#include <jnivm/field.h>
#include <jnivm/method.h>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unistd.h>

static std::unique_ptr<jnivm::VM> g_m2_vm;
static int g_m2_rendered_frames = 0;
static JNINativeInterface g_orig_findclass_base;
static decltype(JNINativeInterface::FindClass) g_orig_findclass_fn = nullptr;
static decltype(JNINativeInterface::GetMethodID) g_orig_getmethodid_fn = nullptr;
static decltype(JNINativeInterface::GetStaticMethodID) g_orig_getstaticmethodid_fn = nullptr;
static decltype(JNINativeInterface::GetFieldID) g_orig_getfieldid_fn = nullptr;
static decltype(JNINativeInterface::GetStaticFieldID) g_orig_getstaticfieldid_fn = nullptr;

static std::string m2_class_slash_name(JNIEnv *env, jclass clazz) {
    if (!env || !clazz) return std::string();
    try {
        jnivm::ENV *nenv = jnivm::ENV::FromJNIEnv(env);
        auto cl = jnivm::JNITypes<std::shared_ptr<jnivm::Class>>::JNICast(nenv, clazz);
        if (!cl) return std::string();
        if (!cl->nativeprefix.empty()) return cl->nativeprefix;
        return cl->name;
    } catch (...) {
        return std::string();
    }
}

static jmethodID m2_GetMethodID_hook(JNIEnv *env, jclass clazz, const char *name, const char *sig) {
    jmethodID id = g_orig_getmethodid_fn ? g_orig_getmethodid_fn(env, clazz, name, sig) : nullptr;
    if (id && name && sig && talos_jni_trace_is_enabled()) {
        auto *m = reinterpret_cast<jnivm::Method *>(id);
        if (!m->native && !m->nativehandle) {
            std::string cls = m2_class_slash_name(env, clazz);
            if (!cls.empty())
                talos_jni_trace_record_probe(TALOS_HOOK_METHOD, cls.c_str(), name, sig);
        }
    }
    return id;
}

static jmethodID m2_GetStaticMethodID_hook(JNIEnv *env, jclass clazz, const char *name, const char *sig) {
    jmethodID id = g_orig_getstaticmethodid_fn ? g_orig_getstaticmethodid_fn(env, clazz, name, sig) : nullptr;
    if (id && name && sig && talos_jni_trace_is_enabled()) {
        auto *m = reinterpret_cast<jnivm::Method *>(id);
        if (!m->native && !m->nativehandle) {
            std::string cls = m2_class_slash_name(env, clazz);
            if (!cls.empty())
                talos_jni_trace_record_probe(TALOS_HOOK_STATIC_METHOD, cls.c_str(), name, sig);
        }
    }
    return id;
}

static jfieldID m2_GetFieldID_hook(JNIEnv *env, jclass clazz, const char *name, const char *sig) {
    jfieldID id = g_orig_getfieldid_fn ? g_orig_getfieldid_fn(env, clazz, name, sig) : nullptr;
    if (id && name && sig && talos_jni_trace_is_enabled()) {
        auto *f = reinterpret_cast<jnivm::Field *>(id);
        if (!f->getnativehandle && !f->setnativehandle) {
            std::string cls = m2_class_slash_name(env, clazz);
            if (!cls.empty())
                talos_jni_trace_record_probe(TALOS_HOOK_FIELD, cls.c_str(), name, sig);
        }
    }
    return id;
}

static jfieldID m2_GetStaticFieldID_hook(JNIEnv *env, jclass clazz, const char *name, const char *sig) {
    jfieldID id = g_orig_getstaticfieldid_fn ? g_orig_getstaticfieldid_fn(env, clazz, name, sig) : nullptr;
    if (id && name && sig && talos_jni_trace_is_enabled()) {
        auto *f = reinterpret_cast<jnivm::Field *>(id);
        if (!f->getnativehandle && !f->setnativehandle) {
            std::string cls = m2_class_slash_name(env, clazz);
            if (!cls.empty())
                talos_jni_trace_record_probe(TALOS_HOOK_STATIC_FIELD, cls.c_str(), name, sig);
        }
    }
    return id;
}

static jclass m2_FindClass_hook(JNIEnv *env, const char *name) {
    if (m2_is_denied_class_probe(name)) {
        m2_runtime_state().denied_probe_count.fetch_add(1);
        std::printf("[JNIVM-PROBE-DENY] FindClass(\"%s\") -> NULL\n", name);
        return nullptr;
    }
    return g_orig_findclass_fn ? g_orig_findclass_fn(env, name) : nullptr;
}

static std::once_flag g_findclass_once;

static void install_m2_jni_hooks(JNINativeInterface &iface) {
    jni_install_softfp_hooks(iface);
    std::call_once(g_findclass_once, [&iface]() {
        g_orig_findclass_base = iface;
        g_orig_findclass_fn = g_orig_findclass_base.FindClass;
        g_orig_getmethodid_fn = g_orig_findclass_base.GetMethodID;
        g_orig_getstaticmethodid_fn = g_orig_findclass_base.GetStaticMethodID;
        g_orig_getfieldid_fn = g_orig_findclass_base.GetFieldID;
        g_orig_getstaticfieldid_fn = g_orig_findclass_base.GetStaticFieldID;
    });
    iface.FindClass = m2_FindClass_hook;
    iface.GetMethodID = m2_GetMethodID_hook;
    iface.GetStaticMethodID = m2_GetStaticMethodID_hook;
    iface.GetFieldID = m2_GetFieldID_hook;
    iface.GetStaticFieldID = m2_GetStaticFieldID_hook;
}

static std::string parent_dir_of(const char *file_path) {
    if (!file_path) return "";
    std::string p(file_path);
    size_t pos = p.find_last_of('/');
    return pos != std::string::npos ? p.substr(0, pos) : ".";
}

/* libunity.so nativeFile/ApkFileSystem requires leading '/' absolute paths. */
static std::string to_absolute_path(const char *path) {
    if (!path || !*path) return "";
    char resolved[PATH_MAX];
    if (realpath(path, resolved) != nullptr) {
        return std::string(resolved);
    }
    if (path[0] == '/') {
        return std::string(path);
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) == nullptr) {
        return std::string(path);
    }
    std::string base(cwd);
    const char *rel = path;
    while (rel[0] == '.' && rel[1] == '/') {
        rel += 2;
    }
    if (rel[0] == '.' && rel[1] == '\0') {
        return base;
    }
    if (base.empty() || base.back() != '/') {
        base.push_back('/');
    }
    return base + rel;
}

int jni_m2_init(const m2_config_t *cfg) {
    if (!cfg) return -1;
    const talos_engine_desc_t *engine = talos_engine_find_mode(cfg->runtime_mode);
    if (!engine) {
        std::fprintf(stderr, "[M2] FAIL: unknown runtime_mode %d\n", (int)cfg->runtime_mode);
        return -1;
    }
    jni_m2_shutdown();

    /* Configure data + OBB roots and ensure sandbox directories exist. */
    M2RuntimeState &s = m2_runtime_state();
    s.lib_dir = to_absolute_path(cfg->lib_dir);
    s.apk_path = to_absolute_path(cfg->apk_path);
    s.obb_path = to_absolute_path(cfg->obb_path);
    s.data_dir = to_absolute_path((cfg->data_dir && *cfg->data_dir) ? cfg->data_dir : "./savedata");
    s.assets_dir = to_absolute_path(cfg->assets_dir);
    s.runtime_mode = cfg->runtime_mode;
    abi_ensure_dir_recursive(s.data_dir.c_str());
    s.data_dir = to_absolute_path(s.data_dir.c_str());
    s.files_dir = s.data_dir + "/files";
    s.cache_dir = s.data_dir + "/cache";
    s.ext_files_dir = s.data_dir + "/external_files";
    s.ext_cache_dir = s.data_dir + "/external_cache";
    s.pop_input_event = cfg->pop_input_event;
    s.pop_focus_event = cfg->pop_focus_event;
    s.is_gamepad_present = cfg->is_gamepad_present;
    s.get_gamepad_name = cfg->get_gamepad_name;
    s.on_input_injected = cfg->on_input_injected;
    s.poll_sensor_sample = cfg->poll_sensor_sample;

    abi_set_data_root(s.data_dir.c_str());
    abi_ensure_dir_recursive(s.files_dir.c_str());
    abi_ensure_dir_recursive(s.cache_dir.c_str());
    abi_ensure_dir_recursive(s.ext_files_dir.c_str());
    abi_ensure_dir_recursive(s.ext_cache_dir.c_str());
    if (!s.obb_path.empty()) {
        abi_set_obb_root(parent_dir_of(s.obb_path.c_str()).c_str());
    }

    s.package_name = (cfg->package_name && *cfg->package_name) ? cfg->package_name : "com.example.app";
    if (cfg->activity_class && *cfg->activity_class) {
        std::string cls = cfg->activity_class;
        for (char &ch : cls) {
            if (ch == '.') ch = '/';
        }
        s.activity_class = std::move(cls);
    } else {
        s.activity_class = engine->default_activity
                               ? engine->default_activity
                               : talos_engine_default()->default_activity;
    }
    s.version_code = cfg->version_code > 0 ? cfg->version_code : 1;
    s.version_name = (cfg->version_name && *cfg->version_name) ? cfg->version_name : "1.0";
    s.display_width = cfg->display_width > 0 ? cfg->display_width : TALOS_DEFAULT_WIDTH;
    s.display_height = cfg->display_height > 0 ? cfg->display_height : TALOS_DEFAULT_HEIGHT;
    s.display_dpi = cfg->display_dpi > 0 ? cfg->display_dpi : TALOS_DEFAULT_DPI;

    if (cfg->device_profile) {
        const m2_device_profile_t *dp = cfg->device_profile;
        if (dp->model && *dp->model) s.device_model = dp->model;
        if (dp->manufacturer && *dp->manufacturer) s.device_mfr = dp->manufacturer;
        if (dp->device && *dp->device) s.device_name = dp->device;
        if (dp->hardware && *dp->hardware) s.device_hw = dp->hardware;
        if (dp->abi && *dp->abi) s.device_abi = dp->abi;
        if (dp->build_id && *dp->build_id) s.build_id = dp->build_id;
        if (dp->release && *dp->release) s.build_release = dp->release;
        if (dp->incremental && *dp->incremental) s.build_incremental = dp->incremental;
        if (dp->sdk_int > 0) s.build_sdk_int = dp->sdk_int;
    }

    s.extra_settings.clear();
    if (cfg->extra_settings && cfg->extra_setting_count > 0) {
        s.extra_settings.reserve(cfg->extra_setting_count);
        for (size_t i = 0; i < cfg->extra_setting_count; i++) {
            const m2_unity_setting_t &in = cfg->extra_settings[i];
            if (!in.key || !*in.key) continue;
            M2UnitySetting out;
            out.key = in.key;
            out.type = in.type;
            out.bool_val = (in.bool_val != 0);
            out.int_val = in.int_val;
            out.str_val = in.str_val ? in.str_val : "";
            s.extra_settings.push_back(std::move(out));
        }
    }

    s.extra_denied_prefixes.clear();
    if (cfg->denied_class_prefixes && cfg->denied_class_prefix_count > 0) {
        s.extra_denied_prefixes.reserve(cfg->denied_class_prefix_count);
        for (size_t i = 0; i < cfg->denied_class_prefix_count; i++) {
            if (cfg->denied_class_prefixes[i] && *cfg->denied_class_prefixes[i]) {
                s.extra_denied_prefixes.emplace_back(cfg->denied_class_prefixes[i]);
            }
        }
    }

    abi_set_package_name(s.package_name.c_str());
    abi_set_device_props(s.device_model.c_str(), s.device_mfr.c_str(), s.device_hw.c_str());
    ndk_asset_manager_set_sources(s.assets_dir.empty() ? nullptr : s.assets_dir.c_str(),
                                  s.apk_path.empty() ? nullptr : s.apk_path.c_str());
    ndk_native_window_set_size(s.display_width, s.display_height);

    /* Upgrade EGL/GLESv2 symbols to headless M2 implementation unless M3 already registered them. */
    if (!cfg || !cfg->use_external_egl) {
        size_t n_egl = 0;
        const so_default_dynlib *egl_tbl = egl_gles_m2_get_entries(&n_egl);
        if (talos_dynlib_register(egl_tbl, n_egl) != 0) {
            std::fprintf(stderr, "[M2] FAIL: unable to register headless EGL/GLESv2 table\n");
            return -1;
        }
    }

    g_m2_vm = jni_vm_create(install_m2_jni_hooks);

    if (cfg->generate_config_path) {
        talos_jni_trace_enable(cfg->generate_config_path, cfg->apk_path,
                               cfg->package_name, cfg->activity_class);
    }

    auto env = g_m2_vm->GetEnv();
    m2_register_all_classes(env.get());
    if (cfg->on_register_jni) {
        cfg->on_register_jni(env.get(), cfg->hook_user_data);
    }
    if (cfg->jni_hooks && cfg->jni_hook_count > 0) {
        int installed = talos_jni_runtime_register_hooks(env.get(),
            (const talos_jni_hook_entry_t *)cfg->jni_hooks, cfg->jni_hook_count);
        if (installed < 0 || (size_t)installed != cfg->jni_hook_count) {
            std::fprintf(stderr, "[JNI-HOOK] WARN: installed %d of %zu configured hook(s)\n",
                         installed, cfg->jni_hook_count);
        }
        if (installed < 0) {
            jni_m2_shutdown();
            return -1;
        }
    }
    return 0;
}

void jni_m2_shutdown(void) {
    talos_jni_trace_flush_to_file();
    /* M2 owns the dlsym interposer registry: drop hooks once the VM is shut down. */
    abi_dlsym_clear_interposers();
    m2_runtime_reset_state();
    g_m2_rendered_frames = 0;
    jni_vm_destroy(g_m2_vm);
}

void *jni_m2_get_javavm_softfp(void) {
    return g_m2_vm ? (void *)g_m2_vm->GetJavaVM() : nullptr;
}

void *jni_m2_get_jnienv_softfp(void) {
    if (!g_m2_vm) return nullptr;
    JNIEnv *env = nullptr;
    g_m2_vm->GetJavaVM()->AttachCurrentThread(&env, nullptr);
    return (void *)env;
}

int jni_m2_get_denied_probe_count(void) {
    return m2_runtime_state().denied_probe_count.load();
}

int jni_m2_get_rendered_frames(void) {
    return g_m2_rendered_frames;
}

void m2_set_rendered_frames(int count) {
    g_m2_rendered_frames = count;
}

/* Request the M2 frame loop to stop; used by game wrappers that expose an
 * explicit quit/terminate Java hook. */
void jni_m2_request_quit(void) {
    m2_runtime_state().quit_requested.store(true);
}

int jni_m2_is_quit_requested(void) {
    return m2_runtime_state().quit_requested.load() ? 1 : 0;
}

void jni_m2_dump_classes(const char *out_path) {
#ifdef JNI_DEBUG
    if (g_m2_vm && out_path && *out_path) {
        g_m2_vm->GenerateClassDump(out_path);
    }
#else
    (void)out_path;
#endif
}

so_module *find_module_by_name_or_symbol(so_module *mods, size_t mod_count,
                                         const char *preferred_name, const char *sym_name) {
    if (!mods || mod_count == 0) return nullptr;
    if (preferred_name && *preferred_name) {
        size_t plen = std::strlen(preferred_name);
        for (size_t i = 0; i < mod_count; i++) {
            size_t nlen = std::strlen(mods[i].name);
            const char *base = std::strrchr(mods[i].name, '/');
            base = base ? base + 1 : mods[i].name;
            if (std::strcmp(base, preferred_name) == 0 ||
                (nlen >= plen && std::strcmp(mods[i].name + nlen - plen, preferred_name) == 0)) {
                return &mods[i];
            }
        }
    }
    if (sym_name && *sym_name) {
        for (size_t i = 0; i < mod_count; i++) {
            if (so_symbol(&mods[i], sym_name) != 0) {
                return &mods[i];
            }
        }
    }
    return nullptr;
}

int jni_m2_boot_and_run(so_module *mods, size_t mod_count, const m2_config_t *cfg) {
    if (!g_m2_vm || !mods || mod_count == 0 || !cfg) return -1;

    so_module *il2cpp_mod = find_module_by_name_or_symbol(mods, mod_count, cfg->il2cpp_lib_name, "il2cpp_init");
    if (il2cpp_mod && so_symbol(il2cpp_mod, "il2cpp_init") != 0) {
        if (gc_bridge_init(il2cpp_mod) != 0) {
            return -1;
        }
    }

    if (cfg->on_modules_loaded) {
        if (cfg->on_modules_loaded(mods, mod_count, cfg->hook_user_data) != 0) {
            std::fprintf(stderr, "[M2] FAIL: on_modules_loaded hook failed\n");
            return -1;
        }
    }

    auto env = g_m2_vm->GetEnv();
    if (cfg->on_boot_and_run) {
        return cfg->on_boot_and_run(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
    }
    const talos_engine_desc_t *engine = talos_engine_find_mode(cfg->runtime_mode);
    if (!engine) {
        std::fprintf(stderr, "[M2] FAIL: no engine descriptor for runtime_mode %d\n",
                     (int)cfg->runtime_mode);
        return -1;
    }
    if (!engine->boot) {
        std::fprintf(stderr, "[M2] FAIL: engine '%s' has no runtime boot implementation\n",
                     engine->id);
        return -1;
    }
    return engine->boot(mods, mod_count, cfg, env.get(), cfg->hook_user_data);
}

jnivm::ENV *m2_get_cpp_env(void) {
    return g_m2_vm ? g_m2_vm->GetEnv().get() : nullptr;
}
