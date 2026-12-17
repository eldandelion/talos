#include "jni/android_classes_m2_internal.hpp"
#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

std::string prefs_file_path(const M2RuntimeState &s, const std::string &prefs_key) {
    if (s.data_dir.empty()) return "";
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    return s.data_dir + "/shared_prefs/" + key + ".tsv";
}

std::string escape_pref_field(const std::string &in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out.push_back((char)c);
    }
    return out;
}

std::string unescape_pref_field(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            char n = in[++i];
            if (n == '\\') out.push_back('\\');
            else if (n == 't') out.push_back('\t');
            else if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else out.push_back(n);
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

} /* namespace */

std::string normalize_prefs_key(const std::string &name) {
    if (name.empty()) return "playerprefs";
    std::string lower;
    lower.reserve(name.size());
    for (unsigned char c : name) {
        lower.push_back((char)std::tolower(c));
    }
    if (lower.find("playerprefs") != std::string::npos) {
        return "playerprefs";
    }
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-') {
            out.push_back((char)c);
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "playerprefs" : out;
}

bool save_shared_prefs_to_disk(M2RuntimeState &s, const std::string &prefs_key) {
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    std::string dst = prefs_file_path(s, key);
    if (dst.empty()) return false;
    std::string dir = s.data_dir + "/shared_prefs";
    if (abi_ensure_dir_recursive(dir.c_str()) != 0) return false;

    static std::atomic<uint64_t> tmp_seq{0};
    char tmp_buf[64];
    std::snprintf(tmp_buf, sizeof(tmp_buf), ".tmp.%ld.%llu",
                  (long)getpid(), (unsigned long long)tmp_seq.fetch_add(1));
    std::string tmp = dst + tmp_buf;
    FILE *fp = std::fopen(tmp.c_str(), "wb");
    if (!fp) return false;

    std::unordered_map<std::string, bool> bools_snap;
    std::unordered_map<std::string, int32_t> ints_snap;
    std::unordered_map<std::string, float> floats_snap;
    std::unordered_map<std::string, std::string> strings_snap;
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        const auto &b = s.prefs_buckets[key];
        bools_snap = b.bools;
        ints_snap = b.ints;
        floats_snap = b.floats;
        strings_snap = b.strings;
    }

    bool ok = true;
    for (const auto &kv : bools_snap) {
        if (std::fprintf(fp, "B\t%s\t%d\n", escape_pref_field(kv.first).c_str(), kv.second ? 1 : 0) < 0) {
            ok = false;
            break;
        }
    }
    if (ok) {
        for (const auto &kv : ints_snap) {
            if (std::fprintf(fp, "I\t%s\t%d\n", escape_pref_field(kv.first).c_str(), (int)kv.second) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok) {
        for (const auto &kv : floats_snap) {
            if (std::fprintf(fp, "F\t%s\t%.9g\n", escape_pref_field(kv.first).c_str(), (double)kv.second) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok) {
        for (const auto &kv : strings_snap) {
            if (std::fprintf(fp, "S\t%s\t%s\n",
                             escape_pref_field(kv.first).c_str(),
                             escape_pref_field(kv.second).c_str()) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok && (std::ferror(fp) || std::fflush(fp) != 0 || fsync(fileno(fp)) != 0)) {
        ok = false;
    }
    if (std::fclose(fp) != 0) {
        ok = false;
    }
    if (!ok || std::rename(tmp.c_str(), dst.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

void ensure_shared_prefs_loaded(M2RuntimeState &s, const std::string &prefs_key) {
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        if (s.prefs_buckets[key].loaded_from_disk) return;
    }
    std::string src = prefs_file_path(s, key);
    if (src.empty()) {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        s.prefs_buckets[key].loaded_from_disk = true;
        return;
    }
    std::ifstream ifs(src, std::ios::binary);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    M2SharedPrefsBucket &bucket = s.prefs_buckets[key];
    bucket.loaded_from_disk = true;
    if (!ifs.is_open()) return;
    std::string rec;
    while (std::getline(ifs, rec)) {
        if (!rec.empty() && rec.back() == '\r') rec.pop_back();
        size_t t1 = rec.find('\t');
        if (t1 == std::string::npos || t1 != 1) continue;
        size_t t2 = rec.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        char kind = rec[0];
        std::string k = unescape_pref_field(rec.substr(t1 + 1, t2 - (t1 + 1)));
        std::string val = unescape_pref_field(rec.substr(t2 + 1));
        if (kind == 'B') {
            bucket.bools[k] = (std::atoi(val.c_str()) != 0);
        } else if (kind == 'I') {
            bucket.ints[k] = (int32_t)std::strtol(val.c_str(), nullptr, 10);
        } else if (kind == 'F') {
            bucket.floats[k] = std::strtof(val.c_str(), nullptr);
        } else if (kind == 'S') {
            bucket.strings[k] = val;
        }
    }
}

/* Global static field storage for Android constants */
jint g_context_mode_private = 0;
jint g_context_bind_auto_create = 1;
std::shared_ptr<jnivm::String> g_ctx_window_svc;
std::shared_ptr<jnivm::String> g_ctx_vibrator_svc;
std::shared_ptr<jnivm::String> g_ctx_conn_svc;
std::shared_ptr<jnivm::String> g_ctx_audio_svc;
std::shared_ptr<jnivm::String> g_ctx_router_svc;
std::shared_ptr<jnivm::String> g_ctx_tel_svc;
std::shared_ptr<jnivm::String> g_ctx_disp_svc;
std::shared_ptr<jnivm::String> g_ctx_sensor_svc;

jint g_pm_get_meta_data = 128;
jint g_pm_permission_granted = 0;
std::shared_ptr<jnivm::String> g_pm_feat_low_latency;

jint g_am_stream_music = 3;
jint g_am_focus_gain = 1;
jint g_am_focus_granted = 1;
std::shared_ptr<jnivm::String> g_am_prop_sample_rate;
std::shared_ptr<jnivm::String> g_am_prop_frames;

jint g_mr_route_live_video = 2;
jint g_cm_type_mobile = 0;
jint g_wmlp_keep_screen_on = 128;
jint g_ai_orient_unspec = -1;
jint g_ai_orient_landscape = 0;
jint g_ai_orient_portrait = 1;
jint g_ai_orient_sensor = 4;
jint g_ai_orient_sensor_land = 6;
jint g_ai_orient_sensor_port = 7;
jint g_ai_orient_rev_land = 8;
jint g_ai_orient_rev_port = 9;
jint g_ai_orient_full_sensor = 10;

jint g_ke_vol_up = 24;
jint g_ke_vol_down = 25;
jint g_ke_zoom_in = 168;
jint g_ke_zoom_out = 169;

std::shared_ptr<jnivm::String> g_build_inc;
std::shared_ptr<jnivm::String> g_build_rel;
std::shared_ptr<jnivm::String> g_build_id;
std::shared_ptr<jnivm::String> g_build_device;
std::shared_ptr<jnivm::String> g_build_mfr;
std::shared_ptr<jnivm::String> g_build_model;
std::shared_ptr<jnivm::String> g_build_tags;
std::shared_ptr<jnivm::String> g_build_hw;
std::shared_ptr<jnivm::String> g_build_abi;
std::shared_ptr<jnivm::String> g_env_media_mounted;
std::shared_ptr<jnivm::String> g_set_android_id;
std::shared_ptr<jnivm::String> g_set_screen_off;
std::shared_ptr<jnivm::String> g_perm_read_phone;
std::shared_ptr<jnivm::String> g_perm_vibrate;
std::shared_ptr<jnivm::String> g_intent_action_view;
std::shared_ptr<JavaActivity>  g_unity_current_activity;

void init_static_strings(jnivm::ENV *env) {
    const M2RuntimeState &s = m2_runtime_state();
    g_ctx_window_svc    = make_jstr(env, "window");
    g_ctx_vibrator_svc  = make_jstr(env, "vibrator");
    g_ctx_conn_svc      = make_jstr(env, "connectivity");
    g_ctx_audio_svc     = make_jstr(env, "audio");
    g_ctx_router_svc    = make_jstr(env, "media_router");
    g_ctx_tel_svc       = make_jstr(env, "phone");
    g_ctx_disp_svc      = make_jstr(env, "display");
    g_ctx_sensor_svc    = make_jstr(env, "sensor");
    g_pm_feat_low_latency = make_jstr(env, "android.hardware.audio.low_latency");
    g_am_prop_sample_rate = make_jstr(env, "android.media.property.OUTPUT_SAMPLE_RATE");
    g_am_prop_frames    = make_jstr(env, "android.media.property.OUTPUT_FRAMES_PER_BUFFER");
    g_build_inc         = make_jstr(env, s.build_incremental);
    g_build_rel         = make_jstr(env, s.build_release);
    g_build_id          = make_jstr(env, s.build_id);
    g_build_device      = make_jstr(env, s.device_name);
    g_build_mfr         = make_jstr(env, s.device_mfr);
    g_build_model       = make_jstr(env, s.device_model);
    g_build_tags        = make_jstr(env, "release-keys");
    g_build_hw          = make_jstr(env, s.device_hw);
    g_build_abi         = make_jstr(env, s.device_abi);
    g_env_media_mounted = make_jstr(env, "mounted");
    g_set_android_id    = make_jstr(env, "android_id");
    g_set_screen_off    = make_jstr(env, "screen_off_timeout");
    g_perm_read_phone   = make_jstr(env, "android.permission.READ_PHONE_STATE");
    g_perm_vibrate      = make_jstr(env, "android.permission.VIBRATE");
    g_intent_action_view= make_jstr(env, "android.intent.action.VIEW");
}

void reset_m2_class_globals(void) {
    g_context_mode_private = 0;
    g_context_bind_auto_create = 1;
    g_pm_get_meta_data = 128;
    g_pm_permission_granted = 0;
    g_am_stream_music = 3;
    g_am_focus_gain = 1;
    g_am_focus_granted = 1;
    g_mr_route_live_video = 2;
    g_cm_type_mobile = 0;
    g_wmlp_keep_screen_on = 128;
    g_ai_orient_unspec = -1;
    g_ai_orient_landscape = 0;
    g_ai_orient_portrait = 1;
    g_ai_orient_sensor = 4;
    g_ai_orient_sensor_land = 6;
    g_ai_orient_sensor_port = 7;
    g_ai_orient_rev_land = 8;
    g_ai_orient_rev_port = 9;
    g_ai_orient_full_sensor = 10;
    g_ke_vol_up = 24;
    g_ke_vol_down = 25;
    g_ke_zoom_in = 168;
    g_ke_zoom_out = 169;
    g_ctx_window_svc.reset();
    g_ctx_vibrator_svc.reset();
    g_ctx_conn_svc.reset();
    g_ctx_audio_svc.reset();
    g_ctx_router_svc.reset();
    g_ctx_tel_svc.reset();
    g_ctx_disp_svc.reset();
    g_ctx_sensor_svc.reset();
    g_pm_feat_low_latency.reset();
    g_am_prop_sample_rate.reset();
    g_am_prop_frames.reset();
    g_build_inc.reset();
    g_build_rel.reset();
    g_build_id.reset();
    g_build_device.reset();
    g_build_mfr.reset();
    g_build_model.reset();
    g_build_tags.reset();
    g_build_hw.reset();
    g_build_abi.reset();
    g_env_media_mounted.reset();
    g_set_android_id.reset();
    g_set_screen_off.reset();
    g_perm_read_phone.reset();
    g_perm_vibrate.reset();
    g_intent_action_view.reset();
    g_unity_current_activity.reset();
}

void register_framework_types(jnivm::ENV *env) {
    env->GetClass<JavaBundle>("android/os/Bundle");
    env->GetClass<JavaComponentName>("android/content/ComponentName");
    env->GetClass<JavaUri>("android/net/Uri");
    env->GetClass<JavaIntent>("android/content/Intent");
    env->GetClass<JavaContentResolver>("android/content/ContentResolver");
    env->GetClass<JavaSharedPreferencesEditor>("android/content/SharedPreferences$Editor");
    env->GetClass<JavaSharedPreferences>("android/content/SharedPreferences");
    env->GetClass<JavaPackageItemInfo>("android/content/pm/PackageItemInfo");
    env->GetClass<JavaApplicationInfo>("android/content/pm/ApplicationInfo");
    env->GetClass<JavaActivityInfo>("android/content/pm/ActivityInfo");
    env->GetClass<JavaResolveInfo>("android/content/pm/ResolveInfo");
    env->GetClass<JavaPackageInfo>("android/content/pm/PackageInfo");
    env->GetClass<JavaPackageManager>("android/content/pm/PackageManager");

    env->GetClass<JavaDisplayMetrics>("android/util/DisplayMetrics");
    env->GetClass<JavaDisplay>("android/view/Display");
    env->GetClass<JavaWindowManager>("android/view/WindowManager");
    env->GetClass<JavaWindowManagerLayoutParams>("android/view/WindowManager$LayoutParams");
    env->GetClass<JavaSurface>("android/view/Surface");
    env->GetClass<JavaView>("android/view/View");
    env->GetClass<JavaWindow>("android/view/Window");
    env->GetClass<JavaDisplayManager>("android/hardware/display/DisplayManager");
    env->GetClass<JavaAudioManager>("android/media/AudioManager");
    env->GetClass<JavaAudioSystem>("android/media/AudioSystem");
    env->GetClass<JavaMediaRouterRouteInfo>("android/media/MediaRouter$RouteInfo");
    env->GetClass<JavaMediaRouter>("android/media/MediaRouter");
    env->GetClass<JavaNetworkInfo>("android/net/NetworkInfo");
    env->GetClass<JavaConnectivityManager>("android/net/ConnectivityManager");
    env->GetClass<JavaTelephonyManager>("android/telephony/TelephonyManager");
    env->GetClass<JavaVibrator>("android/os/Vibrator");
    env->GetClass<JavaInputDeviceMotionRange>("android/view/InputDevice$MotionRange");
    env->GetClass<JavaInputDevice>("android/view/InputDevice");
    env->GetClass<JavaInputEvent>("android/view/InputEvent");
    env->GetClass<JavaKeyEvent>("android/view/KeyEvent");
    env->GetClass<JavaMotionEvent>("android/view/MotionEvent");
    env->GetClass<JavaKeyCharacterMap>("android/view/KeyCharacterMap");
    env->GetClass<JavaMimeTypeMap>("android/webkit/MimeTypeMap");

    env->GetClass<JavaServiceConnection>("android/content/ServiceConnection");
    env->GetClass<JavaLog>("android/util/Log");
    env->GetClass<JavaAssetManager>("android/content/res/AssetManager");
    env->GetClass<JavaContext>("android/content/Context");
    env->GetClass<JavaActivity>("android/app/Activity");
    env->GetClass<JavaNativeActivity>("android/app/NativeActivity");
    env->GetClass<JavaApplicationErrorReport>("android/app/ApplicationErrorReport");
}

void register_unity_framework_types(jnivm::ENV *env) {
    env->GetClass<JavaUnityPlayer>("com/unity3d/player/UnityPlayer");
    env->GetClass<JavaUnityPlayerActivity>("com/unity3d/player/UnityPlayerActivity");
}

void register_cocos2dx_framework_types(jnivm::ENV *env) {
    env->GetClass<JavaCocos2dxActivity>("org/cocos2dx/lib/Cocos2dxActivity");
}

void hook_android_framework(jnivm::ENV *env) {
    auto bnd_cl = env->GetClass("android/os/Bundle");
    bnd_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaBundle>(e, "android/os/Bundle"); });
    bnd_cl->Hook(env, "containsKey", &JavaBundle::containsKey);
    bnd_cl->Hook(env, "getBoolean", &JavaBundle::getBoolean);
    bnd_cl->Hook(env, "getBoolean", &JavaBundle::getBoolean2);
    bnd_cl->Hook(env, "getInt", &JavaBundle::getInt);
    bnd_cl->Hook(env, "getInt", &JavaBundle::getInt2);
    bnd_cl->Hook(env, "getFloat", &JavaBundle::getFloat);
    bnd_cl->Hook(env, "getFloat", &JavaBundle::getFloat2);
    bnd_cl->Hook(env, "getString", &JavaBundle::getString);
    bnd_cl->Hook(env, "get", &JavaBundle::get);
    bnd_cl->Hook(env, "putBoolean", &JavaBundle::putBoolean);
    bnd_cl->Hook(env, "putInt", &JavaBundle::putInt);
    bnd_cl->Hook(env, "putFloat", &JavaBundle::putFloat);
    bnd_cl->Hook(env, "putString", &JavaBundle::putString);

    auto bver_cl = env->GetClass("android/os/Build$VERSION");
    bver_cl->Hook(env, "SDK_INT", &m2_runtime_state().build_sdk_int);
    bver_cl->Hook(env, "INCREMENTAL", &g_build_inc);
    bver_cl->Hook(env, "RELEASE", &g_build_rel);

    auto bld_cl = env->GetClass("android/os/Build");
    bld_cl->Hook(env, "ID", &g_build_id);
    bld_cl->Hook(env, "DEVICE", &g_build_device);
    bld_cl->Hook(env, "MANUFACTURER", &g_build_mfr);
    bld_cl->Hook(env, "MODEL", &g_build_model);
    bld_cl->Hook(env, "TAGS", &g_build_tags);
    bld_cl->Hook(env, "HARDWARE", &g_build_hw);
    bld_cl->Hook(env, "CPU_ABI", &g_build_abi);

    auto env_cl = env->GetClass("android/os/Environment");
    env_cl->Hook(env, "MEDIA_MOUNTED", &g_env_media_mounted);
    env_cl->Hook(env, "getExternalStorageState", +[](jnivm::ENV *e) { return make_jstr(e, "mounted"); });
    env_cl->Hook(env, "getExternalStorageDirectory", +[](jnivm::ENV *e) {
        return make_jobj<JavaFile>(e, "java/io/File", "/sdcard");
    });
    env_cl->Hook(env, "getDataDirectory", +[](jnivm::ENV *e) {
        return make_jobj<JavaFile>(e, "java/io/File", m2_runtime_state().data_dir);
    });

    auto vib_cl = env->GetClass("android/os/Vibrator");
    vib_cl->Hook(env, "hasVibrator", &JavaVibrator::hasVibrator);
    vib_cl->Hook(env, "vibrate", &JavaVibrator::vibrate1);
    vib_cl->Hook(env, "cancel", &JavaVibrator::cancel);

    auto ss_cl = env->GetClass("android/provider/Settings$Secure");
    ss_cl->Hook(env, "ANDROID_ID", &g_set_android_id);
    ss_cl->Hook(env, "getString", +[](jnivm::ENV *e, std::shared_ptr<JavaContentResolver>,
                                       std::shared_ptr<jnivm::String> name) -> std::shared_ptr<jnivm::String> {
        if (name && *name == "android_id") return make_jstr(e, "0000000000000000");
        return make_jstr(e, "");
    });

    auto ssys_cl = env->GetClass("android/provider/Settings$System");
    ssys_cl->Hook(env, "SCREEN_OFF_TIMEOUT", &g_set_screen_off);
    ssys_cl->Hook(env, "getInt", +[](std::shared_ptr<JavaContentResolver>,
                                      std::shared_ptr<jnivm::String>, jint def) -> jint {
        return def;
    });

    auto p_cl = env->GetClass("android/Manifest$permission");
    p_cl->Hook(env, "READ_PHONE_STATE", &g_perm_read_phone);
    p_cl->Hook(env, "VIBRATE", &g_perm_vibrate);

    auto uri_cl = env->GetClass("android/net/Uri");
    uri_cl->Hook(env, "encode", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> s) -> std::shared_ptr<jnivm::String> {
        if (!s) return nullptr;
        static const char hex[] = "0123456789ABCDEF";
        std::string out;
        out.reserve(s->size());
        for (unsigned char c : *s) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '!' ||
                c == '.' || c == '~' || c == '\'' || c == '(' || c == ')' || c == '*') {
                out.push_back((char)c);
            } else {
                out.push_back('%');
                out.push_back(hex[(c >> 4) & 0xFu]);
                out.push_back(hex[c & 0xFu]);
            }
        }
        return make_jstr(e, out);
    });
    uri_cl->Hook(env, "decode", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> s) -> std::shared_ptr<jnivm::String> {
        if (!s) return nullptr;
        std::string out;
        out.reserve(s->size());
        for (size_t i = 0; i < s->size(); i++) {
            char c = (*s)[i];
            if (c == '%' && i + 2 < s->size()) {
                char hexbuf[3] = {(*s)[i + 1], (*s)[i + 2], 0};
                char *endp = nullptr;
                long v = std::strtol(hexbuf, &endp, 16);
                if (endp == hexbuf + 2) {
                    out.push_back((char)v);
                    i += 2;
                    continue;
                }
            }
            out.push_back(c);
        }
        return make_jstr(e, out);
    });
    uri_cl->Hook(env, "parse", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> s) {
        return make_jobj<JavaUri>(e, "android/net/Uri", str_or(s));
    });
    uri_cl->Hook(env, "fromFile", +[](jnivm::ENV *e, std::shared_ptr<JavaFile> f) {
        return make_jobj<JavaUri>(e, "android/net/Uri", "file://" + (f ? f->path : ""));
    });
    uri_cl->Hook(env, "isRelative", &JavaUri::isRelative);
    uri_cl->Hook(env, "toString", &JavaUri::toString);

    auto int_cl = env->GetClass("android/content/Intent");
    int_cl->Hook(env, "ACTION_VIEW", &g_intent_action_view);
    int_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaIntent>(e, "android/content/Intent"); });
    int_cl->Hook(env, "<init>", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String>) { return make_jobj<JavaIntent>(e, "android/content/Intent"); });
    int_cl->Hook(env, "getExtras", &JavaIntent::getExtras);
    int_cl->Hook(env, "setPackage", &JavaIntent::setPackage);
    int_cl->Hook(env, "setData", &JavaIntent::setData);
    int_cl->Hook(env, "setDataAndType", &JavaIntent::setDataAndType);

    auto cn_cl = env->GetClass("android/content/ComponentName");
    cn_cl->Hook(env, "getPackageName", &JavaComponentName::getPackageName);
    cn_cl->Hook(env, "getClassName", &JavaComponentName::getClassName);

    auto spe_cl = env->GetClass("android/content/SharedPreferences$Editor");
    spe_cl->Hook(env, "remove", &JavaSharedPreferencesEditor::remove);
    spe_cl->Hook(env, "putBoolean", &JavaSharedPreferencesEditor::putBoolean);
    spe_cl->Hook(env, "putInt", &JavaSharedPreferencesEditor::putInt);
    spe_cl->Hook(env, "putFloat", &JavaSharedPreferencesEditor::putFloat);
    spe_cl->Hook(env, "putString", &JavaSharedPreferencesEditor::putString);
    spe_cl->Hook(env, "clear", &JavaSharedPreferencesEditor::clear);
    spe_cl->Hook(env, "apply", &JavaSharedPreferencesEditor::apply);
    spe_cl->Hook(env, "commit", &JavaSharedPreferencesEditor::commit);

    auto sp_cl = env->GetClass("android/content/SharedPreferences");
    sp_cl->Hook(env, "contains", &JavaSharedPreferences::contains);
    sp_cl->Hook(env, "getBoolean", &JavaSharedPreferences::getBoolean);
    sp_cl->Hook(env, "getInt", &JavaSharedPreferences::getInt);
    sp_cl->Hook(env, "getFloat", &JavaSharedPreferences::getFloat);
    sp_cl->Hook(env, "getString", &JavaSharedPreferences::getString);
    sp_cl->Hook(env, "getAll", &JavaSharedPreferences::getAll);
    sp_cl->Hook(env, "edit", &JavaSharedPreferences::edit);

    auto pii_cl = env->GetClass("android/content/pm/PackageItemInfo");
    pii_cl->Hook(env, "metaData", &JavaPackageItemInfo::metaData);

    auto ai_cl = env->GetClass("android/content/pm/ApplicationInfo");
    ai_cl->Hook(env, "nativeLibraryDir", &JavaApplicationInfo::nativeLibraryDir);
    ai_cl->Hook(env, "sourceDir", &JavaApplicationInfo::sourceDir);
    ai_cl->Hook(env, "publicSourceDir", &JavaApplicationInfo::publicSourceDir);
    ai_cl->Hook(env, "dataDir", &JavaApplicationInfo::dataDir);

    auto acti_cl = env->GetClass("android/content/pm/ActivityInfo");
    acti_cl->Hook(env, "SCREEN_ORIENTATION_UNSPECIFIED", &g_ai_orient_unspec);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_LANDSCAPE", &g_ai_orient_landscape);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_PORTRAIT", &g_ai_orient_portrait);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_SENSOR", &g_ai_orient_sensor);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_SENSOR_LANDSCAPE", &g_ai_orient_sensor_land);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_SENSOR_PORTRAIT", &g_ai_orient_sensor_port);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_REVERSE_LANDSCAPE", &g_ai_orient_rev_land);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_REVERSE_PORTRAIT", &g_ai_orient_rev_port);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_FULL_SENSOR", &g_ai_orient_full_sensor);
    acti_cl->Hook(env, "screenOrientation", &JavaActivityInfo::screenOrientation);

    auto ri_cl = env->GetClass("android/content/pm/ResolveInfo");
    ri_cl->Hook(env, "activityInfo", &JavaResolveInfo::activityInfo);

    auto pi_cl = env->GetClass("android/content/pm/PackageInfo");
    pi_cl->Hook(env, "packageName", &JavaPackageInfo::packageName);
    pi_cl->Hook(env, "versionCode", &JavaPackageInfo::versionCode);
    pi_cl->Hook(env, "versionName", &JavaPackageInfo::versionName);
    pi_cl->Hook(env, "applicationInfo", &JavaPackageInfo::applicationInfo);

    auto pm_cl = env->GetClass("android/content/pm/PackageManager");
    pm_cl->Hook(env, "GET_META_DATA", &g_pm_get_meta_data);
    pm_cl->Hook(env, "PERMISSION_GRANTED", &g_pm_permission_granted);
    pm_cl->Hook(env, "FEATURE_AUDIO_LOW_LATENCY", &g_pm_feat_low_latency);
    pm_cl->Hook(env, "getApplicationInfo", &JavaPackageManager::getApplicationInfo);
    pm_cl->Hook(env, "getPackageInfo", &JavaPackageManager::getPackageInfo);
    pm_cl->Hook(env, "getActivityInfo", &JavaPackageManager::getActivityInfo);
    pm_cl->Hook(env, "getInstallerPackageName", &JavaPackageManager::getInstallerPackageName);
    pm_cl->Hook(env, "hasSystemFeature", &JavaPackageManager::hasSystemFeature);
    pm_cl->Hook(env, "resolveActivity", &JavaPackageManager::resolveActivity);
    pm_cl->Hook(env, "checkPermission", &JavaPackageManager::checkPermission);

    auto dm_cl = env->GetClass("android/util/DisplayMetrics");
    dm_cl->Hook(env, "<init>", +[](jnivm::ENV *e) {
        auto dm = make_jobj<JavaDisplayMetrics>(e, "android/util/DisplayMetrics");
        JavaDisplay{}.fillMetrics(dm);
        return dm;
    });
    dm_cl->Hook(env, "widthPixels", &JavaDisplayMetrics::widthPixels);
    dm_cl->Hook(env, "heightPixels", &JavaDisplayMetrics::heightPixels);
    dm_cl->Hook(env, "density", &JavaDisplayMetrics::density);
    dm_cl->Hook(env, "densityDpi", &JavaDisplayMetrics::densityDpi);
    dm_cl->Hook(env, "scaledDensity", &JavaDisplayMetrics::scaledDensity);
    dm_cl->Hook(env, "xdpi", &JavaDisplayMetrics::xdpi);
    dm_cl->Hook(env, "ydpi", &JavaDisplayMetrics::ydpi);

    auto d_cl = env->GetClass("android/view/Display");
    d_cl->Hook(env, "getDisplayId", &JavaDisplay::getDisplayId);
    d_cl->Hook(env, "getWidth", &JavaDisplay::getWidth);
    d_cl->Hook(env, "getHeight", &JavaDisplay::getHeight);
    d_cl->Hook(env, "getRawWidth", &JavaDisplay::getRawWidth);
    d_cl->Hook(env, "getRawHeight", &JavaDisplay::getRawHeight);
    d_cl->Hook(env, "getRotation", &JavaDisplay::getRotation);
    d_cl->Hook(env, "getRefreshRate", &JavaDisplay::getRefreshRate);
    d_cl->Hook(env, "getMetrics", &JavaDisplay::fillMetrics);
    d_cl->Hook(env, "getRealMetrics", &JavaDisplay::fillMetrics);

    auto wm_cl = env->GetClass("android/view/WindowManager");
    wm_cl->Hook(env, "getDefaultDisplay", &JavaWindowManager::getDefaultDisplay);

    auto wlp_cl = env->GetClass("android/view/WindowManager$LayoutParams");
    wlp_cl->Hook(env, "FLAG_KEEP_SCREEN_ON", &g_wmlp_keep_screen_on);
    wlp_cl->Hook(env, "screenBrightness", &JavaWindowManagerLayoutParams::screenBrightness);

    auto win_cl = env->GetClass("android/view/Window");
    win_cl->Hook(env, "setFlags", &JavaWindow::setFlags);
    win_cl->Hook(env, "setFormat", &JavaWindow::setFormat);
    win_cl->Hook(env, "getDecorView", &JavaWindow::getDecorView);
    win_cl->Hook(env, "getAttributes", &JavaWindow::getAttributes);

    auto surf_cl = env->GetClass("android/view/Surface");
    surf_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaSurface>(e, "android/view/Surface"); });
    surf_cl->Hook(env, "isValid", &JavaSurface::isValid);
    surf_cl->Hook(env, "release", &JavaSurface::release);

    auto dispm_cl = env->GetClass("android/hardware/display/DisplayManager");
    dispm_cl->Hook(env, "getDisplay", &JavaDisplayManager::getDisplay);

    auto am_cl = env->GetClass("android/media/AudioManager");
    am_cl->Hook(env, "STREAM_MUSIC", &g_am_stream_music);
    am_cl->Hook(env, "AUDIOFOCUS_GAIN", &g_am_focus_gain);
    am_cl->Hook(env, "AUDIOFOCUS_REQUEST_GRANTED", &g_am_focus_granted);
    am_cl->Hook(env, "PROPERTY_OUTPUT_SAMPLE_RATE", &g_am_prop_sample_rate);
    am_cl->Hook(env, "PROPERTY_OUTPUT_FRAMES_PER_BUFFER", &g_am_prop_frames);
    am_cl->Hook(env, "getProperty", &JavaAudioManager::getProperty);
    am_cl->Hook(env, "requestAudioFocus", &JavaAudioManager::requestAudioFocus);
    am_cl->Hook(env, "abandonAudioFocus", &JavaAudioManager::abandonAudioFocus);
    am_cl->Hook(env, "isBluetoothA2dpOn", &JavaAudioManager::isBluetoothA2dpOn);
    am_cl->Hook(env, "getStreamVolume", &JavaAudioManager::getStreamVolume);
    am_cl->Hook(env, "getStreamMaxVolume", &JavaAudioManager::getStreamMaxVolume);
    am_cl->Hook(env, "isMusicActive", &JavaAudioManager::isMusicActive);

    auto asys_cl = env->GetClass("android/media/AudioSystem");
    asys_cl->Hook(env, "getPrimaryOutputSamplingRate", +[]() -> jint { return 44100; });
    asys_cl->Hook(env, "getPrimaryOutputFrameCount", +[]() -> jint { return 512; });

    auto mr_cl = env->GetClass("android/media/MediaRouter");
    mr_cl->Hook(env, "ROUTE_TYPE_LIVE_VIDEO", &g_mr_route_live_video);
    mr_cl->Hook(env, "getSelectedRoute", &JavaMediaRouter::getSelectedRoute);
    auto mrr_cl = env->GetClass("android/media/MediaRouter$RouteInfo");
    mrr_cl->Hook(env, "getPresentationDisplay", &JavaMediaRouterRouteInfo::getPresentationDisplay);

    auto cm_cl = env->GetClass("android/net/ConnectivityManager");
    cm_cl->Hook(env, "TYPE_MOBILE", &g_cm_type_mobile);
    cm_cl->Hook(env, "getActiveNetworkInfo", &JavaConnectivityManager::getActiveNetworkInfo);
    auto ni_cl = env->GetClass("android/net/NetworkInfo");
    ni_cl->Hook(env, "getType", &JavaNetworkInfo::getType);
    ni_cl->Hook(env, "isConnected", &JavaNetworkInfo::isConnected);

    auto tm_cl = env->GetClass("android/telephony/TelephonyManager");
    tm_cl->Hook(env, "getDeviceId", &JavaTelephonyManager::getDeviceId);
    tm_cl->Hook(env, "getNetworkCountryIso", &JavaTelephonyManager::getNetworkCountryIso);

    auto mrng_cl = env->GetClass("android/view/InputDevice$MotionRange");
    mrng_cl->Hook(env, "getSource", &JavaInputDeviceMotionRange::getSource);
    mrng_cl->Hook(env, "getAxis", &JavaInputDeviceMotionRange::getAxis);
    mrng_cl->Hook(env, "getRange", &JavaInputDeviceMotionRange::getRange);
    mrng_cl->Hook(env, "getMin", &JavaInputDeviceMotionRange::getMin);
    mrng_cl->Hook(env, "getMax", &JavaInputDeviceMotionRange::getMax);
    mrng_cl->Hook(env, "getFlat", &JavaInputDeviceMotionRange::getFlat);
    mrng_cl->Hook(env, "getFuzz", &JavaInputDeviceMotionRange::getFuzz);
    mrng_cl->Hook(env, "getResolution", &JavaInputDeviceMotionRange::getResolution);

    auto id_cl = env->GetClass("android/view/InputDevice");
    id_cl->Hook(env, "getDeviceIds", +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::Array<jint>> {
        M2RuntimeState &s = m2_runtime_state();
        int has_pad = (s.is_gamepad_present && s.is_gamepad_present()) ? 1 : 0;
        auto arr = std::make_shared<jnivm::Array<jint>>(has_pad);
        if (has_pad && arr->getArray()) {
            ((jint *)arr->getArray())[0] = 1;
        }
        arr->clazz = e->GetClass("[I");
        return arr;
    });
    id_cl->Hook(env, "getDevice", +[](jnivm::ENV *e, jint dev_id) -> std::shared_ptr<JavaInputDevice> {
        M2RuntimeState &s = m2_runtime_state();
        if (dev_id != 1 || !s.is_gamepad_present || !s.is_gamepad_present()) {
            return nullptr;
        }
        auto dev = make_jobj<JavaInputDevice>(e, "android/view/InputDevice");
        dev->device_id = dev_id;
        if (s.get_gamepad_name) {
            const char *gn = s.get_gamepad_name(dev_id);
            if (gn && *gn) dev->dev_name = gn;
        }
        return dev;
    });
    id_cl->Hook(env, "getId", &JavaInputDevice::getId);
    id_cl->Hook(env, "getName", &JavaInputDevice::getName);
    id_cl->Hook(env, "getDescriptor", &JavaInputDevice::getDescriptor);
    id_cl->Hook(env, "getSources", &JavaInputDevice::getSources);
    id_cl->Hook(env, "getMotionRange", &JavaInputDevice::getMotionRange);
    id_cl->Hook(env, "getMotionRanges", &JavaInputDevice::getMotionRanges);

    auto ie_cl = env->GetClass("android/view/InputEvent");
    ie_cl->Hook(env, "getDeviceId", &JavaInputEvent::getDeviceId);
    ie_cl->Hook(env, "getSource", &JavaInputEvent::getSource);

    auto ke_cl = env->GetClass("android/view/KeyEvent");
    ke_cl->Hook(env, "KEYCODE_VOLUME_UP", &g_ke_vol_up);
    ke_cl->Hook(env, "KEYCODE_VOLUME_DOWN", &g_ke_vol_down);
    ke_cl->Hook(env, "KEYCODE_ZOOM_IN", &g_ke_zoom_in);
    ke_cl->Hook(env, "KEYCODE_ZOOM_OUT", &g_ke_zoom_out);
    ke_cl->Hook(env, "getAction", &JavaKeyEvent::getAction);
    ke_cl->Hook(env, "getKeyCode", &JavaKeyEvent::getKeyCode);
    ke_cl->Hook(env, "getMetaState", &JavaKeyEvent::getMetaState);
    ke_cl->Hook(env, "getRepeatCount", &JavaKeyEvent::getRepeatCount);
    ke_cl->Hook(env, "getCharacters", &JavaKeyEvent::getCharacters);

    auto me_cl = env->GetClass("android/view/MotionEvent");
    me_cl->Hook(env, "obtain", &JavaMotionEvent::obtainFrom);
    me_cl->Hook(env, "recycle", &JavaMotionEvent::recycle);
    me_cl->Hook(env, "getAction", &JavaMotionEvent::getAction);
    me_cl->Hook(env, "getActionMasked", &JavaMotionEvent::getActionMasked);
    me_cl->Hook(env, "getActionIndex", &JavaMotionEvent::getActionIndex);
    me_cl->Hook(env, "getPointerCount", &JavaMotionEvent::getPointerCount);
    me_cl->Hook(env, "getPointerId", &JavaMotionEvent::getPointerId);
    me_cl->Hook(env, "getX", &JavaMotionEvent::getX);
    me_cl->Hook(env, "getY", &JavaMotionEvent::getY);
    me_cl->Hook(env, "getAxisValue", &JavaMotionEvent::getAxisValue);
    me_cl->Hook(env, "getAxisValue", &JavaMotionEvent::getAxisValue2);
    me_cl->Hook(env, "getToolType", &JavaMotionEvent::getToolType);
    me_cl->Hook(env, "getButtonState", &JavaMotionEvent::getButtonState);
    me_cl->Hook(env, "getHistorySize", &JavaMotionEvent::getHistorySize);
    me_cl->Hook(env, "getEventTime", &JavaMotionEvent::getEventTime);
    me_cl->Hook(env, "getHistoricalEventTime", &JavaMotionEvent::getHistoricalEventTime);
    me_cl->Hook(env, "getHistoricalX", &JavaMotionEvent::getHistoricalX);
    me_cl->Hook(env, "getHistoricalY", &JavaMotionEvent::getHistoricalY);

    auto kcm_cl = env->GetClass("android/view/KeyCharacterMap");
    kcm_cl->Hook(env, "load", +[](jnivm::ENV *e, jint) {
        return make_jobj<JavaKeyCharacterMap>(e, "android/view/KeyCharacterMap");
    });
    kcm_cl->Hook(env, "get", &JavaKeyCharacterMap::get);

    auto mt_cl = env->GetClass("android/webkit/MimeTypeMap");
    mt_cl->Hook(env, "getSingleton", +[](jnivm::ENV *e) {
        return make_jobj<JavaMimeTypeMap>(e, "android/webkit/MimeTypeMap");
    });

    auto log_cl = env->GetClass("android/util/Log");
    log_cl->Hook(env, "getStackTraceString", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Throwable>) -> std::shared_ptr<jnivm::String> {
        return make_jstr(e, "");
    });
    log_cl->Hook(env, "v", &JavaLog::emit);
    log_cl->Hook(env, "d", &JavaLog::emit);
    log_cl->Hook(env, "i", &JavaLog::emit);
    log_cl->Hook(env, "w", &JavaLog::emit);
    log_cl->Hook(env, "e", &JavaLog::emit);

    auto ctx_cl = env->GetClass("android/content/Context");
    ctx_cl->Hook(env, "MODE_PRIVATE", &g_context_mode_private);
    ctx_cl->Hook(env, "BIND_AUTO_CREATE", &g_context_bind_auto_create);
    ctx_cl->Hook(env, "WINDOW_SERVICE", &g_ctx_window_svc);
    ctx_cl->Hook(env, "VIBRATOR_SERVICE", &g_ctx_vibrator_svc);
    ctx_cl->Hook(env, "CONNECTIVITY_SERVICE", &g_ctx_conn_svc);
    ctx_cl->Hook(env, "AUDIO_SERVICE", &g_ctx_audio_svc);
    ctx_cl->Hook(env, "MEDIA_ROUTER_SERVICE", &g_ctx_router_svc);
    ctx_cl->Hook(env, "TELEPHONY_SERVICE", &g_ctx_tel_svc);
    ctx_cl->Hook(env, "DISPLAY_SERVICE", &g_ctx_disp_svc);
    ctx_cl->Hook(env, "SENSOR_SERVICE", &g_ctx_sensor_svc);
    ctx_cl->Hook(env, "getPackageName", &JavaContext::getPackageName);
    ctx_cl->Hook(env, "getPackageCodePath", &JavaContext::getPackageCodePath);
    ctx_cl->Hook(env, "getPackageResourcePath", &JavaContext::getPackageResourcePath);
    ctx_cl->Hook(env, "getFilesDir", &JavaContext::getFilesDir);
    ctx_cl->Hook(env, "getCacheDir", &JavaContext::getCacheDir);
    ctx_cl->Hook(env, "getExternalFilesDir", &JavaContext::getExternalFilesDir);
    ctx_cl->Hook(env, "getExternalCacheDir", &JavaContext::getExternalCacheDir);
    ctx_cl->Hook(env, "getDir", &JavaContext::getDir);
    ctx_cl->Hook(env, "getPackageManager", &JavaContext::getPackageManager);
    ctx_cl->Hook(env, "getApplicationInfo", &JavaContext::getApplicationInfo);
    ctx_cl->Hook(env, "getContentResolver", &JavaContext::getContentResolver);
    ctx_cl->Hook(env, "getClassLoader", &JavaContext::getClassLoader);
    ctx_cl->Hook(env, "getAssets", &JavaContext::getAssets);
    ctx_cl->Hook(env, "getApplicationContext", &JavaContext::getApplicationContext);
    ctx_cl->Hook(env, "getSharedPreferences", &JavaContext::getSharedPreferences);
    ctx_cl->Hook(env, "getSystemService", &JavaContext::getSystemService);
    ctx_cl->Hook(env, "checkCallingOrSelfPermission", &JavaContext::checkCallingOrSelfPermission);
    ctx_cl->Hook(env, "checkSelfPermission", &JavaContext::checkSelfPermission);
    ctx_cl->Hook(env, "checkPermission", &JavaContext::checkPermission);
    ctx_cl->Hook(env, "startActivity", &JavaContext::startActivity);
    ctx_cl->Hook(env, "bindService", &JavaContext::bindService);
    ctx_cl->Hook(env, "unbindService", &JavaContext::unbindService);

    auto act_cl = env->GetClass("android/app/Activity");
    act_cl->Hook(env, "getIntent", &JavaActivity::getIntent);
    act_cl->Hook(env, "getWindow", &JavaActivity::getWindow);
    act_cl->Hook(env, "getWindowManager", &JavaActivity::getWindowManager);
    act_cl->Hook(env, "getComponentName", &JavaActivity::getComponentName);
    act_cl->Hook(env, "getPreferences", &JavaActivity::getPreferences);
    act_cl->Hook(env, "setRequestedOrientation", &JavaActivity::setRequestedOrientation);
    act_cl->Hook(env, "getRequestedOrientation", &JavaActivity::getRequestedOrientation);
    act_cl->Hook(env, "runOnUiThread", &JavaActivity::runOnUiThread);
    act_cl->Hook(env, "isFinishing", &JavaActivity::isFinishing);
    act_cl->Hook(env, "finish", &JavaActivity::finish);

    auto aer_cl = env->GetClass("android/app/ApplicationErrorReport");
    aer_cl->Hook(env, "getErrorReportReceiver",
                 +[](std::shared_ptr<JavaContext>, std::shared_ptr<jnivm::String>, jint) -> std::shared_ptr<JavaComponentName> {
                     return nullptr;
                 });
}

