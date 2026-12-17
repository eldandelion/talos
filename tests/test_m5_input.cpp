#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m4_audio.h"
#include "loader/m5_input.h"
#include "loader/so_util.h"
#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "test_util.h"

#include <SDL.h>
#include <unistd.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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

static float float_from_bits(uint32_t bits) {
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

static void drain_events(void) {
    m2_input_event_t ev{};
    while (m5_input_pop_event(&ev) == 1) {}
}

static std::vector<m2_input_event_t> drain_event_list(void) {
    std::vector<m2_input_event_t> out;
    m2_input_event_t ev{};
    while (m5_input_pop_event(&ev) == 1) out.push_back(ev);
    return out;
}

static m5_control_profile_t make_profile_defaults(void) {
    m5_control_profile_t p;
    std::memset(&p, 0, sizeof(p));
    p.cursor.hotkey_btn = M5_BTN_NONE;
    p.cursor.hotkey_chord_btn = M5_BTN_NONE;
    p.cursor.stick = M5_STICK_LEFT;
    p.cursor.speed_px_per_sec = M5_DEFAULT_CURSOR_SPEED_PX;
    for (int i = 0; i < M5_MAX_STICKS; i++) {
        p.sticks[i].mode = M5_STICK_PASSTHROUGH;
        p.sticks[i].max_tilt_g = M5_DEFAULT_MAX_TILT_G;
        p.sticks[i].max_rad_s = M5_DEFAULT_MAX_RAD_S;
    }
    return p;
}

static void init_headless_with_profile(const m5_control_profile_t *profile) {
    m5_input_config_t cfg{};
    cfg.width = 480;
    cfg.height = 320;
    cfg.enable_sdl = 0;
    cfg.virtual_gamepad = 1;
    cfg.control_profile = profile;
    TEST_CHECK(m5_input_init(&cfg) == 0);
}

static m5_button_binding_t make_binding(m5_button_id_t btn, m5_bind_action_t act) {
    m5_button_binding_t b{};
    b.button = btn;
    b.action = act;
    b.target_layer = 0;
    return b;
}

static void add_binding(m5_layer_profile_t *layer, const m5_button_binding_t &b) {
    TEST_CHECK(layer->button_count < M5_MAX_BINDINGS_PER_LAYER);
    layer->buttons[layer->button_count++] = b;
}

static int g_saved_stdout_fd = -1;
static FILE *g_capture_file = nullptr;

static void begin_stdout_capture(void) {
    std::fflush(stdout);
    g_capture_file = std::tmpfile();
    TEST_CHECK(g_capture_file != nullptr);
    g_saved_stdout_fd = dup(fileno(stdout));
    TEST_CHECK(g_saved_stdout_fd >= 0);
    TEST_CHECK(dup2(fileno(g_capture_file), fileno(stdout)) >= 0);
}

static std::string end_stdout_capture(void) {
    std::fflush(stdout);
    TEST_CHECK(dup2(g_saved_stdout_fd, fileno(stdout)) >= 0);
    close(g_saved_stdout_fd);
    g_saved_stdout_fd = -1;
    std::fseek(g_capture_file, 0, SEEK_END);
    long sz = std::ftell(g_capture_file);
    std::fseek(g_capture_file, 0, SEEK_SET);
    std::string s;
    if (sz > 0) {
        s.resize((size_t)sz);
        size_t got = std::fread(&s[0], 1, (size_t)sz, g_capture_file);
        s.resize(got);
    }
    std::fclose(g_capture_file);
    g_capture_file = nullptr;
    return s;
}

static void test_m5_button_and_hotkey_parse(void) {
    struct NameCase { const char *name; m5_button_id_t id; };
    const NameCase cases[] = {
        {"a", M5_BTN_A}, {"b", M5_BTN_B}, {"x", M5_BTN_X}, {"y", M5_BTN_Y},
        {"l1", M5_BTN_L1}, {"r1", M5_BTN_R1}, {"l2", M5_BTN_L2}, {"r2", M5_BTN_R2},
        {"l3", M5_BTN_L3}, {"r3", M5_BTN_R3}, {"start", M5_BTN_START},
        {"select", M5_BTN_SELECT}, {"guide", M5_BTN_GUIDE},
        {"up", M5_BTN_UP}, {"down", M5_BTN_DOWN}, {"left", M5_BTN_LEFT},
        {"right", M5_BTN_RIGHT}, {"back", M5_BTN_BACK},
        {"dpad_up", M5_BTN_UP}, {"dpad_down", M5_BTN_DOWN},
        {"dpad_left", M5_BTN_LEFT}, {"dpad_right", M5_BTN_RIGHT},
        {"A", M5_BTN_A}, {"L1", M5_BTN_L1}, {"DPAD_UP", M5_BTN_UP},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        TEST_CHECK(m5_button_from_name(cases[i].name) == cases[i].id);
    }
    TEST_CHECK(m5_button_from_name("banana") == M5_BTN_NONE);
    TEST_CHECK(m5_button_from_name("") == M5_BTN_NONE);
    TEST_CHECK(m5_button_from_name(nullptr) == M5_BTN_NONE);

    m5_button_id_t first = M5_BTN_A, chord = M5_BTN_A;
    TEST_CHECK(m5_hotkey_parse("l3", &first, &chord) == 0);
    TEST_CHECK(first == M5_BTN_L3 && chord == M5_BTN_NONE);
    TEST_CHECK(m5_hotkey_parse("select+x", &first, &chord) == 0);
    TEST_CHECK(first == M5_BTN_SELECT && chord == M5_BTN_X);
    TEST_CHECK(m5_hotkey_parse("  dpad_left + y ", &first, &chord) == 0);
    TEST_CHECK(first == M5_BTN_LEFT && chord == M5_BTN_Y);
    TEST_CHECK(m5_hotkey_parse("a+", &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse("+a", &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse("a+b+c", &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse("a++b", &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse("banana", &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse("", &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse(nullptr, &first, &chord) != 0);
    TEST_CHECK(m5_hotkey_parse("l3", nullptr, nullptr) == 0);
    std::printf("[PASS] test_m5_button_and_hotkey_parse\n");
}

static void test_m5_control_layers_and_stuck_cleanup(void) {
    m5_control_profile_t prof = make_profile_defaults();
    prof.layer_count = 3;
    std::strncpy(prof.layers[0].name, "base", M5_LAYER_NAME_MAX - 1);
    std::strncpy(prof.layers[1].name, "aim", M5_LAYER_NAME_MAX - 1);
    std::strncpy(prof.layers[2].name, "alt", M5_LAYER_NAME_MAX - 1);

    m5_button_binding_t b = make_binding(M5_BTN_A, M5_BIND_TOUCH);
    b.norm_x = 0.2f; b.norm_y = 0.8f;
    add_binding(&prof.layers[0], b);
    b = make_binding(M5_BTN_B, M5_BIND_KEY);
    b.keycode = 66;
    add_binding(&prof.layers[0], b);
    b = make_binding(M5_BTN_Y, M5_BIND_LAYER_HOLD);
    b.target_layer = 1;
    add_binding(&prof.layers[0], b);
    b = make_binding(M5_BTN_SELECT, M5_BIND_LAYER_TOGGLE);
    b.target_layer = 2;
    add_binding(&prof.layers[0], b);
    b = make_binding(M5_BTN_R1, M5_BIND_TOUCH);
    b.norm_x = 0.7f; b.norm_y = 0.7f;
    add_binding(&prof.layers[0], b);

    prof.layers[1].suppress_unmapped = 1;
    b = make_binding(M5_BTN_A, M5_BIND_BLOCK);
    add_binding(&prof.layers[1], b);
    b = make_binding(M5_BTN_L1, M5_BIND_TOUCH);
    b.norm_x = 0.4f; b.norm_y = 0.4f;
    add_binding(&prof.layers[1], b);
    b = make_binding(M5_BTN_X, M5_BIND_KEY);
    b.keycode = 99;
    add_binding(&prof.layers[1], b);

    b = make_binding(M5_BTN_A, M5_BIND_TOUCH);
    b.norm_x = 0.6f; b.norm_y = 0.4f;
    add_binding(&prof.layers[2], b);
    b = make_binding(M5_BTN_B, M5_BIND_KEY);
    b.keycode = 62;
    add_binding(&prof.layers[2], b);

    init_headless_with_profile(&prof);
    /* Profile must have been copied by value. */
    std::memset(&prof, 0, sizeof(prof));
    drain_events();

    /* Base layer touch binding */
    m5_input_push_button(M5_BTN_A, 1);
    m2_input_event_t ev{};
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && (ev.source & M5_SOURCE_TOUCHSCREEN));
    TEST_CHECK(ev.action == M5_ACTION_DOWN && ev.pointer_count == 1);
    TEST_CHECK(ev.pointer_ids[0] == M5_VIRT_POINTER_ID_BASE);
    TEST_CHECK(std::fabs(ev.x[0] - 96.0f) < 1e-3f && std::fabs(ev.y[0] - 256.0f) < 1e-3f);
    m5_input_push_button(M5_BTN_A, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_UP &&
               ev.pointer_count == 1 && ev.pointer_ids[0] == M5_VIRT_POINTER_ID_BASE);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Base layer key binding */
    m5_input_push_button(M5_BTN_B, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN && ev.keycode == 66);
    m5_input_push_button(M5_BTN_B, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_UP && ev.keycode == 66);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Layer hold cleanup: activating aim releases active virtual touch */
    m5_input_push_button(M5_BTN_A, 1);
    drain_events();
    m5_input_push_button(M5_BTN_Y, 1);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        int ups = 0;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type == M2_INPUT_MOTION &&
                (evs[i].action & M5_ACTION_MASK) == M5_ACTION_UP) {
                ups++;
                TEST_CHECK(evs[i].pointer_ids[0] == M5_VIRT_POINTER_ID_BASE);
            }
        }
        TEST_CHECK(ups == 1);
    }
    /* Still-held A is swallowed by aim layer block and does not re-press on release */
    m5_input_push_button(M5_BTN_A, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_button(M5_BTN_A, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_button(M5_BTN_A, 0);
    /* Unmapped button swallowed due to suppress_unmapped */
    m5_input_push_button(M5_BTN_R2, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_button(M5_BTN_R2, 0);
    /* Base binding still visible through aim layer (B=key 66) */
    m5_input_push_button(M5_BTN_B, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.keycode == 66 && ev.action == M5_ACTION_DOWN);
    m5_input_push_button(M5_BTN_B, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.keycode == 66 && ev.action == M5_ACTION_UP);

    /* Layer-specific touch binding succeeds while aim held */
    m5_input_push_button(M5_BTN_L1, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    TEST_CHECK(std::fabs(ev.x[0] - 192.0f) < 1e-3f && std::fabs(ev.y[0] - 128.0f) < 1e-3f);
    /* Releasing the hold layer releases layer touch even though L1 is still held */
    m5_input_push_button(M5_BTN_Y, 0);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        int ups = 0;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type == M2_INPUT_MOTION &&
                (evs[i].action & M5_ACTION_MASK) == M5_ACTION_UP) {
                ups++;
            }
        }
        TEST_CHECK(ups == 1);
    }
    m5_input_push_button(M5_BTN_L1, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Layer toggle override + multi-pointer cleanup */
    m5_input_push_button(M5_BTN_A, 1);
    m5_input_push_button(M5_BTN_R1, 1);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        TEST_CHECK(evs.size() == 2);
        TEST_CHECK(evs[0].type == M2_INPUT_MOTION &&
                   (evs[0].action & M5_ACTION_MASK) == M5_ACTION_DOWN);
        TEST_CHECK(evs[1].type == M2_INPUT_MOTION &&
                   (evs[1].action & M5_ACTION_MASK) == M5_ACTION_POINTER_DOWN);
    }
    m5_input_push_button(M5_BTN_SELECT, 1);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        int pressed_ids = 0;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type == M2_INPUT_MOTION) {
                int masked = evs[i].action & M5_ACTION_MASK;
                if (masked == M5_ACTION_POINTER_UP || masked == M5_ACTION_UP) {
                    pressed_ids += evs[i].pointer_count;
                }
            }
        }
        TEST_CHECK(!evs.empty());
        TEST_CHECK(pressed_ids >= 2);
    }
    m5_input_push_button(M5_BTN_SELECT, 0);
    m5_input_push_button(M5_BTN_A, 0);
    m5_input_push_button(M5_BTN_R1, 0);
    drain_events();
    /* Virtual table is clean: a fresh physical touch is the only active pointer */
    m5_input_push_touch(M5_ACTION_DOWN, 1, 10.0f, 10.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.pointer_count == 1 && ev.pointer_ids[0] == 1);
    m5_input_push_touch(M5_ACTION_UP, 1, 10.0f, 10.0f);
    drain_events();

    /* Alt layer override coordinates: toggle alt off then back on */
    m5_input_push_button(M5_BTN_SELECT, 1);
    m5_input_push_button(M5_BTN_SELECT, 0);
    m5_input_push_button(M5_BTN_SELECT, 1);
    m5_input_push_button(M5_BTN_SELECT, 0);
    m5_input_push_button(M5_BTN_A, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    TEST_CHECK(std::fabs(ev.x[0] - 288.0f) < 1e-3f && std::fabs(ev.y[0] - 128.0f) < 1e-3f);

    /* Profile replace releases active virtual touch and clears layers */
    m5_input_set_control_profile(nullptr);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_UP);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_button(M5_BTN_A, 0);
    /* No profile -> passthrough A key */
    m5_input_push_button(M5_BTN_A, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.keycode == M5_KEYCODE_BUTTON_A &&
               ev.action == M5_ACTION_DOWN);
    m5_input_push_button(M5_BTN_A, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.keycode == M5_KEYCODE_BUTTON_A &&
               ev.action == M5_ACTION_UP);
    m5_input_shutdown();

    /* Focus loss clears virtual touches */
    m5_control_profile_t focus_prof = make_profile_defaults();
    focus_prof.layer_count = 1;
    m5_button_binding_t fb = make_binding(M5_BTN_A, M5_BIND_TOUCH);
    fb.norm_x = 0.2f; fb.norm_y = 0.8f;
    add_binding(&focus_prof.layers[0], fb);
    m5_input_config_t cfg{};
    cfg.width = 480;
    cfg.height = 320;
    cfg.enable_sdl = 1;
    cfg.virtual_gamepad = 1;
    cfg.control_profile = &focus_prof;
    TEST_CHECK(m5_input_init(&cfg) == 0);
    m5_input_push_button(M5_BTN_A, 1);
    drain_events();
    SDL_Event fev{};
    fev.type = SDL_WINDOWEVENT;
    fev.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
    SDL_PushEvent(&fev);
    int quit = 0;
    m5_input_poll_sdl_events(&quit);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        int released = 0;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type == M2_INPUT_MOTION &&
                (evs[i].action & M5_ACTION_MASK) == M5_ACTION_CANCEL) {
                released = 1;
            }
        }
        TEST_CHECK(released == 1);
    }
    m5_input_push_button(M5_BTN_A, 0);
    m5_input_shutdown();
    std::printf("[PASS] test_m5_control_layers_and_stuck_cleanup\n");
}

