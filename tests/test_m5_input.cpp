#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m4_audio.h"
#include "loader/m5_input.h"
#include "loader/so_util.h"
#include "jni/android_classes_m2.hpp"

#include <SDL.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ftw.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

static int rm_nftw_cb(const char *fpath, const struct stat *, int, struct FTW *) {
    return ::remove(fpath);
}

static void rm_rf_dir(const char *path) {
    if (!path || !*path) return;
    ::nftw(path, rm_nftw_cb, 32, FTW_DEPTH | FTW_PHYS);
}

static std::string make_temp_dir(const char *prefix) {
    char tpl[256];
    std::snprintf(tpl, sizeof(tpl), "/tmp/%s_XXXXXX", prefix);
    char *dir = ::mkdtemp(tpl);
    TEST_CHECK(dir != nullptr);
    return std::string(dir);
}

static jfloat read_softfp_float_a(JNIEnv *jenv, jobject obj, jmethodID mid, jvalue *args) {
    typedef uint32_t (ABI_SOFTFP *call_float_a_t)(JNIEnv *, jobject, jmethodID, jvalue *);
    call_float_a_t fn = nullptr;
    void *raw = (void *)jenv->functions->CallFloatMethodA;
    std::memcpy(&fn, &raw, sizeof(fn));
    uint32_t bits = fn(jenv, obj, mid, args);
    jfloat val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

static void drain_events(void) {
    m2_input_event_t ev{};
    while (m5_input_pop_event(&ev) == 1) {}
}

static void test_m5_unit_mapping_and_queue(void) {
    std::string tmp = make_temp_dir("sg_m5_db");
    std::string db_path = tmp + "/gamecontrollerdb.txt";
    {
        FILE *fp = std::fopen(db_path.c_str(), "w");
        TEST_CHECK(fp != nullptr);
        std::fprintf(fp,
                     "03000000c82d00000106000000010000,RG351P Joypad,platform:Linux,"
                     "a:b0,b:b1,x:b2,y:b3,back:b6,start:b7,leftshoulder:b4,rightshoulder:b5,"
                     "dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
                     "leftx:a0,lefty:a1,rightx:a2,righty:a3,lefttrigger:a4,righttrigger:a5,\n");
        std::fclose(fp);
    }

    m5_input_config_t cfg{};
    cfg.width = 480;
    cfg.height = 320;
    cfg.stick_deadzone = 0.08f;
    cfg.controller_db_path = db_path.c_str();
    cfg.enable_sdl = 1;
    cfg.virtual_gamepad = 1;
    TEST_CHECK(m5_input_init(&cfg) == 0);
    TEST_CHECK(m5_input_is_initialized() == 1);
    TEST_CHECK(m5_input_is_gamepad_present() == 1);
    TEST_CHECK(std::strcmp(m5_input_get_gamepad_name(1), "Microsoft X-Box 360 pad") == 0);

    /* Direct key, coalesced analog axes, and touch queue boundary checks */
    m5_input_push_key(1, M5_SOURCE_GAMEPAD, M5_ACTION_DOWN, M5_KEYCODE_BUTTON_A, 0);
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.25f);
    m5_input_push_joy_axis(1, M5_AXIS_Z, 0.85f);
    m5_input_push_joy_axis(1, M5_AXIS_RTRIGGER, 0.90f);
    m5_input_push_touch(M5_ACTION_DOWN, 0, 240.0f, 160.0f);
    m5_input_push_joy_axis(1, M5_AXIS_RX, -0.50f);

    m2_input_event_t ev{};
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY);
    TEST_CHECK(ev.action == M5_ACTION_DOWN && ev.keycode == M5_KEYCODE_BUTTON_A);

    /* Three consecutive joystick pushes must coalesce into 1 MotionEvent with all updated axes */
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION);
    TEST_CHECK((ev.source & M5_SOURCE_JOYSTICK) != 0);
    TEST_CHECK(std::fabs(ev.axes[M5_AXIS_X] - 0.25f) < 1e-5f);
    TEST_CHECK(std::fabs(ev.axes[M5_AXIS_Z] - 0.85f) < 1e-5f);
    TEST_CHECK(std::fabs(ev.axes[M5_AXIS_RTRIGGER] - 0.90f) < 1e-5f);

    /* Touch event separates joystick coalescing runs */
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION);
    TEST_CHECK((ev.source & M5_SOURCE_TOUCHSCREEN) != 0);
    TEST_CHECK(ev.action == M5_ACTION_DOWN && ev.pointer_count == 1);
    TEST_CHECK(std::fabs(ev.x[0] - 240.0f) < 1e-3f && std::fabs(ev.y[0] - 160.0f) < 1e-3f);

    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION);
    TEST_CHECK((ev.source & M5_SOURCE_JOYSTICK) != 0);
    TEST_CHECK(std::fabs(ev.axes[M5_AXIS_RX] - (-0.50f)) < 1e-5f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Queue overflow (>128) drops oldest and preserves newest 128 events */
    for (int k = 0; k < 135; k++) {
        m5_input_push_key(1, M5_SOURCE_GAMEPAD, M5_ACTION_DOWN, 1000 + k, 0);
    }
    int popped_keys = 0;
    int first_kc = -1;
    int last_kc = -1;
    while (m5_input_pop_event(&ev) == 1) {
        if (popped_keys == 0) first_kc = ev.keycode;
        last_kc = ev.keycode;
        popped_keys++;
    }
    TEST_CHECK(popped_keys == 128);
    TEST_CHECK(first_kc == 1007 && last_kc == 1134);

    /* Reset axes to 0 and test RIGHTX/RIGHTY mapping, coalescing, and deadzone dedup */
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.0f);
    m5_input_push_joy_axis(1, M5_AXIS_RX, 0.0f);
    m5_input_push_joy_axis(1, M5_AXIS_RY, 0.0f);
    m5_input_push_joy_axis(1, M5_AXIS_RTRIGGER, 0.0f);
    drain_events();

    SDL_Event sdlev{};
    /* LEFTX starts at 0.0f -> sub-deadzone value +1000 must emit NO redundant MotionEvent */
    sdlev.type = SDL_CONTROLLERAXISMOTION;
    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX;
    sdlev.caxis.value = 1000;
    SDL_PushEvent(&sdlev);
    int quit = 0;
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Simultaneous LEFTX, RIGHTX (-> AXIS_RX), and RIGHTY (-> AXIS_RY) coalesce into 1 MotionEvent */
    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX;
    sdlev.caxis.value = 16384;
    SDL_PushEvent(&sdlev);
    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTX;
    sdlev.caxis.value = -16384;
    SDL_PushEvent(&sdlev);
    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTY;
    sdlev.caxis.value = 16384;
    SDL_PushEvent(&sdlev);

    m5_input_poll_sdl_events(&quit);
    int motion_cnt = 0;
    float seen_lx_pos = 0.0f;
    float seen_rx_neg = 0.0f;
    float seen_ry_pos = 0.0f;
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_MOTION && (ev.source & M5_SOURCE_JOYSTICK)) {
            motion_cnt++;
            seen_lx_pos = ev.axes[M5_AXIS_X];
            seen_rx_neg = ev.axes[M5_AXIS_RX];
            seen_ry_pos = ev.axes[M5_AXIS_RY];
        }
    }
    TEST_CHECK(motion_cnt == 1);
    TEST_CHECK(std::fabs(seen_lx_pos - 0.4565f) < 0.02f);
    TEST_CHECK(std::fabs(seen_rx_neg - (-0.4565f)) < 0.02f);
    TEST_CHECK(std::fabs(seen_ry_pos - 0.4565f) < 0.02f);

    /* Returning LEFTX inside deadzone emits 1 event back to 0.0f; opposite micro-jitter dedupes */
    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX;
    sdlev.caxis.value = 900;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && std::fabs(ev.axes[M5_AXIS_X]) < 1e-5f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX;
    sdlev.caxis.value = -900;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* L2 trigger hysteresis: >=0.5 DOWN, 0.35 stays DOWN, <0.3 UP */
    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERAXISMOTION;
    sdlev.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERLEFT;
    sdlev.caxis.value = 20000; /* ~0.61 -> DOWN */
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    int l2_downs = 0, l2_ups = 0;
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_KEY && ev.keycode == M5_KEYCODE_BUTTON_L2) {
            if (ev.action == M5_ACTION_DOWN) l2_downs++;
            else if (ev.action == M5_ACTION_UP) l2_ups++;
        }
    }
    TEST_CHECK(l2_downs == 1 && l2_ups == 0);

    sdlev.caxis.value = 11500; /* ~0.35 -> still inside hysteresis band [0.3, 0.5) */
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_KEY && ev.keycode == M5_KEYCODE_BUTTON_L2 && ev.action == M5_ACTION_UP) {
            l2_ups++;
        }
    }
    TEST_CHECK(l2_ups == 0);

    sdlev.caxis.value = 6000; /* ~0.18 < 0.30 -> triggers UP */
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_KEY && ev.keycode == M5_KEYCODE_BUTTON_L2 && ev.action == M5_ACTION_UP) {
            l2_ups++;
        }
    }
    TEST_CHECK(l2_ups == 1);

    /* D-Pad button + HAT_X/HAT_Y axis emission */
    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERBUTTONDOWN;
    sdlev.cbutton.button = SDL_CONTROLLER_BUTTON_DPAD_UP;
    sdlev.cbutton.state = SDL_PRESSED;
    SDL_PushEvent(&sdlev);
    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERBUTTONDOWN;
    sdlev.cbutton.button = SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    sdlev.cbutton.state = SDL_PRESSED;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    int dpad_up_kc = 0, dpad_right_kc = 0, hat_ok = 0;
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN) {
            if (ev.keycode == M5_KEYCODE_DPAD_UP) dpad_up_kc = 1;
            if (ev.keycode == M5_KEYCODE_DPAD_RIGHT) dpad_right_kc = 1;
        } else if (ev.type == M2_INPUT_MOTION &&
                   std::fabs(ev.axes[M5_AXIS_HAT_Y] - (-1.0f)) < 1e-4f &&
                   std::fabs(ev.axes[M5_AXIS_HAT_X] - 1.0f) < 1e-4f) {
            hat_ok = 1;
        }
    }
    TEST_CHECK(dpad_up_kc == 1 && dpad_right_kc == 1 && hat_ok == 1);

    /* Negative SELECT-only must NOT quit; SELECT+START must quit */
    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERBUTTONDOWN;
    sdlev.cbutton.button = SDL_CONTROLLER_BUTTON_BACK;
    sdlev.cbutton.state = SDL_PRESSED;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 0);

    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERBUTTONDOWN;
    sdlev.cbutton.button = SDL_CONTROLLER_BUTTON_START;
    sdlev.cbutton.state = SDL_PRESSED;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 1);

    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERBUTTONUP;
    sdlev.cbutton.button = SDL_CONTROLLER_BUTTON_BACK;
    sdlev.cbutton.state = SDL_RELEASED;
    SDL_PushEvent(&sdlev);
    sdlev = SDL_Event{};
    sdlev.type = SDL_CONTROLLERBUTTONUP;
    sdlev.cbutton.button = SDL_CONTROLLER_BUTTON_START;
    sdlev.cbutton.state = SDL_RELEASED;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 0);
    drain_events();

    /* Keyboard WASD + Space + repeat suppression + Ctrl+Q + Shift+Esc */
    sdlev = SDL_Event{};
    sdlev.type = SDL_KEYDOWN;
    sdlev.key.state = SDL_PRESSED;
    sdlev.key.keysym.sym = SDLK_w;
    SDL_PushEvent(&sdlev);

    sdlev = SDL_Event{};
    sdlev.type = SDL_KEYDOWN;
    sdlev.key.state = SDL_PRESSED;
    sdlev.key.repeat = 1; /* must be suppressed */
    sdlev.key.keysym.sym = SDLK_SPACE;
    SDL_PushEvent(&sdlev);

    sdlev = SDL_Event{};
    sdlev.type = SDL_KEYDOWN;
    sdlev.key.state = SDL_PRESSED;
    sdlev.key.keysym.sym = SDLK_SPACE;
    SDL_PushEvent(&sdlev);

    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 0);
    int space_downs = 0, wasd_y_neg = 0;
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN && ev.keycode == M5_KEYCODE_BUTTON_A) {
            space_downs++;
        }
        if (ev.type == M2_INPUT_MOTION && std::fabs(ev.axes[M5_AXIS_Y] - (-1.0f)) < 1e-4f) {
            wasd_y_neg = 1;
        }
    }
    TEST_CHECK(space_downs == 1 && wasd_y_neg == 1);

    sdlev = SDL_Event{};
    sdlev.type = SDL_KEYDOWN;
    sdlev.key.state = SDL_PRESSED;
    sdlev.key.keysym.sym = SDLK_q;
    sdlev.key.keysym.mod = KMOD_CTRL;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 1);

    /* Mouse down + drag + SDL_TOUCH_MOUSEID filter + SDL_FINGERDOWN + Window focus + SDL_QUIT */
    sdlev = SDL_Event{};
    sdlev.type = SDL_MOUSEBUTTONDOWN;
    sdlev.button.which = SDL_TOUCH_MOUSEID; /* must be ignored */
    sdlev.button.state = SDL_PRESSED;
    sdlev.button.button = SDL_BUTTON_LEFT;
    sdlev.button.x = 10;
    sdlev.button.y = 10;
    SDL_PushEvent(&sdlev);

    sdlev = SDL_Event{};
    sdlev.type = SDL_MOUSEBUTTONDOWN;
    sdlev.button.state = SDL_PRESSED;
    sdlev.button.button = SDL_BUTTON_LEFT;
    sdlev.button.x = 120;
    sdlev.button.y = 80;
    SDL_PushEvent(&sdlev);

    sdlev = SDL_Event{};
    sdlev.type = SDL_MOUSEMOTION;
    sdlev.motion.x = 200;
    sdlev.motion.y = 100;
    SDL_PushEvent(&sdlev);

    sdlev = SDL_Event{};
    sdlev.type = SDL_FINGERDOWN;
    sdlev.tfinger.fingerId = 1;
    sdlev.tfinger.x = 0.5f;
    sdlev.tfinger.y = 0.25f;
    SDL_PushEvent(&sdlev);

    sdlev = SDL_Event{};
    sdlev.type = SDL_WINDOWEVENT;
    sdlev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    SDL_PushEvent(&sdlev);

    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 0);

    int has_focus = 1;
    TEST_CHECK(m5_input_pop_focus_event(&has_focus) == 1 && has_focus == 0);
    TEST_CHECK(m5_input_pop_focus_event(&has_focus) == 0);

    int mouse_down_ok = 0, mouse_move_ok = 0, finger_down_ok = 0, unexpected_touch = 0;
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_MOTION && (ev.source & M5_SOURCE_TOUCHSCREEN)) {
            if (ev.action == M5_ACTION_DOWN && ev.pointer_ids[0] == 0 &&
                std::fabs(ev.x[0] - 120.0f) < 1e-2f && std::fabs(ev.y[0] - 80.0f) < 1e-2f) {
                mouse_down_ok = 1;
            } else if (ev.action == M5_ACTION_MOVE &&
                       std::fabs(ev.x[0] - 200.0f) < 1e-2f && std::fabs(ev.y[0] - 100.0f) < 1e-2f) {
                mouse_move_ok = 1;
            } else if (ev.action == M5_ACTION_DOWN && ev.pointer_ids[0] == 1 &&
                       std::fabs(ev.x[0] - 240.0f) < 1e-2f && std::fabs(ev.y[0] - 80.0f) < 1e-2f) {
                finger_down_ok = 1;
            } else {
                unexpected_touch++;
            }
        }
    }
    TEST_CHECK(mouse_down_ok == 1 && mouse_move_ok == 1 && finger_down_ok == 1 && unexpected_touch == 0);

    sdlev = SDL_Event{};
    sdlev.type = SDL_QUIT;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 1);

    m5_input_stats_t st{};
    m5_input_get_stats(&st);
    TEST_CHECK(st.quit_requested == 1);

    m5_input_shutdown();
    TEST_CHECK(m5_input_is_initialized() == 0);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_m5_unit_mapping_and_queue\n");
}