std::shared_ptr<jnivm::Method> find_method_relaxed(jnivm::ENV *e,
                                                          const std::shared_ptr<jnivm::Class> &root,
                                                          const std::string &name,
                                                          const std::string &sig,
                                                          jboolean is_static) {
    if (!e || !root) return nullptr;
    const std::string obj_suffix = ")Ljava/lang/Object;";
    const bool allow_any_obj_ret =
        sig.size() >= obj_suffix.size() &&
        sig.compare(sig.size() - obj_suffix.size(), obj_suffix.size(), obj_suffix) == 0;
    const size_t rparen = sig.find(')');
    const std::string arg_prefix = (rparen != std::string::npos) ? sig.substr(0, rparen + 1) : "";

    std::vector<std::shared_ptr<jnivm::Class>> stack;
    std::vector<jnivm::Class *> visited;
    stack.push_back(root);
    while (!stack.empty()) {
        auto cur = stack.back();
        stack.pop_back();
        if (!cur) continue;
        bool seen = false;
        for (auto *v : visited) if (v == cur.get()) { seen = true; break; }
        if (seen) continue;
        visited.push_back(cur.get());

        {
            std::lock_guard<std::recursive_mutex> lock(cur->mtx);
            for (const auto &m : cur->methods) {
                if (m && m->nativehandle && m->name == name && m->_static == (bool)is_static &&
                    m->signature == sig) {
                    return m;
                }
            }
            if (allow_any_obj_ret && !arg_prefix.empty()) {
                for (const auto &m : cur->methods) {
                    if (m && m->nativehandle && m->name == name && m->_static == (bool)is_static &&
                        m->signature.size() > arg_prefix.size() &&
                        m->signature.compare(0, arg_prefix.size(), arg_prefix) == 0) {
                        char ret_c = m->signature[arg_prefix.size()];
                        if (ret_c == 'L' || ret_c == '[') {
                            return m;
                        }
                    }
                }
            }
        }
        if (cur->baseclasses) {
            for (const auto &b : cur->baseclasses(e)) {
                if (b) stack.push_back(b);
            }
        }
    }
    return nullptr;
}