static void test_m5_control_button_bindings(void) {
    m5_control_profile_t prof = make_profile_defaults();
    prof.layer_count = 1;
    std::strncpy(prof.layers[0].name, "base", M5_LAYER_NAME_MAX - 1);

    m5_button_binding_t b = make_binding(M5_BTN_A, M5_BIND_KEY);
    b.keycode = 66;
    add_binding(&prof.layers[0], b);
    add_binding(&prof.layers[0], make_binding(M5_BTN_B, M5_BIND_BLOCK));
    b = make_binding(M5_BTN_X, M5_BIND_SWIPE);
    b.norm_x = 0.1f; b.norm_y = 0.2f;
    b.norm_x2 = 0.9f; b.norm_y2 = 0.8f;
    b.duration_ms = 200;
    add_binding(&prof.layers[0], b);
    add_binding(&prof.layers[0], make_binding(M5_BTN_Y, M5_BIND_PASSTHROUGH));
    b = make_binding(M5_BTN_L1, M5_BIND_TOUCH);
    b.norm_x = 0.5f; b.norm_y = 0.5f;
    add_binding(&prof.layers[0], b);
    b = make_binding(M5_BTN_R1, M5_BIND_SWIPE);
    b.norm_x = 0.5f; b.norm_y = 0.5f;
    b.norm_x2 = 0.5f; b.norm_y2 = 0.5f;
    b.duration_ms = 0; /* must be clamped to 1 ms */
    add_binding(&prof.layers[0], b);

    init_headless_with_profile(&prof);
    drain_events();
    m2_input_event_t ev{};

    /* Key binding press/release */
    m5_input_push_button(M5_BTN_A, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN && ev.keycode == 66);
    TEST_CHECK((ev.source & M5_SOURCE_GAMEPAD) != 0);
    m5_input_push_button(M5_BTN_A, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_UP && ev.keycode == 66);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Block binding swallows both edges */
    m5_input_push_button(M5_BTN_B, 1);
    m5_input_push_button(M5_BTN_B, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Passthrough emits default Android keycode */
    m5_input_push_button(M5_BTN_Y, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN &&
               ev.keycode == M5_KEYCODE_BUTTON_Y);
    m5_input_push_button(M5_BTN_Y, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_UP &&
               ev.keycode == M5_KEYCODE_BUTTON_Y);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Touch binding press/release */
    m5_input_push_button(M5_BTN_L1, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN && ev.pointer_count == 1);
    TEST_CHECK(std::fabs(ev.x[0] - 240.0f) < 1e-3f && std::fabs(ev.y[0] - 160.0f) < 1e-3f);
    m5_input_push_button(M5_BTN_L1, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_UP && ev.pointer_count == 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Swipe: linear movement over 200 ms then release */
    m5_input_push_button(M5_BTN_X, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    TEST_CHECK(std::fabs(ev.x[0] - 48.0f) < 1e-3f && std::fabs(ev.y[0] - 64.0f) < 1e-3f);
    m5_input_tick(100);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 240.0f) < 1e-2f && std::fabs(ev.y[0] - 160.0f) < 1e-2f);
    m5_input_tick(200);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        int saw_end = 0, saw_up = 0;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type != M2_INPUT_MOTION) continue;
            int masked = evs[i].action & M5_ACTION_MASK;
            if (masked == M5_ACTION_MOVE &&
                std::fabs(evs[i].x[0] - 432.0f) < 1e-2f &&
                std::fabs(evs[i].y[0] - 256.0f) < 1e-2f) {
                saw_end = 1;
            }
            if (masked == M5_ACTION_UP) saw_up = 1;
        }
        TEST_CHECK(saw_end == 1 && saw_up == 1);
    }
    m5_input_push_button(M5_BTN_X, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_tick(300);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Zero-duration swipe clamps to 1 ms and completes on the next tick */
    m5_input_push_button(M5_BTN_R1, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    m5_input_tick(400);
    {
        std::vector<m2_input_event_t> evs = drain_event_list();
        int saw_up = 0;
        for (size_t i = 0; i < evs.size(); i++) {
            if (evs[i].type == M2_INPUT_MOTION &&
                (evs[i].action & M5_ACTION_MASK) == M5_ACTION_UP) {
                saw_up = 1;
            }
        }
        TEST_CHECK(saw_up == 1);
    }
    m5_input_push_button(M5_BTN_R1, 0);
    drain_events();

    /* suppress_unmapped swallows unmapped buttons but keeps mapped ones */
    m5_control_profile_t sup = make_profile_defaults();
    sup.layer_count = 1;
    sup.layers[0].suppress_unmapped = 1;
    m5_button_binding_t kb = make_binding(M5_BTN_A, M5_BIND_KEY);
    kb.keycode = 66;
    add_binding(&sup.layers[0], kb);
    m5_input_set_control_profile(&sup);
    m5_input_push_button(M5_BTN_R2, 1);
    m5_input_push_button(M5_BTN_R2, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_button(M5_BTN_A, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.keycode == 66 && ev.action == M5_ACTION_DOWN);
    m5_input_push_button(M5_BTN_A, 0);
    drain_events();

    /* Empty profile falls back to passthrough for unmapped buttons */
    m5_control_profile_t empty = make_profile_defaults();
    empty.layer_count = 1;
    m5_input_set_control_profile(&empty);
    m5_input_push_button(M5_BTN_Y, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN &&
               ev.keycode == M5_KEYCODE_BUTTON_Y);
    m5_input_push_button(M5_BTN_Y, 0);
    drain_events();

    m5_input_shutdown();
    std::printf("[PASS] test_m5_control_button_bindings\n");
}

static void test_m5_control_sticks(void) {
    m5_control_profile_t prof = make_profile_defaults();
    prof.layer_count = 1;
    m5_stick_profile_t &ls = prof.sticks[M5_STICK_LEFT];
    ls.mode = M5_STICK_TOUCH_JOYSTICK;
    ls.center_x = 0.2f; ls.center_y = 0.75f;
    ls.radius_x = 0.12f; ls.radius_y = 0.12f;
    ls.recenter = 1;
    m5_stick_profile_t &rs = prof.sticks[M5_STICK_RIGHT];
    rs.mode = M5_STICK_TOUCH_DRAG;
    rs.anchor_x = 0.6f; rs.anchor_y = 0.5f;
    rs.sensitivity = 1.5f;
    rs.recenter = 1;

    init_headless_with_profile(&prof);
    drain_events();
    m2_input_event_t ev{};

    /* Touch joystick: down at center, move to center + stick*radius */
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.5f);
    m5_input_push_joy_axis(1, M5_AXIS_Y, -0.5f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0); /* non-passthrough stick emits nothing on axis push */
    m5_input_tick(100);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && (ev.source & M5_SOURCE_TOUCHSCREEN));
    TEST_CHECK((ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN &&
               ev.pointer_ids[0] >= M5_VIRT_POINTER_ID_BASE &&
               ev.pointer_ids[0] <= M5_VIRT_POINTER_ID_MAX);
    TEST_CHECK(std::fabs(ev.x[0] - 96.0f) < 1e-2f && std::fabs(ev.y[0] - 240.0f) < 1e-2f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 124.8f) < 0.1f && std::fabs(ev.y[0] - 220.8f) < 0.1f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    m5_input_push_joy_axis(1, M5_AXIS_X, 0.8f);
    m5_input_tick(200);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 142.08f) < 0.2f && std::fabs(ev.y[0] - 220.8f) < 0.2f);
    m5_input_pop_event(&ev);

    /* Recenter lifts virtual pointer */
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.0f);
    m5_input_push_joy_axis(1, M5_AXIS_Y, 0.0f);
    m5_input_tick(300);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_UP);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_tick(400);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Touch drag: relative accumulation from anchor */
    m5_input_push_joy_axis(1, M5_AXIS_Z, 1.0f);
    m5_input_push_joy_axis(1, M5_AXIS_RZ, 0.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_tick(500);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    TEST_CHECK(std::fabs(ev.x[0] - 288.0f) < 1e-2f && std::fabs(ev.y[0] - 160.0f) < 1e-2f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 360.0f) < 0.5f && std::fabs(ev.y[0] - 160.0f) < 0.5f);
    m5_input_tick(600);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 432.0f) < 0.5f && std::fabs(ev.y[0] - 160.0f) < 0.5f);

    /* Recenter releases and resets anchor for next deflection */
    m5_input_push_joy_axis(1, M5_AXIS_Z, 0.0f);
    m5_input_tick(700);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_UP);
    m5_input_tick(800);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    m5_input_push_joy_axis(1, M5_AXIS_Z, 0.5f);
    m5_input_tick(900);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    TEST_CHECK(std::fabs(ev.x[0] - 288.0f) < 1e-2f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 324.0f) < 0.5f);
    m5_input_push_joy_axis(1, M5_AXIS_Z, 0.0f);
    drain_events();

    /* recenter=false keeps pointer down and continues from last position */
    prof.sticks[M5_STICK_RIGHT].recenter = 0;
    m5_input_set_control_profile(&prof);
    drain_events();
    m5_input_push_joy_axis(1, M5_AXIS_Z, 1.0f);
    m5_input_tick(100);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK((ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(std::fabs(ev.x[0] - 360.0f) < 0.5f);
    m5_input_tick(200);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(std::fabs(ev.x[0] - 432.0f) < 0.5f);
    m5_input_push_joy_axis(1, M5_AXIS_Z, 0.0f);
    m5_input_tick(300);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_joy_axis(1, M5_AXIS_Z, 1.0f);
    m5_input_tick(400);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(std::fabs(ev.x[0] - 504.0f) < 0.6f);

    m5_input_shutdown();
    std::printf("[PASS] test_m5_control_sticks\n");
}

static void test_m5_control_cursor(void) {
    m5_control_profile_t prof = make_profile_defaults();
    prof.layer_count = 1;
    prof.cursor.enabled = 1;
    prof.cursor.start_active = 0;
    prof.cursor.hotkey_btn = M5_BTN_L3;
    prof.cursor.hotkey_chord_btn = M5_BTN_NONE;
    prof.cursor.stick = M5_STICK_LEFT;
    prof.cursor.speed_px_per_sec = 240.0f;
    prof.cursor.log_coords = 0;

    init_headless_with_profile(&prof);
    drain_events();
    int vis = -1, pressed = -1;
    float nx = -1.0f, ny = -1.0f;
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(vis == 0 && pressed == 0);
    TEST_CHECK(std::fabs(nx - 0.5f) < 1e-5f && std::fabs(ny - 0.5f) < 1e-5f);

    /* Hotkey toggles cursor visibility */
    m5_input_push_button(M5_BTN_L3, 1);
    m5_input_push_button(M5_BTN_L3, 0);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(vis == 1);
    TEST_CHECK(m5_input_pop_event(nullptr) == 0);

    /* Cursor integration uses speed px/s and normalized coordinates */
    m5_input_push_joy_axis(1, M5_AXIS_X, 1.0f);
    drain_events();
    m5_input_tick(100);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.55f) < 1e-4f && std::fabs(ny - 0.5f) < 1e-4f);
    m5_input_tick(200);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.60f) < 1e-4f);

    /* Clamp at [0,1] */
    uint32_t t = 200;
    for (int i = 0; i < 12; i++) {
        t += 100;
        m5_input_tick(t);
    }
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 1.0f) < 1e-5f && vis == 1);

    /* Cursor A presses/drags pointer 79; B emits BACK */
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.0f);
    drain_events();
    m5_input_push_button(M5_BTN_A, 1);
    m2_input_event_t ev{};
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && (ev.source & M5_SOURCE_TOUCHSCREEN));
    TEST_CHECK((ev.action & M5_ACTION_MASK) == M5_ACTION_DOWN && ev.pointer_count == 1);
    TEST_CHECK(ev.pointer_ids[0] == M5_VIRT_POINTER_ID_MAX);
    TEST_CHECK(std::fabs(ev.x[0] - 480.0f) < 1e-3f && std::fabs(ev.y[0] - 160.0f) < 1e-3f);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(pressed == 1);
    m5_input_push_joy_axis(1, M5_AXIS_Y, 1.0f);
    drain_events();
    t += 100;
    m5_input_tick(t);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(ny - 0.575f) < 1e-4f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION && ev.action == M5_ACTION_MOVE);
    TEST_CHECK(ev.pointer_ids[0] == M5_VIRT_POINTER_ID_MAX);
    TEST_CHECK(std::fabs(ev.y[0] - 0.575f * 320.0f) < 1e-2f);
    m5_input_push_button(M5_BTN_A, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_MOTION &&
               (ev.action & M5_ACTION_MASK) == M5_ACTION_UP);
    TEST_CHECK(ev.pointer_ids[0] == M5_VIRT_POINTER_ID_MAX);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(pressed == 0);

    m5_input_push_button(M5_BTN_B, 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN &&
               ev.keycode == M5_KEYCODE_BACK);
    m5_input_push_button(M5_BTN_B, 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_UP &&
               ev.keycode == M5_KEYCODE_BACK);

    /* Toggle off prevents movement */
    m5_input_push_button(M5_BTN_L3, 1);
    m5_input_push_button(M5_BTN_L3, 0);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(vis == 0);
    m5_input_push_joy_axis(1, M5_AXIS_X, 1.0f);
    drain_events();
    t += 100;
    m5_input_tick(t);
    float nx_off = 0.0f, ny_off = 0.0f;
    m5_input_get_cursor_state(&vis, &nx_off, &ny_off, &pressed);
    TEST_CHECK(std::fabs(ny_off - 0.575f) < 1e-4f);
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.0f);
    m5_input_push_joy_axis(1, M5_AXIS_Y, 0.0f);
    m5_input_push_button(M5_BTN_A, 0);
    m5_input_shutdown();

    /* Chord hotkey */
    m5_control_profile_t chord_prof = make_profile_defaults();
    chord_prof.layer_count = 1;
    chord_prof.cursor.enabled = 1;
    chord_prof.cursor.hotkey_btn = M5_BTN_SELECT;
    chord_prof.cursor.hotkey_chord_btn = M5_BTN_X;
    init_headless_with_profile(&chord_prof);
    drain_events();
    m5_input_push_button(M5_BTN_SELECT, 1);
    m5_input_push_button(M5_BTN_X, 1);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(vis == 1);
    m5_input_push_button(M5_BTN_SELECT, 0);
    m5_input_push_button(M5_BTN_X, 0);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(vis == 1);
    m5_input_push_button(M5_BTN_SELECT, 1);
    m5_input_push_button(M5_BTN_X, 1);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(vis == 0);
    m5_input_push_button(M5_BTN_SELECT, 0);
    m5_input_push_button(M5_BTN_X, 0);
    m5_input_shutdown();

    /* start_active + throttled log line */
    m5_control_profile_t log_prof = make_profile_defaults();
    log_prof.layer_count = 1;
    log_prof.cursor.enabled = 1;
    log_prof.cursor.start_active = 1;
    log_prof.cursor.log_coords = 1;
    log_prof.cursor.speed_px_per_sec = 240.0f;
    log_prof.cursor.stick = M5_STICK_LEFT;
    init_headless_with_profile(&log_prof);
    drain_events();
    begin_stdout_capture();
    m5_input_tick(100);
    std::string captured = end_stdout_capture();
    TEST_CHECK(captured.find("[M5-CURSOR] x=") != std::string::npos);
    TEST_CHECK(captured.find("x=0.500") != std::string::npos);
    TEST_CHECK(captured.find("y=0.500") != std::string::npos);
    m5_input_shutdown();

    std::printf("[PASS] test_m5_control_cursor\n");
}