static void test_m5_jni_input_device_and_events(void) {
    std::string data_dir = make_temp_dir("sg_m5_jni");

    /* First verify virtual_gamepad == 0 with 0 physical pads -> empty getDeviceIds() */
    m5_input_config_t icfg{};
    icfg.width = 480;
    icfg.height = 320;
    icfg.stick_deadzone = 0.08f;
    icfg.enable_sdl = 0;
    icfg.virtual_gamepad = 0;
    TEST_CHECK(m5_input_init(&icfg) == 0);
    TEST_CHECK(m5_input_is_gamepad_present() == 0);

    m2_config_t cfg{};
    cfg.lib_dir = "./inspection_output/extracted/lib/armeabi-v7a";
    cfg.apk_path = "./SHADOWGUN-v1+7+0+Mali.apk";
    cfg.obb_path = "./runtime/obb/main.170000014.com.madfingergames.shadowgun.obb";
    cfg.data_dir = data_dir.c_str();
    cfg.pop_input_event = m5_input_pop_event;
    cfg.pop_focus_event = m5_input_pop_focus_event;
    cfg.is_gamepad_present = m5_input_is_gamepad_present;
    cfg.get_gamepad_name = m5_input_get_gamepad_name;
    cfg.on_input_injected = m5_input_notify_injected;
    TEST_CHECK(jni_m2_init(&cfg) == 0);

    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);
    jclass id_cls = jenv->FindClass("android/view/InputDevice");
    TEST_CHECK(id_cls != nullptr);
    jmethodID m_ids = jenv->GetStaticMethodID(id_cls, "getDeviceIds", "()[I");
    jmethodID m_get_dev = jenv->GetStaticMethodID(id_cls, "getDevice", "(I)Landroid/view/InputDevice;");

    jintArray empty_ids = (jintArray)jenv->CallStaticObjectMethod(id_cls, m_ids);
    TEST_CHECK(empty_ids != nullptr && jenv->GetArrayLength(empty_ids) == 0);
    TEST_CHECK(jenv->CallStaticObjectMethod(id_cls, m_get_dev, 1) == nullptr);
    jni_m2_shutdown();
    m5_input_shutdown();

    /* Now re-init with virtual_gamepad == 1 */
    icfg.virtual_gamepad = 1;
    TEST_CHECK(m5_input_init(&icfg) == 0);
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    id_cls = jenv->FindClass("android/view/InputDevice");
    m_ids = jenv->GetStaticMethodID(id_cls, "getDeviceIds", "()[I");
    m_get_dev = jenv->GetStaticMethodID(id_cls, "getDevice", "(I)Landroid/view/InputDevice;");

    jintArray ids = (jintArray)jenv->CallStaticObjectMethod(id_cls, m_ids);
    TEST_CHECK(ids != nullptr && jenv->GetArrayLength(ids) == 1);
    jint *id_elems = jenv->GetIntArrayElements(ids, nullptr);
    TEST_CHECK(id_elems != nullptr && id_elems[0] == 1);
    jenv->ReleaseIntArrayElements(ids, id_elems, 0);

    TEST_CHECK(jenv->CallStaticObjectMethod(id_cls, m_get_dev, 0) == nullptr);
    jobject dev = jenv->CallStaticObjectMethod(id_cls, m_get_dev, 1);
    TEST_CHECK(dev != nullptr);

    jmethodID m_name = jenv->GetMethodID(id_cls, "getName", "()Ljava/lang/String;");
    jstring jname = (jstring)jenv->CallObjectMethod(dev, m_name);
    const char *cname = jenv->GetStringUTFChars(jname, nullptr);
    TEST_CHECK(cname && std::strcmp(cname, "Microsoft X-Box 360 pad") == 0);
    jenv->ReleaseStringUTFChars(jname, cname);

    jmethodID m_src = jenv->GetMethodID(id_cls, "getSources", "()I");
    jint sources = jenv->CallIntMethod(dev, m_src);
    TEST_CHECK((sources & M5_SOURCE_JOYSTICK) == M5_SOURCE_JOYSTICK);
    TEST_CHECK((sources & M5_SOURCE_GAMEPAD) == M5_SOURCE_GAMEPAD);

    jmethodID m_mr = jenv->GetMethodID(id_cls, "getMotionRange", "(I)Landroid/view/InputDevice$MotionRange;");
    jobject mr_x = jenv->CallObjectMethod(dev, m_mr, M5_AXIS_X);
    TEST_CHECK(mr_x != nullptr);
    jclass mr_cls = jenv->FindClass("android/view/InputDevice$MotionRange");
    jmethodID m_mr_axis = jenv->GetMethodID(mr_cls, "getAxis", "()I");
    TEST_CHECK(jenv->CallIntMethod(mr_x, m_mr_axis) == M5_AXIS_X);

    /* Iterate getMotionRanges() -> expects 12 axes */
    jmethodID m_ranges = jenv->GetMethodID(id_cls, "getMotionRanges", "()Ljava/util/List;");
    jobject lst = jenv->CallObjectMethod(dev, m_ranges);
    TEST_CHECK(lst != nullptr);
    jclass lst_cls = jenv->FindClass("java/util/List");
    jmethodID m_iter = jenv->GetMethodID(lst_cls, "iterator", "()Ljava/util/Iterator;");
    jobject it = jenv->CallObjectMethod(lst, m_iter);
    jclass it_cls = jenv->FindClass("java/util/Iterator");
    jmethodID m_has = jenv->GetMethodID(it_cls, "hasNext", "()Z");
    jmethodID m_next = jenv->GetMethodID(it_cls, "next", "()Ljava/lang/Object;");
    int range_count = 0;
    while (jenv->CallBooleanMethod(it, m_has)) {
        jobject mr_item = jenv->CallObjectMethod(it, m_next);
        TEST_CHECK(mr_item != nullptr);
        range_count++;
    }
    TEST_CHECK(range_count == 12);

    /* KeyEvent + MotionEvent (1-arg, 2-arg pointer-indexed, obtain, recycle) JNI checks */
    jnivm::ENV *cpp_env = m2_get_cpp_env();
    TEST_CHECK(cpp_env != nullptr);

    m2_input_event_t kev{};
    kev.type = M2_INPUT_KEY;
    kev.device_id = 1;
    kev.source = M5_SOURCE_GAMEPAD;
    kev.action = M5_ACTION_DOWN;
    kev.keycode = M5_KEYCODE_BUTTON_X;
    auto jkev_sp = m2_create_input_event_obj(cpp_env, kev);
    jobject jkev = (jobject)jkev_sp.get();
    TEST_CHECK(jkev != nullptr);
    jclass ke_cls = jenv->FindClass("android/view/KeyEvent");
    TEST_CHECK(jenv->CallIntMethod(jkev, jenv->GetMethodID(ke_cls, "getKeyCode", "()I")) == M5_KEYCODE_BUTTON_X);
    TEST_CHECK(jenv->CallIntMethod(jkev, jenv->GetMethodID(ke_cls, "getAction", "()I")) == M5_ACTION_DOWN);

    m2_input_event_t mev{};
    mev.type = M2_INPUT_MOTION;
    mev.device_id = 1;
    mev.source = M5_SOURCE_JOYSTICK;
    mev.action = M5_ACTION_MOVE;
    mev.pointer_count = 2;
    mev.x[0] = 100.0f;
    mev.x[1] = 310.0f;
    mev.y[0] = 50.0f;
    mev.y[1] = 210.0f;
    mev.axes[M5_AXIS_Z] = -0.625f;
    mev.axes[M5_AXIS_LTRIGGER] = 0.75f;
    auto jmev_sp = m2_create_input_event_obj(cpp_env, mev);
    jobject jmev = (jobject)jmev_sp.get();
    TEST_CHECK(jmev != nullptr);
    jclass me_cls = jenv->FindClass("android/view/MotionEvent");
    jmethodID m_ax1 = jenv->GetMethodID(me_cls, "getAxisValue", "(I)F");
    jmethodID m_ax2 = jenv->GetMethodID(me_cls, "getAxisValue", "(II)F");
    jvalue a1[1]{};
    a1[0].i = M5_AXIS_Z;
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jmev, m_ax1, a1) - (-0.625f)) < 1e-5f);
    jvalue a2[2]{};
    a2[0].i = M5_AXIS_LTRIGGER;
    a2[1].i = 0;
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jmev, m_ax2, a2) - 0.75f) < 1e-5f);
    a2[0].i = M5_AXIS_X;
    a2[1].i = 1;
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jmev, m_ax2, a2) - 310.0f) < 1e-3f);

    /* MotionEvent.obtain(src) preserves axes/coords and recycle() resolves cleanly */
    jmethodID m_obtain = jenv->GetStaticMethodID(me_cls, "obtain",
                                               "(Landroid/view/MotionEvent;)Landroid/view/MotionEvent;");
    jmethodID m_recycle = jenv->GetMethodID(me_cls, "recycle", "()V");
    jobject jclone = jenv->CallStaticObjectMethod(me_cls, m_obtain, jmev);
    TEST_CHECK(jclone != nullptr && jclone != jmev);
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jclone, m_ax1, a1) - (-0.625f)) < 1e-5f);
    a2[0].i = M5_AXIS_LTRIGGER;
    a2[1].i = 0;
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jclone, m_ax2, a2) - 0.75f) < 1e-5f);
    jenv->CallVoidMethod(jclone, m_recycle);

    jni_m2_shutdown();
    m5_input_shutdown();
    rm_rf_dir(data_dir.c_str());
    std::printf("[PASS] test_m5_jni_input_device_and_events\n");
}