std::shared_ptr<jnivm::Field> find_field_relaxed(jnivm::ENV *e,
                                                        const std::shared_ptr<jnivm::Class> &root,
                                                        const std::string &name,
                                                        const std::string &sig,
                                                        jboolean is_static) {
    if (!e || !root) return nullptr;
    const bool allow_any_obj = (sig == "Ljava/lang/Object;");
    std::vector<std::shared_ptr<jnivm::Class>> stack;
    std::vector<jnivm::Class *> visited;
    stack.push_back(root);
    while (!stack.empty()) {
        auto cur = stack.back();
        stack.pop_back();
        if (!cur) continue;
        bool seen = false;
        for (auto *v : visited) if (v == cur.get()) { seen = true; break; }
        if (seen) continue;
        visited.push_back(cur.get());

        {
            std::lock_guard<std::recursive_mutex> lock(cur->mtx);
            for (const auto &f : cur->fields) {
                if (f && (f->getnativehandle || f->setnativehandle) &&
                    f->name == name && f->_static == (bool)is_static && f->type == sig) {
                    return f;
                }
            }
            if (allow_any_obj) {
                for (const auto &f : cur->fields) {
                    if (f && (f->getnativehandle || f->setnativehandle) &&
                        f->name == name && f->_static == (bool)is_static &&
                        !f->type.empty() && (f->type[0] == 'L' || f->type[0] == '[')) {
                        return f;
                    }
                }
            }
        }
        if (cur->baseclasses) {
            for (const auto &b : cur->baseclasses(e)) {
                if (b) stack.push_back(b);
            }
        }
    }
    return nullptr;
}