static void test_m5_control_sensors(void) {
    m5_control_profile_t prof = make_profile_defaults();
    prof.layer_count = 1;
    prof.sensor.accel_enabled = 1;
    prof.sensor.gyro_enabled = 1;
    prof.sensor.smoothing = 0.0f;
    prof.sticks[M5_STICK_LEFT].mode = M5_STICK_SENSOR_ACCEL;
    prof.sticks[M5_STICK_LEFT].max_tilt_g = 1.0f;
    prof.sticks[M5_STICK_RIGHT].mode = M5_STICK_SENSOR_GYRO;
    prof.sticks[M5_STICK_RIGHT].max_rad_s = 2.0f;
    prof.sticks[M5_STICK_RIGHT].invert_x = 1;
    prof.sticks[M5_STICK_RIGHT].invert_y = 0;

    init_headless_with_profile(&prof);
    drain_events();

    float xyz[3] = {99.0f, 99.0f, 99.0f};
    int64_t ts = -1;
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0]) < 1e-4f && std::fabs(xyz[1]) < 1e-4f &&
               std::fabs(xyz[2] - 9.81f) < 1e-3f);

    m5_input_push_joy_axis(1, M5_AXIS_X, 0.5f);
    m5_input_push_joy_axis(1, M5_AXIS_Y, 0.25f);
    m5_input_push_joy_axis(1, M5_AXIS_Z, 0.5f);
    m5_input_push_joy_axis(1, M5_AXIS_RZ, 0.25f);
    TEST_CHECK(m5_input_pop_event(nullptr) == 0); /* sensor-mode sticks do not emit joystick events */
    m5_input_tick(100);

    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    float exp_ax = 0.5f * 9.81f;
    float exp_ay = 0.25f * 9.81f;
    float exp_az = std::sqrt(0.84375f) * 9.81f;
    TEST_CHECK(std::fabs(xyz[0] - exp_ax) < 1e-3f);
    TEST_CHECK(std::fabs(xyz[1] - exp_ay) < 1e-3f);
    TEST_CHECK(std::fabs(xyz[2] - exp_az) < 1e-3f);

    float gxyz[3] = {99.0f, 99.0f, 99.0f};
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_GRAVITY, gxyz, &ts) == 1);
    TEST_CHECK(std::fabs(gxyz[0] - exp_ax) < 1e-3f &&
               std::fabs(gxyz[1] - exp_ay) < 1e-3f &&
               std::fabs(gxyz[2] - exp_az) < 1e-3f);

    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_GYROSCOPE, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - (-1.0f)) < 1e-4f); /* invert_x * 0.5 * 2.0 */
    TEST_CHECK(std::fabs(xyz[1] - 0.5f) < 1e-4f);    /* 0.25 * 2.0 */
    TEST_CHECK(std::fabs(xyz[2]) < 1e-4f);
    TEST_CHECK(m5_input_get_sensor_sample(99, xyz, &ts) == 0);
    m5_input_shutdown();
    drain_events();

    /* Invert + max_tilt scale */
    m5_control_profile_t inv = make_profile_defaults();
    inv.layer_count = 1;
    inv.sensor.accel_enabled = 1;
    inv.sticks[M5_STICK_LEFT].mode = M5_STICK_SENSOR_ACCEL;
    inv.sticks[M5_STICK_LEFT].max_tilt_g = 2.0f;
    inv.sticks[M5_STICK_LEFT].invert_x = 1;
    inv.sticks[M5_STICK_LEFT].invert_y = 1;
    init_headless_with_profile(&inv);
    drain_events();
    m5_input_push_joy_axis(1, M5_AXIS_X, 0.5f);
    m5_input_push_joy_axis(1, M5_AXIS_Y, 0.25f);
    m5_input_tick(100);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - (-0.5f * 2.0f * 9.81f)) < 1e-2f);
    TEST_CHECK(std::fabs(xyz[1] - (-0.25f * 2.0f * 9.81f)) < 1e-2f);
    TEST_CHECK(std::fabs(xyz[2] - exp_az) < 1e-2f);
    m5_input_shutdown();

    /* Smoothing converges gradually toward stick-derived target */
    m5_control_profile_t smooth = make_profile_defaults();
    smooth.layer_count = 1;
    smooth.sensor.accel_enabled = 1;
    smooth.sensor.smoothing = 0.5f;
    smooth.sticks[M5_STICK_LEFT].mode = M5_STICK_SENSOR_ACCEL;
    smooth.sticks[M5_STICK_LEFT].max_tilt_g = 1.0f;
    init_headless_with_profile(&smooth);
    drain_events();
    m5_input_push_joy_axis(1, M5_AXIS_X, 1.0f);
    m5_input_push_joy_axis(1, M5_AXIS_Y, 0.0f);
    m5_input_tick(100);
    float raw_z = std::sqrt(0.5f) * 9.81f;
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - 9.81f * 0.5f) < 1e-3f);
    TEST_CHECK(std::fabs(xyz[2] - (9.81f + raw_z) * 0.5f) < 1e-3f);
    m5_input_tick(200);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - (4.905f + 0.5f * (9.81f - 4.905f))) < 1e-3f);
    TEST_CHECK(std::fabs(xyz[0] - 7.3575f) < 1e-3f);

    /* Explicit push_sensor overrides are returned verbatim and survive ticks */
    m5_input_push_sensor(M2_SENSOR_ACCELEROMETER, 1.0f, 2.0f, 3.0f, 123456789LL);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - 1.0f) < 1e-5f && std::fabs(xyz[1] - 2.0f) < 1e-5f &&
               std::fabs(xyz[2] - 3.0f) < 1e-5f && ts == 123456789LL);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_GRAVITY, gxyz, &ts) == 1);
    TEST_CHECK(std::fabs(gxyz[0] - 1.0f) < 1e-5f && std::fabs(gxyz[1] - 2.0f) < 1e-5f &&
               std::fabs(gxyz[2] - 3.0f) < 1e-5f);
    m5_input_tick(300);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - 1.0f) < 1e-5f && std::fabs(xyz[1] - 2.0f) < 1e-5f);
    m5_input_push_sensor(M2_SENSOR_GYROSCOPE, 0.1f, 0.2f, 0.3f, 987654321LL);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_GYROSCOPE, xyz, &ts) == 1);
    TEST_CHECK(std::fabs(xyz[0] - 0.1f) < 1e-5f && std::fabs(xyz[1] - 0.2f) < 1e-5f &&
               std::fabs(xyz[2] - 0.3f) < 1e-5f && ts == 987654321LL);
    m5_input_shutdown();

    /* Disabled sensors report no sample */
    m5_input_config_t cfg{};
    cfg.width = 480;
    cfg.height = 320;
    cfg.enable_sdl = 0;
    TEST_CHECK(m5_input_init(&cfg) == 0);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 0);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_GYROSCOPE, xyz, &ts) == 0);
    TEST_CHECK(m5_input_get_sensor_sample(M2_SENSOR_GRAVITY, xyz, &ts) == 0);
    m5_input_shutdown();
    std::printf("[PASS] test_m5_control_sensors\n");
}