static int g_boot_poll_count = 0;
static int g_before_read_ok = 0;
static int g_camera_axes_ok = 0;
static int g_camera_occ_on_ok = 0;
static std::vector<uint8_t> g_before_rgba;
static so_module *g_live_il2cpp = nullptr;

static void check_unity_camera_axes(void) {
    if (!g_live_il2cpp) return;
    typedef void *(*resolve_icall_t)(const char *);
    typedef void *(*str_new_t)(const char *);
    typedef uint32_t (ABI_SOFTFP *get_axis_t)(void *);
    typedef uint32_t (ABI_SOFTFP *get_gpad_axis_t)(void *, int32_t);
    auto resolve = (resolve_icall_t)so_symbol(g_live_il2cpp, "il2cpp_resolve_icall");
    auto snew = (str_new_t)so_symbol(g_live_il2cpp, "il2cpp_string_new");
    if (!resolve || !snew) return;
    auto fn_axis = (get_axis_t)resolve("UnityEngine.Input::GetAxisRaw(System.String)");
    auto fn_gpad = (get_gpad_axis_t)(g_live_il2cpp->load_base + 0x2569a8u);
    auto u2f = [](uint32_t b) { float f = 0.0f; std::memcpy(&f, &b, 4); return f; };
    if (!fn_axis) return;
    float hv = u2f(fn_axis(snew("HorizontalView")));
    float vv = u2f(fn_axis(snew("VerticalView")));
    float g10 = u2f(fn_gpad(nullptr, 10));
    float g11 = u2f(fn_gpad(nullptr, 11));
    if (hv > 0.5f && vv < -0.5f && g10 > 0.5f && std::fabs(g11) > 0.5f) {
        g_camera_axes_ok = 1;
    }
    auto cam_main = (void *(ABI_SOFTFP *)(void))resolve("UnityEngine.Camera::get_main()");
    auto cam_occ = (int (ABI_SOFTFP *)(void *))resolve("UnityEngine.Camera::get_useOcclusionCulling()");
    if (cam_main && cam_occ) {
        void *cm = cam_main();
        if (cm && cam_occ(cm) == 1) {
            g_camera_occ_on_ok = 1;
        }
    }
}