std::shared_ptr<jnivm::Object> m2_create_surface_obj(jnivm::ENV *env) {
    return env ? make_jobj<JavaSurface>(env, "android/view/Surface") : nullptr;
}

std::shared_ptr<jnivm::Object> m2_create_input_event_obj(jnivm::ENV *env, const m2_input_event_t &ev) {
    if (!env) return nullptr;
    if (ev.type == M2_INPUT_KEY) {
        auto ke = make_jobj<JavaKeyEvent>(env, "android/view/KeyEvent");
        ke->device_id = ev.device_id;
        ke->source = ev.source;
        ke->action = ev.action;
        ke->keycode = ev.keycode;
        ke->meta_state = ev.meta_state;
        ke->repeat_count = ev.repeat_count;
        return ke;
    }
    if (ev.type == M2_INPUT_MOTION) {
        auto me = make_jobj<JavaMotionEvent>(env, "android/view/MotionEvent");
        me->device_id = ev.device_id;
        me->source = ev.source;
        me->action = ev.action;
        int pc = ev.pointer_count;
        if (pc < 1) pc = 1;
        if (pc > M2_INPUT_MAX_POINTERS) pc = M2_INPUT_MAX_POINTERS;
        me->pointer_count = pc;
        for (int i = 0; i < M2_INPUT_MAX_POINTERS; i++) {
            me->pointer_ids[i] = ev.pointer_ids[i];
            me->x[i] = ev.x[i];
            me->y[i] = ev.y[i];
        }
        me->button_state = ev.button_state;
        me->tool_type = ev.tool_type;
        me->event_time_ms = (jlong)ev.event_time_ms;
        std::memcpy(me->axes, ev.axes, sizeof(me->axes));
        return me;
    }
    return nullptr;
}