static void test_m5_control_tick_clamp(void) {
    m5_control_profile_t prof = make_profile_defaults();
    prof.layer_count = 1;
    prof.cursor.enabled = 1;
    prof.cursor.start_active = 1;
    prof.cursor.stick = M5_STICK_LEFT;
    prof.cursor.speed_px_per_sec = 480.0f; /* 0.1 normalized per 100 ms at 480x320 */
    prof.cursor.log_coords = 0;
    init_headless_with_profile(&prof);
    drain_events();
    m5_input_push_joy_axis(1, M5_AXIS_X, 1.0f);
    drain_events();

    int vis = 0, pressed = 0;
    float nx = 0.0f, ny = 0.0f;
    m5_input_tick(100);
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.60f) < 1e-4f);
    m5_input_tick(10000); /* dt = 9900 clamped to 100 ms */
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.70f) < 1e-4f);
    m5_input_tick(10050); /* dt = 50 ms */
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.75f) < 1e-4f);
    m5_input_tick(10000); /* backwards clock -> dt = 0 */
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.75f) < 1e-4f);
    m5_input_tick(10100); /* dt = 100 ms */
    m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
    TEST_CHECK(std::fabs(nx - 0.85f) < 1e-4f);

    m5_input_shutdown();
    m5_input_tick(12345); /* safe no-op when uninitialized */
    std::printf("[PASS] test_m5_control_tick_clamp\n");
}