static void m5_test_frame_poll(int *out_quit) {
    m5_input_poll_sdl_events(out_quit);
    g_boot_poll_count++;

    if (g_boot_poll_count == 14) {
        g_before_rgba.resize(480u * 320u * 4u, 0);
        int w = 0, h = 0;
        g_before_read_ok =
            (m3_graphics_read_last_frame_rgba(g_before_rgba.data(), g_before_rgba.size(), &w, &h) == 0 &&
             w == 480 && h == 320) ? 1 : 0;
        /* Push right-stick camera look + left-stick move via SDL events (coalesced into 1 MotionEvent) */
        SDL_Event ev{};
        ev.type = SDL_CONTROLLERAXISMOTION;
        ev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX;
        ev.caxis.value = 16384;
        SDL_PushEvent(&ev);
        ev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTX;
        ev.caxis.value = 24000;
        SDL_PushEvent(&ev);
        ev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTY;
        ev.caxis.value = -24000;
        SDL_PushEvent(&ev);
    } else if (g_boot_poll_count == 16) {
        check_unity_camera_axes();
    } else if (g_boot_poll_count == 18) {
        /* 1 event */
        m5_input_push_key(1, M5_SOURCE_GAMEPAD | M5_SOURCE_DPAD, M5_ACTION_DOWN, M5_KEYCODE_DPAD_RIGHT, 0);
    } else if (g_boot_poll_count == 20) {
        /* 2 events */
        m5_input_push_key(1, M5_SOURCE_GAMEPAD | M5_SOURCE_DPAD, M5_ACTION_UP, M5_KEYCODE_DPAD_RIGHT, 0);
        m5_input_push_touch(M5_ACTION_DOWN, 0, 208.0f, 252.0f);
    } else if (g_boot_poll_count == 22) {
        /* 2 events: TOUCH_UP + coalesced joystick reset */
        m5_input_push_touch(M5_ACTION_UP, 0, 208.0f, 252.0f);
        m5_input_push_joy_axis(1, M5_AXIS_X, 0.0f);
        m5_input_push_joy_axis(1, M5_AXIS_RX, 0.0f);
        m5_input_push_joy_axis(1, M5_AXIS_RY, 0.0f);
    } else if (g_boot_poll_count == 26) {
        /* 1 event */
        m5_input_push_key(1, M5_SOURCE_GAMEPAD, M5_ACTION_DOWN, M5_KEYCODE_BUTTON_B, 0);
    } else if (g_boot_poll_count == 28) {
        /* 1 event (total = 8 events: 1+1+2+2+1+1) */
        m5_input_push_key(1, M5_SOURCE_GAMEPAD, M5_ACTION_UP, M5_KEYCODE_BUTTON_B, 0);
    }
}