std::shared_ptr<jnivm::Object> m2_get_activity_obj(void) {
    M2RuntimeState &s = m2_runtime_state();
    if (s.native_activity) return s.native_activity;
    return std::static_pointer_cast<jnivm::Object>(s.activity);
}

jobject m2_get_activity_global_ref(JNIEnv *jenv) {
    if (!jenv) return nullptr;
    auto obj = m2_get_activity_obj();
    if (!obj) return nullptr;
    return jenv->NewGlobalRef(reinterpret_cast<jobject>(obj.get()));
}

std::shared_ptr<jnivm::Object> m2_get_unity_player_obj(void) {
    return m2_runtime_state().unity_player;
}

bool m2_prefs_contains(const char *prefs_key, const char *key) {
    if (!key) return false;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return false;
    const auto &b = bit->second;
    return b.bools.count(key) || b.ints.count(key) ||
           b.floats.count(key) || b.strings.count(key);
}

int32_t m2_prefs_get_int(const char *prefs_key, const char *key, int32_t def) {
    if (!key) return def;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return def;
    auto it = bit->second.ints.find(key);
    return it != bit->second.ints.end() ? it->second : def;
}

float m2_prefs_get_float(const char *prefs_key, const char *key, float def) {
    if (!key) return def;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return def;
    auto it = bit->second.floats.find(key);
    return it != bit->second.floats.end() ? it->second : def;
}