static void test_m5_unit_mapping_and_queue(void) {
    std::string tmp = make_temp_dir("talos_m5_db");
    std::string db_path = tmp + "/gamecontrollerdb.txt";
    {
        FILE *fp = std::fopen(db_path.c_str(), "w");
        TEST_CHECK(fp != nullptr);
        std::fprintf(fp,
                     "03000000c82d00000106000000010000,Talos Test Controller,platform:Linux,"
                     "a:b0,b:b1,x:b2,y:b3,back:b6,start:b7,leftshoulder:b4,rightshoulder:b5,"
                     "dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
                     "leftx:a0,lefty:a1,rightx:a2,righty:a3,lefttrigger:a4,righttrigger:a5,\n");
        std::fclose(fp);
    }

    /* Part A: Default right-stick mode (M5_RSTICK_Z_RZ) and default gamepad name */
    m5_input_config_t default_cfg{};
    default_cfg.width = 480;
    default_cfg.height = 320;
    default_cfg.stick_deadzone = 0.08f;
    default_cfg.enable_sdl = 1;
    default_cfg.virtual_gamepad = 1;
    TEST_CHECK(m5_input_init(&default_cfg) == 0);
    TEST_CHECK(std::strcmp(m5_input_get_gamepad_name(1), "Generic Gamepad") == 0);
    {
        SDL_Event rsev{};
        rsev.type = SDL_CONTROLLERAXISMOTION;
        rsev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTX;
        rsev.caxis.value = -16384;
        SDL_PushEvent(&rsev);
        rsev.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTY;
        rsev.caxis.value = 16384;
        SDL_PushEvent(&rsev);
        int q = 0;
        m5_input_poll_sdl_events(&q);
        m2_input_event_t rev{};
        TEST_CHECK(m5_input_pop_event(&rev) == 1);
        TEST_CHECK(rev.type == M2_INPUT_MOTION && (rev.source & M5_SOURCE_JOYSTICK));
        TEST_CHECK(std::fabs(rev.axes[M5_AXIS_Z] - (-0.4565f)) < 0.02f);
        TEST_CHECK(std::fabs(rev.axes[M5_AXIS_RZ] - 0.4565f) < 0.02f);
        TEST_CHECK(m5_input_pop_event(&rev) == 0);
    }
    m5_input_shutdown();

    /* Part B: Custom gamepad name + M5_RSTICK_RX_RY mode */
    m5_input_config_t cfg{};
    cfg.width = 480;
    cfg.height = 320;
    cfg.stick_deadzone = 0.08f;
    cfg.controller_db_path = db_path.c_str();
    cfg.enable_sdl = 1;
    cfg.virtual_gamepad = 1;
    cfg.gamepad_name = "Microsoft X-Box 360 pad";
    cfg.right_stick_mode = M5_RSTICK_RX_RY;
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

    int mouse_down_ok = 0, mouse_move_ok = 0, finger_down_ok = 0, cancel_ok = 0,
        unexpected_touch = 0;
    while (m5_input_pop_event(&ev) == 1) {
        if (ev.type == M2_INPUT_MOTION && (ev.source & M5_SOURCE_TOUCHSCREEN)) {
            if (ev.action == M5_ACTION_DOWN && ev.pointer_ids[0] == 0 &&
                std::fabs(ev.x[0] - 120.0f) < 1e-2f && std::fabs(ev.y[0] - 80.0f) < 1e-2f) {
                mouse_down_ok = 1;
            } else if (ev.action == M5_ACTION_MOVE &&
                       std::fabs(ev.x[0] - 200.0f) < 1e-2f && std::fabs(ev.y[0] - 100.0f) < 1e-2f) {
                mouse_move_ok = 1;
            } else if (ev.action == (M5_ACTION_POINTER_DOWN | (1 << M5_ACTION_POINTER_INDEX_SHIFT)) &&
                       ev.pointer_count == 2 &&
                       ev.pointer_ids[0] == 0 && ev.pointer_ids[1] == 1 &&
                       std::fabs(ev.x[1] - 240.0f) < 1e-2f && std::fabs(ev.y[1] - 80.0f) < 1e-2f) {
                finger_down_ok = 1;
            } else if (ev.action == M5_ACTION_CANCEL && ev.pointer_count == 2 &&
                       ev.pointer_ids[0] == 0 && ev.pointer_ids[1] == 1) {
                cancel_ok = 1;
            } else {
                unexpected_touch++;
            }
        }
    }
    TEST_CHECK(mouse_down_ok == 1 && mouse_move_ok == 1 && finger_down_ok == 1 &&
               cancel_ok == 1 && unexpected_touch == 0);

    /* Focus loss cleared the mouse-down and touch table: a bare motion emits nothing. */
    sdlev = SDL_Event{};
    sdlev.type = SDL_MOUSEMOTION;
    sdlev.motion.x = 300;
    sdlev.motion.y = 150;
    SDL_PushEvent(&sdlev);
    m5_input_poll_sdl_events(&quit);
    TEST_CHECK(quit == 0);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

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

static void test_m5_multitouch_queue(void) {
    TEST_CHECK(M5_ACTION_MASK == 0xFF);
    TEST_CHECK(M5_ACTION_POINTER_INDEX_SHIFT == 8);
    TEST_CHECK(M5_ACTION_POINTER_INDEX_MASK == 0xFF00);
    TEST_CHECK(M5_PHYS_POINTER_ID_BASE == 0 && M5_PHYS_POINTER_ID_MAX == 31);
    TEST_CHECK(M5_VIRT_POINTER_ID_BASE == 64 && M5_VIRT_POINTER_ID_MAX == 79);
    TEST_CHECK(M5_PHYS_POINTER_ID_MAX < M5_VIRT_POINTER_ID_BASE);

    m5_input_config_t cfg{};
    cfg.width = 480;
    cfg.height = 320;
    cfg.stick_deadzone = 0.08f;
    cfg.enable_sdl = 0;
    cfg.virtual_gamepad = 1;
    TEST_CHECK(m5_input_init(&cfg) == 0);

    m2_input_event_t ev{};
    /* 8 simultaneous pointers: DOWN then POINTER_DOWN with growing packed index */
    for (int i = 0; i < M2_INPUT_MAX_POINTERS; i++) {
        m5_input_push_touch(M5_ACTION_DOWN, i, 100.0f + 10.0f * (float)i, 50.0f + 5.0f * (float)i);
        TEST_CHECK(m5_input_pop_event(&ev) == 1);
        TEST_CHECK(ev.type == M2_INPUT_MOTION);
        TEST_CHECK((ev.source & M5_SOURCE_TOUCHSCREEN) == M5_SOURCE_TOUCHSCREEN);
        TEST_CHECK(ev.pointer_count == i + 1);
        int32_t masked = ev.action & M5_ACTION_MASK;
        int32_t index = (ev.action & M5_ACTION_POINTER_INDEX_MASK) >> M5_ACTION_POINTER_INDEX_SHIFT;
        if (i == 0) {
            TEST_CHECK(ev.action == M5_ACTION_DOWN && masked == M5_ACTION_DOWN && index == 0);
        } else {
            TEST_CHECK(ev.action == (M5_ACTION_POINTER_DOWN | (i << M5_ACTION_POINTER_INDEX_SHIFT)));
            TEST_CHECK(masked == M5_ACTION_POINTER_DOWN && index == i);
        }
        for (int j = 0; j <= i; j++) {
            TEST_CHECK(ev.pointer_ids[j] == j);
            TEST_CHECK(std::fabs(ev.x[j] - (100.0f + 10.0f * (float)j)) < 1e-3f);
            TEST_CHECK(std::fabs(ev.y[j] - (50.0f + 5.0f * (float)j)) < 1e-3f);
        }
        TEST_CHECK(std::fabs(ev.axes[M5_AXIS_X] - 100.0f) < 1e-3f);
        TEST_CHECK(std::fabs(ev.axes[M5_AXIS_Y] - 50.0f) < 1e-3f);
        TEST_CHECK(ev.tool_type == 1);
    }

    /* MOVE updates one pointer in place and emits a full 8-pointer snapshot */
    m5_input_push_touch(M5_ACTION_MOVE, 3, 200.0f, 120.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == M5_ACTION_MOVE);
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS);
    for (int j = 0; j < M2_INPUT_MAX_POINTERS; j++) TEST_CHECK(ev.pointer_ids[j] == j);
    TEST_CHECK(std::fabs(ev.x[3] - 200.0f) < 1e-3f && std::fabs(ev.y[3] - 120.0f) < 1e-3f);
    TEST_CHECK(std::fabs(ev.x[0] - 100.0f) < 1e-3f && std::fabs(ev.y[0] - 50.0f) < 1e-3f);
    TEST_CHECK(std::fabs(ev.x[7] - 170.0f) < 1e-3f && std::fabs(ev.y[7] - 85.0f) < 1e-3f);
    TEST_CHECK(std::fabs(ev.axes[M5_AXIS_X] - 100.0f) < 1e-3f);
    TEST_CHECK(std::fabs(ev.axes[M5_AXIS_Y] - 50.0f) < 1e-3f);

    /* Mid-array lift: POINTER_UP with packed index 3, all 8 pointers still reported */
    m5_input_push_touch(M5_ACTION_UP, 3, 200.0f, 120.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == (M5_ACTION_POINTER_UP | (3 << M5_ACTION_POINTER_INDEX_SHIFT)));
    TEST_CHECK((ev.action & M5_ACTION_MASK) == M5_ACTION_POINTER_UP);
    TEST_CHECK(((ev.action & M5_ACTION_POINTER_INDEX_MASK) >> M5_ACTION_POINTER_INDEX_SHIFT) == 3);
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS);
    TEST_CHECK(ev.pointer_ids[3] == 3);
    TEST_CHECK(std::fabs(ev.x[3] - 200.0f) < 1e-3f);

    /* Remaining 7 pointers keep order, ids and positions after compaction */
    m5_input_push_touch(M5_ACTION_MOVE, 5, 151.0f, 76.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == M5_ACTION_MOVE);
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS - 1);
    const int32_t expect_ids[7] = {0, 1, 2, 4, 5, 6, 7};
    for (int j = 0; j < 7; j++) {
        TEST_CHECK(ev.pointer_ids[j] == expect_ids[j]);
        float ex = (expect_ids[j] == 5) ? 151.0f : (100.0f + 10.0f * (float)expect_ids[j]);
        float ey = (expect_ids[j] == 5) ? 76.0f : (50.0f + 5.0f * (float)expect_ids[j]);
        TEST_CHECK(std::fabs(ev.x[j] - ex) < 1e-3f);
        TEST_CHECK(std::fabs(ev.y[j] - ey) < 1e-3f);
    }

    /* 9th pointer is dropped without corrupting the active pointers */
    m5_input_push_touch(M5_ACTION_DOWN, 8, 180.0f, 90.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == (M5_ACTION_POINTER_DOWN | (7 << M5_ACTION_POINTER_INDEX_SHIFT)));
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS);
    TEST_CHECK(ev.pointer_ids[7] == 8);
    m5_input_push_touch(M5_ACTION_DOWN, 9, 190.0f, 95.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);
    m5_input_push_touch(M5_ACTION_MOVE, 0, 101.0f, 51.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS);
    TEST_CHECK(ev.pointer_ids[0] == 0 && ev.pointer_ids[7] == 8);
    TEST_CHECK(std::fabs(ev.x[0] - 101.0f) < 1e-3f);

    /* Pointer 0 lifted mid-array -> packed index 0, then CANCEL releases all */
    m5_input_push_touch(M5_ACTION_UP, 0, 101.0f, 51.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == M5_ACTION_POINTER_UP); /* index 0 packs to 0 */
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS);
    TEST_CHECK(ev.pointer_ids[0] == 0);

    m5_input_push_touch(M5_ACTION_CANCEL, 0, 0.0f, 0.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == M5_ACTION_CANCEL);
    TEST_CHECK(ev.pointer_count == M2_INPUT_MAX_POINTERS - 1);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Last pointer: plain UP then unknown-id pushes are ignored */
    m5_input_push_touch(M5_ACTION_DOWN, 0, 10.0f, 20.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == M5_ACTION_DOWN && ev.pointer_count == 1);
    m5_input_push_touch(M5_ACTION_UP, 0, 10.0f, 20.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == M5_ACTION_UP && ev.pointer_count == 1 && ev.pointer_ids[0] == 0);
    m5_input_push_touch(M5_ACTION_UP, 0, 10.0f, 20.0f);
    m5_input_push_touch(M5_ACTION_MOVE, 5, 10.0f, 20.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 0);

    /* Virtual pointer ids 64..79 are disjoint from physical 0..31 and share the table */
    const int32_t phys[4] = {
        M5_PHYS_POINTER_ID_BASE + 0, M5_PHYS_POINTER_ID_BASE + 1,
        M5_PHYS_POINTER_ID_BASE + 2, M5_PHYS_POINTER_ID_BASE + 3
    };
    const int32_t virt[4] = {
        M5_VIRT_POINTER_ID_BASE + 0, M5_VIRT_POINTER_ID_BASE + 1,
        M5_VIRT_POINTER_ID_BASE + 14, M5_VIRT_POINTER_ID_MAX
    };
    for (int i = 0; i < 4; i++) {
        m5_input_push_touch(M5_ACTION_DOWN, phys[i], 10.0f * (float)(i + 1), 20.0f);
        TEST_CHECK(m5_input_pop_event(&ev) == 1);
        TEST_CHECK(ev.pointer_count == i + 1);
    }
    m5_input_push_touch(M5_ACTION_DOWN, virt[0], 50.0f, 60.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == (M5_ACTION_POINTER_DOWN | (4 << M5_ACTION_POINTER_INDEX_SHIFT)));
    TEST_CHECK(ev.pointer_count == 5 && ev.pointer_ids[4] == virt[0]);
    for (int i = 1; i < 4; i++) {
        m5_input_push_touch(M5_ACTION_DOWN, virt[i], 50.0f, 60.0f);
        TEST_CHECK(m5_input_pop_event(&ev) == 1);
        TEST_CHECK(ev.pointer_count == 5 + i);
        TEST_CHECK(ev.pointer_ids[4 + i] == virt[i]);
    }
    for (int i = 0; i < 8; i++) {
        int is_phys = ev.pointer_ids[i] >= M5_PHYS_POINTER_ID_BASE &&
                      ev.pointer_ids[i] <= M5_PHYS_POINTER_ID_MAX;
        int is_virt = ev.pointer_ids[i] >= M5_VIRT_POINTER_ID_BASE &&
                      ev.pointer_ids[i] <= M5_VIRT_POINTER_ID_MAX;
        TEST_CHECK(is_phys != is_virt);
    }
    /* Lifting a virtual pointer mid-array packs its table index */
    m5_input_push_touch(M5_ACTION_UP, virt[0], 50.0f, 60.0f);
    TEST_CHECK(m5_input_pop_event(&ev) == 1);
    TEST_CHECK(ev.action == (M5_ACTION_POINTER_UP | (4 << M5_ACTION_POINTER_INDEX_SHIFT)));
    m5_input_push_touch(M5_ACTION_CANCEL, 0, 0.0f, 0.0f);
    drain_events();

    m5_input_shutdown();
    TEST_CHECK(m5_input_is_initialized() == 0);
    std::printf("[PASS] test_m5_multitouch_queue\n");
}