static void test_shadowgun_m5_live_boot_and_injection(void) {
    const char *lib_dir = "./inspection_output/extracted/lib/armeabi-v7a";
    const char *apk_path = "./SHADOWGUN-v1+7+0+Mali.apk";
    const char *obb_path = "./runtime/obb/main.170000014.com.madfingergames.shadowgun.obb";
    if (::access("./inspection_output/extracted/lib/armeabi-v7a/libunity.so", R_OK) != 0 ||
        ::access(apk_path, R_OK) != 0 ||
        ::access(obb_path, R_OK) != 0) {
        std::printf("[SKIP] test_shadowgun_m5_live_boot_and_injection (APK/OBB/libs absent)\n");
        return;
    }

    std::string data_dir = make_temp_dir("sg_m5_boot");

    m3_graphics_config_t gcfg{};
    gcfg.width = 480;
    gcfg.height = 320;
    gcfg.gles_major = 3;
    gcfg.vsync = 0;
    gcfg.fullscreen = 0;
    gcfg.backend = M3_BACKEND_MESA_SURFACELESS;
    gcfg.capture_last_rgba = 1;
    TEST_CHECK(m3_graphics_init(&gcfg) == 0);

    size_t n_egl = 0;
    const so_default_dynlib *egl_tbl = m3_graphics_get_dynlib_entries(&n_egl);
    TEST_CHECK(shadowgun_dynlib_register(egl_tbl, n_egl) == 0);

    m4_audio_config_t acfg{};
    acfg.backend = M4_AUDIO_SDL2_DUMMY;
    acfg.sample_rate_hz = 44100;
    acfg.channels = 2;
    acfg.buffer_frames = 512;
    TEST_CHECK(m4_audio_init(&acfg) == 0);

    m5_input_config_t icfg{};
    icfg.width = 480;
    icfg.height = 320;
    icfg.stick_deadzone = 0.08f;
    icfg.enable_sdl = 1;
    icfg.virtual_gamepad = 1;
    TEST_CHECK(m5_input_init(&icfg) == 0);

    m2_config_t cfg{};
    cfg.lib_dir = lib_dir;
    cfg.apk_path = apk_path;
    cfg.obb_path = obb_path;
    cfg.data_dir = data_dir.c_str();
    cfg.frames = 35;
    cfg.use_external_egl = 1;
    cfg.on_frame_poll = m5_test_frame_poll;
    cfg.get_swap_count = m3_graphics_get_swap_count;
    cfg.get_draw_count = m3_graphics_get_draw_count;
    cfg.pop_input_event = m5_input_pop_event;
    cfg.pop_focus_event = m5_input_pop_focus_event;
    cfg.is_gamepad_present = m5_input_is_gamepad_present;
    cfg.get_gamepad_name = m5_input_get_gamepad_name;
    cfg.on_input_injected = m5_input_notify_injected;

    g_boot_poll_count = 0;
    g_before_read_ok = 0;
    g_camera_axes_ok = 0;
    g_camera_occ_on_ok = 0;
    g_before_rgba.clear();
    TEST_CHECK(jni_m2_init(&cfg) == 0);

    size_t n_tbl = 0;
    const so_default_dynlib *tbl = shadowgun_get_dynlib(&n_tbl);
    so_module mods[3]{};
    const char *names[3] = {"libmain.so", "libunity.so", "libil2cpp.so"};
    for (int i = 0; i < 3; i++) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s/%s", cfg.lib_dir, names[i]);
        TEST_CHECK(so_load(&mods[i], path, 0) == 0);
        TEST_CHECK(so_relocate(&mods[i]) == 0);
        TEST_CHECK(so_resolve(&mods[i], tbl, n_tbl, 1) == 0);
        TEST_CHECK(so_finalize_protections(&mods[i]) == 0);
    }
    for (int i = 0; i < 3; i++) {
        so_initialize(&mods[i]);
    }
    g_live_il2cpp = &mods[2];

    TEST_CHECK(jni_m2_boot_and_run(mods, &cfg) == 0);
    TEST_CHECK(jni_m2_get_rendered_frames() == 35);
    TEST_CHECK(m3_graphics_get_swap_count() >= 35);
    TEST_CHECK(m3_graphics_get_draw_count() > 200);
    TEST_CHECK(g_before_read_ok == 1);
    TEST_CHECK(g_camera_axes_ok == 1);
    TEST_CHECK(g_camera_occ_on_ok == 1);
    TEST_CHECK(*(uint32_t *)(mods[1].load_base + 0x12f7b0u) == 0xea000005u);

    /* Verify live 480x320 framebuffer is non-black and changed after UI input */
    std::vector<uint8_t> after_rgba(480u * 320u * 4u, 0);
    int w = 0, h = 0;
    TEST_CHECK(m3_graphics_read_last_frame_rgba(after_rgba.data(), after_rgba.size(), &w, &h) == 0);
    TEST_CHECK(w == 480 && h == 320);
    size_t nonzero_px = 0;
    size_t diff_px = 0;
    for (size_t i = 0; i + 3 < after_rgba.size(); i += 4) {
        if (after_rgba[i] || after_rgba[i + 1] || after_rgba[i + 2]) nonzero_px++;
        if (after_rgba[i] != g_before_rgba[i] ||
            after_rgba[i + 1] != g_before_rgba[i + 1] ||
            after_rgba[i + 2] != g_before_rgba[i + 2]) {
            diff_px++;
        }
    }
    TEST_CHECK(nonzero_px > 50000);
    TEST_CHECK(diff_px > 0);

    m5_input_stats_t ist{};
    m5_input_get_stats(&ist);
    TEST_CHECK(ist.events_injected == 8);

    m4_audio_stats_t ast{};
    m4_audio_get_stats(&ast);
    TEST_CHECK(ast.enqueue_count > 100 && ast.peak_abs_sample > 100);

    uint64_t rss_kb = 0, hwm_kb = 0;
    m4_read_process_memory_kb(&rss_kb, &hwm_kb);
    TEST_CHECK(rss_kb > 0 && rss_kb < 800u * 1024u);

    std::printf("[PASS] test_shadowgun_m5_live_boot_and_injection: injected=%u nonzero=%zu diff_px=%zu swaps=%u draws=%u peak=%d rss=%.1fMB\n",
                ist.events_injected, nonzero_px, diff_px,
                m3_graphics_get_swap_count(), m3_graphics_get_draw_count(),
                ast.peak_abs_sample, (double)rss_kb / 1024.0);

    jni_m2_shutdown();
    for (int i = 2; i >= 0; i--) so_unload(&mods[i]);
    m5_input_shutdown();
    m4_audio_shutdown();
    m3_graphics_shutdown();
    rm_rf_dir(data_dir.c_str());
}

int main(void) {
    test_m5_unit_mapping_and_queue();
    test_m5_jni_input_device_and_events();
    test_shadowgun_m5_live_boot_and_injection();
    std::printf("ALL M5 INPUT TESTS PASSED\n");
    return 0;
}