std::string m2_prefs_get_string(const char *prefs_key, const char *key, const char *def) {
    std::string fallback = def ? def : "";
    if (!key) return fallback;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    auto bit = s.prefs_buckets.find(bucket);
    if (bit == s.prefs_buckets.end()) return fallback;
    auto it = bit->second.strings.find(key);
    return it != bit->second.strings.end() ? it->second : fallback;
}

void m2_prefs_set_int(const char *prefs_key, const char *key, int32_t value) {
    if (!key) return;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets[bucket].ints[key] = value;
}

void m2_prefs_set_float(const char *prefs_key, const char *key, float value) {
    if (!key) return;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets[bucket].floats[key] = value;
}

void m2_prefs_set_string(const char *prefs_key, const char *key, const char *value) {
    if (!key) return;
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets[bucket].strings[key] = value ? value : "";
}

bool m2_prefs_flush(const char *prefs_key) {
    M2RuntimeState &s = m2_runtime_state();
    std::string bucket = normalize_prefs_key(prefs_key ? prefs_key : "");
    ensure_shared_prefs_loaded(s, bucket);
    return save_shared_prefs_to_disk(s, bucket);
}

void hook_cocos2dx_framework(jnivm::ENV *env) {
    auto helper_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxHelper");
    helper_cl->Hook(env, "init", +[](std::shared_ptr<JavaContext>) {});
    helper_cl->Hook(env, "getAssetManager",
                    +[](jnivm::ENV *e) -> std::shared_ptr<JavaAssetManager> {
                        return make_jobj<JavaAssetManager>(e, "android/content/res/AssetManager");
                    });

    auto bmp_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxBitmap");
    bmp_cl->Hook(env, "setContext", +[](std::shared_ptr<JavaContext>) {});

    auto ud_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxUserDefault");
    ud_cl->Hook(env, "initPreferences", +[](std::shared_ptr<JavaContext>) {});
}