static void test_m5_multitouch_ndk_getters(void) {
    typedef size_t   (*ptr_count_fn)(const void *);
    typedef int32_t  (*ptr_id_fn)(const void *, size_t);
    typedef uint32_t (*ptr_float_fn)(const void *, size_t); /* softfp float bits in r0 */

    auto f_count = (ptr_count_fn)talos_lookup_dynlib("AMotionEvent_getPointerCount");
    auto f_id    = (ptr_id_fn)talos_lookup_dynlib("AMotionEvent_getPointerId");
    auto f_x     = (ptr_float_fn)talos_lookup_dynlib("AMotionEvent_getX");
    auto f_y     = (ptr_float_fn)talos_lookup_dynlib("AMotionEvent_getY");
    TEST_CHECK(f_count && f_id && f_x && f_y);

    m2_input_event_t ev{};
    ev.type = M2_INPUT_MOTION;
    ev.source = M5_SOURCE_TOUCHSCREEN;
    ev.pointer_count = M2_INPUT_MAX_POINTERS;
    for (int i = 0; i < M2_INPUT_MAX_POINTERS; i++) {
        ev.pointer_ids[i] = 100 + i;
        ev.x[i] = 10.0f * (float)(i + 1);
        ev.y[i] = 20.0f * (float)(i + 1);
    }
    TEST_CHECK(f_count(&ev) == 8u);
    TEST_CHECK(f_id(&ev, 6) == 106);
    TEST_CHECK(f_id(&ev, 7) == 107);
    TEST_CHECK(std::fabs(float_from_bits(f_x(&ev, 7)) - 80.0f) < 1e-5f);
    TEST_CHECK(std::fabs(float_from_bits(f_y(&ev, 7)) - 160.0f) < 1e-5f);
    TEST_CHECK(f_id(&ev, M2_INPUT_MAX_POINTERS) == 0);
    TEST_CHECK(float_from_bits(f_x(&ev, M2_INPUT_MAX_POINTERS)) == 0.0f);
    TEST_CHECK(float_from_bits(f_y(&ev, M2_INPUT_MAX_POINTERS)) == 0.0f);

    /* Oversized pointer_count clamps to M2_INPUT_MAX_POINTERS; 0 behaves as 1 */
    ev.pointer_count = 12;
    TEST_CHECK(f_count(&ev) == (size_t)M2_INPUT_MAX_POINTERS);
    ev.pointer_count = 0;
    TEST_CHECK(f_count(&ev) == 1u);
    std::printf("[PASS] test_m5_multitouch_ndk_getters\n");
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
    icfg.gamepad_name = "Microsoft X-Box 360 pad";
    TEST_CHECK(m5_input_init(&icfg) == 0);
    TEST_CHECK(m5_input_is_gamepad_present() == 0);

    m2_config_t cfg{};
    cfg.package_name = "com.example.testapp";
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

    /* 8-pointer MotionEvent: full arrays, packed-action hooks, obtain() copies all slots */
    m2_input_event_t mev8{};
    mev8.type = M2_INPUT_MOTION;
    mev8.device_id = 0;
    mev8.source = M5_SOURCE_TOUCHSCREEN;
    mev8.action = M5_ACTION_POINTER_UP | (3 << M5_ACTION_POINTER_INDEX_SHIFT);
    mev8.pointer_count = M2_INPUT_MAX_POINTERS;
    for (int i = 0; i < M2_INPUT_MAX_POINTERS; i++) {
        mev8.pointer_ids[i] = 40 + i;
        mev8.x[i] = 100.0f + 10.0f * (float)i;
        mev8.y[i] = 200.0f + 5.0f * (float)i;
    }
    mev8.tool_type = 1;
    auto jmev8_sp = m2_create_input_event_obj(cpp_env, mev8);
    jobject jmev8 = (jobject)jmev8_sp.get();
    TEST_CHECK(jmev8 != nullptr);
    jmethodID m_pcount = jenv->GetMethodID(me_cls, "getPointerCount", "()I");
    jmethodID m_pid = jenv->GetMethodID(me_cls, "getPointerId", "(I)I");
    jmethodID m_px = jenv->GetMethodID(me_cls, "getX", "(I)F");
    jmethodID m_py = jenv->GetMethodID(me_cls, "getY", "(I)F");
    jmethodID m_am = jenv->GetMethodID(me_cls, "getActionMasked", "()I");
    jmethodID m_ai = jenv->GetMethodID(me_cls, "getActionIndex", "()I");
    jmethodID m_act = jenv->GetMethodID(me_cls, "getAction", "()I");
    TEST_CHECK(m_pcount && m_pid && m_px && m_py && m_am && m_ai && m_act);

    TEST_CHECK(jenv->CallIntMethod(jmev8, m_pcount) == M2_INPUT_MAX_POINTERS);
    TEST_CHECK(jenv->CallIntMethod(jmev8, m_pid, 7) == 47);
    jvalue p7[1]{};
    p7[0].i = 7;
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jmev8, m_px, p7) - 170.0f) < 1e-3f);
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jmev8, m_py, p7) - 235.0f) < 1e-3f);
    TEST_CHECK(jenv->CallIntMethod(jmev8, m_act) ==
               (M5_ACTION_POINTER_UP | (3 << M5_ACTION_POINTER_INDEX_SHIFT)));
    TEST_CHECK(jenv->CallIntMethod(jmev8, m_am) == M5_ACTION_POINTER_UP);
    TEST_CHECK(jenv->CallIntMethod(jmev8, m_ai) == 3);

    /* Plain action: masked equals action and index is 0 */
    m2_input_event_t mev_plain = mev8;
    mev_plain.action = M5_ACTION_MOVE;
    auto jmev_plain_sp = m2_create_input_event_obj(cpp_env, mev_plain);
    jobject jmev_plain = (jobject)jmev_plain_sp.get();
    TEST_CHECK(jmev_plain != nullptr);
    TEST_CHECK(jenv->CallIntMethod(jmev_plain, m_am) == M5_ACTION_MOVE);
    TEST_CHECK(jenv->CallIntMethod(jmev_plain, m_ai) == 0);

    /* obtain() copies all 8 pointer slots and the packed action */
    jobject jclone8 = jenv->CallStaticObjectMethod(me_cls, m_obtain, jmev8);
    TEST_CHECK(jclone8 != nullptr && jclone8 != jmev8);
    TEST_CHECK(jenv->CallIntMethod(jclone8, m_pcount) == M2_INPUT_MAX_POINTERS);
    TEST_CHECK(jenv->CallIntMethod(jclone8, m_pid, 7) == 47);
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jclone8, m_px, p7) - 170.0f) < 1e-3f);
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, jclone8, m_py, p7) - 235.0f) < 1e-3f);
    TEST_CHECK(jenv->CallIntMethod(jclone8, m_am) == M5_ACTION_POINTER_UP);
    TEST_CHECK(jenv->CallIntMethod(jclone8, m_ai) == 3);
    jenv->CallVoidMethod(jclone8, m_recycle);

    jni_m2_shutdown();
    m5_input_shutdown();
    rm_rf_dir(data_dir.c_str());
    std::printf("[PASS] test_m5_jni_input_device_and_events\n");
}

/* ---------------- Task 6: Java SensorManager / SensorEventListener bridge ---------------- */

struct TestSensorListener : jnivm::Extends<jnivm::Object> {
    int changed_calls = 0;
    int accuracy_calls = 0;
    int last_type = 0;
    int last_accuracy = 0;
    jlong last_timestamp = 0;
    jint values_len = 0;
    jfloat values[8] = {};
    std::vector<std::pair<int, jlong>> history;
    std::shared_ptr<JavaSensorEvent> last_event;
    JNIEnv *call_env = nullptr;
    jobject manager_obj = nullptr;
    jmethodID unregister_mid = nullptr;
    jobject self_obj = nullptr;
    bool unregister_on_changed = false;

    void onSensorChanged(std::shared_ptr<JavaSensorEvent> event) {
        changed_calls++;
        if (!event) return;
        last_event = event;
        last_type = event->sensor ? event->sensor->type : 0;
        last_accuracy = event->accuracy;
        last_timestamp = event->timestamp;
        values_len = 0;
        if (event->values) {
            values_len = event->values->getSize();
            const jfloat *v = event->values->getArray();
            for (jsize i = 0; v && i < values_len && i < 8; i++) {
                values[i] = v[i];
            }
        }
        history.emplace_back(last_type, last_timestamp);
        if (unregister_on_changed && call_env && manager_obj && unregister_mid) {
            unregister_on_changed = false;
            call_env->CallVoidMethod(manager_obj, unregister_mid, self_obj);
        }
    }
    void onAccuracyChanged(std::shared_ptr<JavaSensor> sensor, jint accuracy) {
        accuracy_calls++;
        (void)sensor;
        (void)accuracy;
    }
};

static int g_m5_sensor_polls[4];
static int g_m5_sensor_poll_total = 0;

static int test_m5_jni_poll_sensor_sample(int sensor_type, float out_xyz[3],
                                          int64_t *out_timestamp_ns) {
    if (!out_xyz || !out_timestamp_ns) return 0;
    g_m5_sensor_poll_total++;
    switch (sensor_type) {
    case M2_SENSOR_ACCELEROMETER:
        g_m5_sensor_polls[0]++;
        out_xyz[0] = 0.25f;
        out_xyz[1] = -0.5f;
        out_xyz[2] = 9.75f;
        *out_timestamp_ns = 123456789LL;
        return 1;
    case M2_SENSOR_GYROSCOPE:
        g_m5_sensor_polls[1]++;
        out_xyz[0] = 0.125f;
        out_xyz[1] = 0.0f;
        out_xyz[2] = -0.25f;
        *out_timestamp_ns = 223456789LL;
        return 1;
    case M2_SENSOR_GRAVITY:
        g_m5_sensor_polls[2]++;
        out_xyz[0] = 0.0f;
        out_xyz[1] = -9.8f;
        out_xyz[2] = 0.1f;
        *out_timestamp_ns = 323456789LL;
        return 1;
    default:
        g_m5_sensor_polls[3]++;
        return 0;
    }
}

static bool jstr_equals(JNIEnv *jenv, jobject obj, const char *expected) {
    if (!jenv || !obj || !expected) return false;
    const char *chars = jenv->GetStringUTFChars((jstring)obj, nullptr);
    if (!chars) return false;
    bool eq = std::strcmp(chars, expected) == 0;
    jenv->ReleaseStringUTFChars((jstring)obj, chars);
    return eq;
}

static void hook_test_sensor_listener(jnivm::ENV *env) {
    auto cl = env->GetClass<TestSensorListener>("test/SensorEventListenerImpl");
    cl->Hook(env, "onSensorChanged", &TestSensorListener::onSensorChanged);
    cl->Hook(env, "onAccuracyChanged", &TestSensorListener::onAccuracyChanged);
}

static void test_m5_jni_sensor_manager(void) {
    std::string data_dir = make_temp_dir("sg_m5_sensor_jni");
    m2_config_t cfg{};
    cfg.package_name = "com.example.testapp";
    cfg.data_dir = data_dir.c_str();
    cfg.poll_sensor_sample = test_m5_jni_poll_sensor_sample;
    TEST_CHECK(jni_m2_init(&cfg) == 0);

    jnivm::ENV *cpp_env = m2_get_cpp_env();
    TEST_CHECK(cpp_env != nullptr);
    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);
    auto act_sp = m2_get_activity_obj();
    jobject act = (jobject)act_sp.get();
    TEST_CHECK(act != nullptr);

    /* PackageManager.hasSystemFeature advertises accelerometer + gyroscope. */
    jclass pm_cls = jenv->FindClass("android/content/pm/PackageManager");
    TEST_CHECK(pm_cls != nullptr);
    jclass ctx_cls = jenv->FindClass("android/content/Context");
    TEST_CHECK(ctx_cls != nullptr);
    jmethodID m_get_pm = jenv->GetMethodID(ctx_cls, "getPackageManager",
                                           "()Landroid/content/pm/PackageManager;");
    TEST_CHECK(m_get_pm != nullptr);
    jobject pm = jenv->CallObjectMethod(act, m_get_pm);
    TEST_CHECK(pm != nullptr);
    jmethodID m_has_feat = jenv->GetMethodID(pm_cls, "hasSystemFeature",
                                             "(Ljava/lang/String;)Z");
    TEST_CHECK(m_has_feat != nullptr);
    TEST_CHECK(jenv->CallBooleanMethod(pm, m_has_feat,
        jenv->NewStringUTF("android.hardware.sensor.accelerometer")) == JNI_TRUE);
    TEST_CHECK(jenv->CallBooleanMethod(pm, m_has_feat,
        jenv->NewStringUTF("android.hardware.sensor.gyroscope")) == JNI_TRUE);
    TEST_CHECK(jenv->CallBooleanMethod(pm, m_has_feat,
        jenv->NewStringUTF("android.hardware.sensor.barometer")) == JNI_FALSE);

    /* Context.SENSOR_SERVICE + getSystemService("sensor"). */
    jfieldID f_sensor_svc = jenv->GetStaticFieldID(ctx_cls, "SENSOR_SERVICE",
                                                   "Ljava/lang/String;");
    TEST_CHECK(f_sensor_svc != nullptr);
    jobject j_svc_name = jenv->GetStaticObjectField(ctx_cls, f_sensor_svc);
    TEST_CHECK(jstr_equals(jenv, j_svc_name, "sensor"));
    jmethodID m_get_svc = jenv->GetMethodID(ctx_cls, "getSystemService",
                                            "(Ljava/lang/String;)Ljava/lang/Object;");
    TEST_CHECK(m_get_svc != nullptr);
    jobject sm_obj = jenv->CallObjectMethod(act, m_get_svc, j_svc_name);
    TEST_CHECK(sm_obj != nullptr);

    /* SensorManager delay constants. */
    jclass sm_cls = jenv->FindClass("android/hardware/SensorManager");
    TEST_CHECK(sm_cls != nullptr);
    struct { const char *name; jint expected; } delay_fields[] = {
        {"SENSOR_DELAY_FASTEST", 0},
        {"SENSOR_DELAY_GAME", 1},
        {"SENSOR_DELAY_UI", 2},
        {"SENSOR_DELAY_NORMAL", 3},
    };
    for (const auto &df : delay_fields) {
        jfieldID fid = jenv->GetStaticFieldID(sm_cls, df.name, "I");
        TEST_CHECK(fid != nullptr);
        TEST_CHECK(jenv->GetStaticIntField(sm_cls, fid) == df.expected);
    }

    /* getDefaultSensor + metadata. */
    jmethodID m_get_default = jenv->GetMethodID(sm_cls, "getDefaultSensor",
                                                "(I)Landroid/hardware/Sensor;");
    TEST_CHECK(m_get_default != nullptr);
    jobject accel = jenv->CallObjectMethod(sm_obj, m_get_default,
                                           (jint)M2_SENSOR_ACCELEROMETER);
    TEST_CHECK(accel != nullptr);
    TEST_CHECK(jenv->CallObjectMethod(sm_obj, m_get_default, (jint)2) == nullptr);
    jmethodID m_get_default_wake = jenv->GetMethodID(sm_cls, "getDefaultSensor",
                                                     "(IZ)Landroid/hardware/Sensor;");
    TEST_CHECK(m_get_default_wake != nullptr);
    jobject accel_nonwake = jenv->CallObjectMethod(sm_obj, m_get_default_wake,
        (jint)M2_SENSOR_ACCELEROMETER, JNI_FALSE);
    TEST_CHECK(accel_nonwake != nullptr);
    TEST_CHECK(jenv->CallObjectMethod(sm_obj, m_get_default_wake,
        (jint)M2_SENSOR_ACCELEROMETER, JNI_TRUE) == nullptr);

    jclass sensor_cls = jenv->FindClass("android/hardware/Sensor");
    TEST_CHECK(sensor_cls != nullptr);
    jmethodID m_s_type = jenv->GetMethodID(sensor_cls, "getType", "()I");
    jmethodID m_s_handle = jenv->GetMethodID(sensor_cls, "getHandle", "()I");
    jmethodID m_s_name = jenv->GetMethodID(sensor_cls, "getName", "()Ljava/lang/String;");
    jmethodID m_s_vendor = jenv->GetMethodID(sensor_cls, "getVendor", "()Ljava/lang/String;");
    jmethodID m_s_stype = jenv->GetMethodID(sensor_cls, "getStringType", "()Ljava/lang/String;");
    jmethodID m_s_mindelay = jenv->GetMethodID(sensor_cls, "getMinDelay", "()I");
    jmethodID m_s_fifomax = jenv->GetMethodID(sensor_cls, "getFifoMaxEventCount", "()I");
    jmethodID m_s_fifores = jenv->GetMethodID(sensor_cls, "getFifoReservedEventCount", "()I");
    jmethodID m_s_report = jenv->GetMethodID(sensor_cls, "getReportingMode", "()I");
    jmethodID m_s_wakeup = jenv->GetMethodID(sensor_cls, "isWakeUpSensor", "()Z");
    jmethodID m_s_res = jenv->GetMethodID(sensor_cls, "getResolution", "()F");
    TEST_CHECK(m_s_type && m_s_handle && m_s_name && m_s_vendor && m_s_stype &&
               m_s_mindelay && m_s_fifomax && m_s_fifores && m_s_report &&
               m_s_wakeup && m_s_res);
    TEST_CHECK(jenv->CallIntMethod(accel, m_s_type) == M2_SENSOR_ACCELEROMETER);
    TEST_CHECK(jenv->CallIntMethod(accel, m_s_handle) == M2_SENSOR_ACCELEROMETER);
    TEST_CHECK(jstr_equals(jenv, jenv->CallObjectMethod(accel, m_s_name), "Accelerometer"));
    TEST_CHECK(jstr_equals(jenv, jenv->CallObjectMethod(accel, m_s_vendor), "Talos"));
    TEST_CHECK(jstr_equals(jenv, jenv->CallObjectMethod(accel, m_s_stype),
                           "android.sensor.accelerometer"));
    TEST_CHECK(jenv->CallIntMethod(accel, m_s_mindelay) == 10000);
    TEST_CHECK(jenv->CallIntMethod(accel, m_s_fifomax) == 64);
    TEST_CHECK(jenv->CallIntMethod(accel, m_s_fifores) == 0);
    TEST_CHECK(jenv->CallIntMethod(accel, m_s_report) == 0);
    TEST_CHECK(jenv->CallBooleanMethod(accel, m_s_wakeup) == JNI_FALSE);
    jvalue no_args[1]{};
    TEST_CHECK(std::fabs(read_softfp_float_a(jenv, accel, m_s_res, no_args) - 0.01f) < 1e-6f);

    /* getSensorList(TYPE_ALL) and single-type list. */
    jmethodID m_get_list = jenv->GetMethodID(sm_cls, "getSensorList",
                                             "(I)Ljava/util/List;");
    TEST_CHECK(m_get_list != nullptr);
    jclass lst_cls = jenv->FindClass("java/util/List");
    TEST_CHECK(lst_cls != nullptr);
    jmethodID m_list_size = jenv->GetMethodID(lst_cls, "size", "()I");
    jmethodID m_list_get = jenv->GetMethodID(lst_cls, "get", "(I)Ljava/lang/Object;");
    TEST_CHECK(m_list_size != nullptr && m_list_get != nullptr);
    jobject all_list = jenv->CallObjectMethod(sm_obj, m_get_list, (jint)-1);
    TEST_CHECK(all_list != nullptr);
    TEST_CHECK(jenv->CallIntMethod(all_list, m_list_size) == 3);
    jobject gyro_list = jenv->CallObjectMethod(sm_obj, m_get_list,
                                               (jint)M2_SENSOR_GYROSCOPE);
    TEST_CHECK(gyro_list != nullptr);
    TEST_CHECK(jenv->CallIntMethod(gyro_list, m_list_size) == 1);
    jobject list_gyro = jenv->CallObjectMethod(gyro_list, m_list_get, (jint)0);
    TEST_CHECK(list_gyro != nullptr);
    TEST_CHECK(jenv->CallIntMethod(list_gyro, m_s_type) == M2_SENSOR_GYROSCOPE);

    /* Hook a test SensorEventListener implementation. */
    hook_test_sensor_listener(cpp_env);
    auto listener = make_jobj<TestSensorListener>(cpp_env, "test/SensorEventListenerImpl");
    jobject jlistener = (jobject)static_cast<jnivm::Object *>(listener.get());

    jmethodID m_reg = jenv->GetMethodID(sm_cls, "registerListener",
        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;I)Z");
    jmethodID m_unreg = jenv->GetMethodID(sm_cls, "unregisterListener",
        "(Landroid/hardware/SensorEventListener;)V");
    jmethodID m_unreg_sensor = jenv->GetMethodID(sm_cls, "unregisterListener",
        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;)V");
    TEST_CHECK(m_reg != nullptr && m_unreg != nullptr && m_unreg_sensor != nullptr);

    /* Reject null listener / null sensor. */
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, (jobject)nullptr, accel,
                                       (jint)10000) == JNI_FALSE);
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, (jobject)nullptr,
                                       (jint)10000) == JNI_FALSE);

    /* Register accelerometer + gyroscope; duplicate accel registration dedupes. */
    jobject gyro = jenv->CallObjectMethod(sm_obj, m_get_default,
                                          (jint)M2_SENSOR_GYROSCOPE);
    TEST_CHECK(gyro != nullptr);
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, accel,
                                       (jint)10000) == JNI_TRUE);
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, gyro,
                                       (jint)1000) == JNI_TRUE);
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, accel,
                                       (jint)20000) == JNI_TRUE);

    /* One dispatch polls each registered type once and delivers onSensorChanged. */
    g_m5_sensor_poll_total = 0;
    std::memset(g_m5_sensor_polls, 0, sizeof(g_m5_sensor_polls));
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(g_m5_sensor_poll_total == 2);
    TEST_CHECK(g_m5_sensor_polls[0] == 1);
    TEST_CHECK(g_m5_sensor_polls[1] == 1);
    TEST_CHECK(g_m5_sensor_polls[3] == 0);
    TEST_CHECK(listener->changed_calls == 2);
    TEST_CHECK(listener->accuracy_calls == 0);
    TEST_CHECK(listener->history.size() == 2);
    if (listener->history.size() == 2) {
        TEST_CHECK(listener->history[0].first == M2_SENSOR_ACCELEROMETER);
        TEST_CHECK(listener->history[0].second == 123456789LL);
        TEST_CHECK(listener->history[1].first == M2_SENSOR_GYROSCOPE);
        TEST_CHECK(listener->history[1].second == 223456789LL);
    }
    TEST_CHECK(listener->last_type == M2_SENSOR_GYROSCOPE);
    TEST_CHECK(listener->last_accuracy == 3);
    TEST_CHECK(listener->last_timestamp == 223456789LL);
    TEST_CHECK(listener->values_len == 3);
    TEST_CHECK(std::fabs(listener->values[0] - 0.125f) < 1e-5f);
    TEST_CHECK(std::fabs(listener->values[1]) < 1e-5f);
    TEST_CHECK(std::fabs(listener->values[2] - (-0.25f)) < 1e-5f);

    /* JNI field access on the delivered SensorEvent. */
    jobject jevent = (jobject)static_cast<jnivm::Object *>(listener->last_event.get());
    TEST_CHECK(jevent != nullptr);
    jclass ev_cls = jenv->FindClass("android/hardware/SensorEvent");
    TEST_CHECK(ev_cls != nullptr);
    jfieldID f_ts = jenv->GetFieldID(ev_cls, "timestamp", "J");
    jfieldID f_acc = jenv->GetFieldID(ev_cls, "accuracy", "I");
    jfieldID f_sensor = jenv->GetFieldID(ev_cls, "sensor", "Landroid/hardware/Sensor;");
    jfieldID f_values = jenv->GetFieldID(ev_cls, "values", "[F");
    TEST_CHECK(f_ts && f_acc && f_sensor && f_values);
    TEST_CHECK(jenv->GetLongField(jevent, f_ts) == 223456789LL);
    TEST_CHECK(jenv->GetIntField(jevent, f_acc) == 3);
    jobject jev_sensor = jenv->GetObjectField(jevent, f_sensor);
    TEST_CHECK(jev_sensor != nullptr);
    TEST_CHECK(jenv->CallIntMethod(jev_sensor, m_s_type) == M2_SENSOR_GYROSCOPE);
    jfloatArray jvals = (jfloatArray)jenv->GetObjectField(jevent, f_values);
    TEST_CHECK(jvals != nullptr);
    TEST_CHECK(jenv->GetArrayLength(jvals) == 3);
    jfloat copied[3] = {0.0f, 0.0f, 0.0f};
    jenv->GetFloatArrayRegion(jvals, 0, 3, copied);
    TEST_CHECK(std::fabs(copied[0] - 0.125f) < 1e-5f);
    TEST_CHECK(std::fabs(copied[1]) < 1e-5f);
    TEST_CHECK(std::fabs(copied[2] - (-0.25f)) < 1e-5f);

    /* unregisterListener(listener) stops delivery and polling. */
    jenv->CallVoidMethod(sm_obj, m_unreg, jlistener);
    int total_before = g_m5_sensor_poll_total;
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(listener->changed_calls == 2);
    TEST_CHECK(g_m5_sensor_poll_total == total_before);

    /* unregisterListener(listener, sensor) stops delivery for that sensor only. */
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, accel,
                                       (jint)10000) == JNI_TRUE);
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(listener->changed_calls == 3);
    TEST_CHECK(listener->last_type == M2_SENSOR_ACCELEROMETER);
    /* The delivered SensorEvent reuses the registered Sensor instance. */
    jobject jev_acc = (jobject)static_cast<jnivm::Object *>(listener->last_event.get());
    TEST_CHECK(jev_acc != nullptr && jenv->GetObjectField(jev_acc, f_sensor) == accel);
    jenv->CallVoidMethod(sm_obj, m_unreg_sensor, jlistener, accel);
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(listener->changed_calls == 3);

    /* Registering a previously obtained sensor fails once the provider is gone. */
    m2_runtime_state().poll_sensor_sample = nullptr;
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, accel,
                                       (jint)10000) == JNI_FALSE);
    m2_runtime_state().poll_sensor_sample = test_m5_jni_poll_sensor_sample;

    /* A listener that unregisters itself inside onSensorChanged receives no
     * further callbacks and triggers no more polling in the same dispatch pass. */
    auto one_shot = make_jobj<TestSensorListener>(cpp_env, "test/SensorEventListenerImpl");
    one_shot->self_obj = (jobject)static_cast<jnivm::Object *>(one_shot.get());
    one_shot->call_env = jenv;
    one_shot->manager_obj = sm_obj;
    one_shot->unregister_mid = m_unreg;
    one_shot->unregister_on_changed = true;
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, one_shot->self_obj, accel,
                                       (jint)10000) == JNI_TRUE);
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, one_shot->self_obj, gyro,
                                       (jint)1000) == JNI_TRUE);
    int total_before_one_shot = g_m5_sensor_poll_total;
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(one_shot->changed_calls == 1);
    TEST_CHECK(one_shot->last_type == M2_SENSOR_ACCELEROMETER);
    TEST_CHECK(g_m5_sensor_poll_total == total_before_one_shot + 1);
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(one_shot->changed_calls == 1);
    TEST_CHECK(g_m5_sensor_poll_total == total_before_one_shot + 1);

    /* m2_runtime_reset_state clears registered listeners. */
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, accel,
                                       (jint)10000) == JNI_TRUE);
    TEST_CHECK(jenv->CallBooleanMethod(sm_obj, m_reg, jlistener, gyro,
                                       (jint)1000) == JNI_TRUE);
    m2_runtime_reset_state();
    m2_runtime_state().poll_sensor_sample = test_m5_jni_poll_sensor_sample;
    g_m5_sensor_poll_total = 0;
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(listener->changed_calls == 3);
    TEST_CHECK(g_m5_sensor_poll_total == 0);

    jni_m2_shutdown();

    /* Without a sensor provider: manager exists but exposes no sensors. */
    m2_config_t cfg2{};
    cfg2.package_name = "com.example.testapp";
    cfg2.data_dir = data_dir.c_str();
    TEST_CHECK(jni_m2_init(&cfg2) == 0);
    cpp_env = m2_get_cpp_env();
    TEST_CHECK(cpp_env != nullptr);
    jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    auto act2_sp = m2_get_activity_obj();
    jobject act2 = (jobject)act2_sp.get();
    TEST_CHECK(act2 != nullptr);
    ctx_cls = jenv->FindClass("android/content/Context");
    TEST_CHECK(ctx_cls != nullptr);
    m_get_svc = jenv->GetMethodID(ctx_cls, "getSystemService",
                                  "(Ljava/lang/String;)Ljava/lang/Object;");
    jobject sm2 = jenv->CallObjectMethod(act2, m_get_svc, jenv->NewStringUTF("sensor"));
    TEST_CHECK(sm2 != nullptr);
    sm_cls = jenv->FindClass("android/hardware/SensorManager");
    TEST_CHECK(sm_cls != nullptr);
    m_get_default = jenv->GetMethodID(sm_cls, "getDefaultSensor",
                                      "(I)Landroid/hardware/Sensor;");
    TEST_CHECK(m_get_default != nullptr);
    TEST_CHECK(jenv->CallObjectMethod(sm2, m_get_default,
                                      (jint)M2_SENSOR_ACCELEROMETER) == nullptr);
    m_get_list = jenv->GetMethodID(sm_cls, "getSensorList", "(I)Ljava/util/List;");
    TEST_CHECK(m_get_list != nullptr);
    jobject empty_list = jenv->CallObjectMethod(sm2, m_get_list, (jint)-1);
    TEST_CHECK(empty_list != nullptr);
    lst_cls = jenv->FindClass("java/util/List");
    TEST_CHECK(lst_cls != nullptr);
    m_list_size = jenv->GetMethodID(lst_cls, "size", "()I");
    TEST_CHECK(m_list_size != nullptr);
    TEST_CHECK(jenv->CallIntMethod(empty_list, m_list_size) == 0);
    hook_test_sensor_listener(cpp_env);
    auto listener2 = make_jobj<TestSensorListener>(cpp_env, "test/SensorEventListenerImpl");
    m_reg = jenv->GetMethodID(sm_cls, "registerListener",
        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;I)Z");
    TEST_CHECK(m_reg != nullptr);
    TEST_CHECK(jenv->CallBooleanMethod(sm2, m_reg,
        (jobject)static_cast<jnivm::Object *>(listener2.get()), (jobject)nullptr,
        (jint)10000) == JNI_FALSE);
    m2_dispatch_sensor_samples(cpp_env);
    TEST_CHECK(listener2->changed_calls == 0);

    jni_m2_shutdown();
    rm_rf_dir(data_dir.c_str());
    std::printf("[PASS] test_m5_jni_sensor_manager\n");
}

int main(void) {
    test_m5_unit_mapping_and_queue();
    test_m5_multitouch_queue();
    test_m5_multitouch_ndk_getters();
    test_m5_jni_input_device_and_events();
    test_m5_jni_sensor_manager();
    test_m5_button_and_hotkey_parse();
    test_m5_control_layers_and_stuck_cleanup();
    test_m5_control_button_bindings();
    test_m5_control_sticks();
    test_m5_control_cursor();
    test_m5_control_sensors();
    test_m5_control_tick_clamp();
    std::printf("ALL TALOS INPUT TESTS PASSED\n");
    return 0;
}
