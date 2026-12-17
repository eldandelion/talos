#include "loader/talos_input_config.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INPUT_TOKEN_MAX 8
#define INPUT_VALUE_BUF 256

typedef enum {
    SEC_NONE = 0,
    SEC_UNKNOWN_INPUT,
    SEC_BASE,
    SEC_LAYER,
    SEC_STICK,
    SEC_CURSOR,
    SEC_SENSORS
} input_section_kind_t;

typedef struct {
    m5_bind_action_t action;
    int keycode;
    float norm_x;
    float norm_y;
    float norm_x2;
    float norm_y2;
    int duration_ms;
    int target_layer;
} parsed_action_t;

/* ---------------- Small parsing helpers ---------------- */

static void warn_print_sanitized(const char *s) {
    if (!s) return;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        fputc((c >= 0x20 && c < 0x7f) ? (int)c : '?', stderr);
    }
}

static void input_warn(const char *section, const char *key, const char *reason) {
    fputs("[CFG] WARN: [input] ", stderr);
    warn_print_sanitized(section);
    fputc('.', stderr);
    warn_print_sanitized(key);
    fputs(": ", stderr);
    warn_print_sanitized(reason ? reason : "invalid entry");
    fputc('\n', stderr);
}

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (ascii_lower(*a) != ascii_lower(*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Valid layer name: [A-Za-z0-9_-]{1,31}. */
static int valid_layer_name(const char *name) {
    if (!name) return 0;
    size_t len = strlen(name);
    if (len == 0 || len >= M5_LAYER_NAME_MAX) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return 0;
    }
    return 1;
}

/* Split value into whitespace-separated tokens copied into buf.
 * Returns token count (0 for empty/blank value), or -1 when the value is too
 * long or has more than max_tokens tokens. */
static int tokenize_value(const char *value, char *buf, size_t buf_sz,
                          char *tokens[INPUT_TOKEN_MAX], int max_tokens) {
    if (!value) return -1;
    size_t len = strlen(value);
    if (len >= buf_sz) return -1;
    memcpy(buf, value, len + 1);
    int n = 0;
    char *p = buf;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (n >= max_tokens || n >= INPUT_TOKEN_MAX) return -1;
        tokens[n++] = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) *p++ = '\0';
    }
    return n;
}

static int single_token(const char *value, char *buf, size_t buf_sz, char **out) {
    char *tokens[2];
    int n = tokenize_value(value, buf, buf_sz, tokens, 2);
    if (n != 1) return -1;
    *out = tokens[0];
    return 0;
}

static int pair_tokens(const char *value, char *buf, size_t buf_sz,
                       char **out_a, char **out_b) {
    char *tokens[3];
    int n = tokenize_value(value, buf, buf_sz, tokens, 3);
    if (n != 2) return -1;
    *out_a = tokens[0];
    *out_b = tokens[1];
    return 0;
}

static int parse_float_token(const char *tok, float *out) {
    if (!tok || !*tok || !out) return -1;
    errno = 0;
    char *end = NULL;
    float v = strtof(tok, &end);
    if (end == tok || !end || *end != '\0' || errno == ERANGE || !isfinite(v)) {
        return -1;
    }
    *out = v;
    return 0;
}

static int parse_unit_float_token(const char *tok, float *out) {
    float v = 0.0f;
    if (parse_float_token(tok, &v) != 0) return -1;
    if (!(v >= 0.0f && v <= 1.0f)) return -1;
    *out = v;
    return 0;
}

static int parse_uint_token(const char *tok, unsigned long max_val,
                            unsigned long *out) {
    if (!tok || !*tok || !out) return -1;
    for (const char *p = tok; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
    }
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(tok, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || v > max_val) return -1;
    *out = v;
    return 0;
}

static int parse_bool_token(const char *tok, int *out) {
    if (!tok || !out) return -1;
    if (strcmp(tok, "true") == 0) {
        *out = 1;
        return 0;
    }
    if (strcmp(tok, "false") == 0) {
        *out = 0;
        return 0;
    }
    return -1;
}

static int parse_keycode_token(const char *tok, int *out) {
    static const struct {
        const char *name;
        int code;
    } kAliases[] = {
        {"back", 4},
        {"home", 3},
        {"enter", 66},
        {"dpad_up", 19},
        {"dpad_down", 20},
        {"dpad_left", 21},
        {"dpad_right", 22},
        {"space", 62},
        {"escape", 111},
        {"tab", 61},
        {"volume_up", 24},
        {"volume_down", 25},
    };
    for (size_t i = 0; i < sizeof(kAliases) / sizeof(kAliases[0]); i++) {
        if (ascii_ieq(tok, kAliases[i].name)) {
            *out = kAliases[i].code;
            return 0;
        }
    }
    unsigned long v = 0;
    if (parse_uint_token(tok, 65535ul, &v) != 0) return -1;
    *out = (int)v;
    return 0;
}

/* ---------------- Section / layer helpers ---------------- */

static input_section_kind_t classify_section(const char *section,
                                             const char **out_arg) {
    if (out_arg) *out_arg = NULL;
    if (!section) return SEC_NONE;
    if (strcmp(section, "input") == 0) return SEC_BASE;
    if (strncmp(section, "input.", 6) != 0) return SEC_NONE;
    const char *rest = section + 6;
    if (strcmp(rest, "cursor") == 0) return SEC_CURSOR;
    if (strcmp(rest, "sensors") == 0) return SEC_SENSORS;
    if (strncmp(rest, "stick.", 6) == 0) {
        if (out_arg) *out_arg = rest + 6;
        return SEC_STICK;
    }
    if (strncmp(rest, "layer.", 6) == 0) {
        if (out_arg) *out_arg = rest + 6;
        return SEC_LAYER;
    }
    return SEC_UNKNOWN_INPUT;
}

static int find_named_layer(const m5_control_profile_t *profile, const char *name) {
    size_t count = profile->layer_count;
    if (count > M5_MAX_LAYERS) count = M5_MAX_LAYERS;
    for (size_t i = 1; i < count; i++) {
        if (strcmp(profile->layers[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static m5_layer_profile_t *ensure_base_layer(m5_control_profile_t *profile) {
    if (profile->layer_count == 0) {
        memset(&profile->layers[0], 0, sizeof(profile->layers[0]));
        profile->layer_count = 1;
    }
    return &profile->layers[0];
}

static void ensure_stick_defaults(m5_stick_profile_t *s) {
    if (!(s->max_tilt_g > 0.0f)) s->max_tilt_g = M5_DEFAULT_MAX_TILT_G;
    if (!(s->max_rad_s > 0.0f)) s->max_rad_s = M5_DEFAULT_MAX_RAD_S;
}

static void ensure_cursor_defaults(m5_cursor_config_t *c) {
    if (c->hotkey_btn < M5_BTN_NONE || c->hotkey_btn >= M5_BTN_COUNT) {
        c->hotkey_btn = M5_BTN_NONE;
    }
    if (c->hotkey_chord_btn < M5_BTN_NONE || c->hotkey_chord_btn >= M5_BTN_COUNT) {
        c->hotkey_chord_btn = M5_BTN_NONE;
    }
    if (c->stick != M5_STICK_LEFT && c->stick != M5_STICK_RIGHT) {
        c->stick = M5_STICK_LEFT;
    }
    if (!isfinite(c->speed_px_per_sec) || !(c->speed_px_per_sec > 0.0f)) {
        c->speed_px_per_sec = M5_DEFAULT_CURSOR_SPEED_PX;
    }
    if (c->speed_px_per_sec > 2000.0f) c->speed_px_per_sec = 2000.0f;
    c->enabled = 1;
}

/* ---------------- Action parsing ---------------- */

/* Returns 0 on success, 1 on success with a warning reason (swipe duration
 * clamped), -1 on error. */
static int parse_button_action(const m5_control_profile_t *profile, const char *value,
                               parsed_action_t *out, char *reason, size_t reason_sz) {
    char buf[INPUT_VALUE_BUF];
    char *tok[INPUT_TOKEN_MAX];
    memset(out, 0, sizeof(*out));
    reason[0] = '\0';
    int n = tokenize_value(value, buf, sizeof(buf), tok, INPUT_TOKEN_MAX);
    if (n < 0) {
        snprintf(reason, reason_sz, "malformed value");
        return -1;
    }
    if (n == 0) {
        snprintf(reason, reason_sz, "missing action");
        return -1;
    }
    const char *act = tok[0];
    if (strcmp(act, "passthrough") == 0) {
        if (n != 1) {
            snprintf(reason, reason_sz, "passthrough takes no arguments");
            return -1;
        }
        out->action = M5_BIND_PASSTHROUGH;
        return 0;
    }
    if (strcmp(act, "block") == 0) {
        if (n != 1) {
            snprintf(reason, reason_sz, "block takes no arguments");
            return -1;
        }
        out->action = M5_BIND_BLOCK;
        return 0;
    }
    if (strcmp(act, "cursor") == 0) {
        if (n != 1) {
            snprintf(reason, reason_sz, "cursor takes no arguments");
            return -1;
        }
        out->action = M5_BIND_CURSOR;
        return 0;
    }
    if (strcmp(act, "key") == 0) {
        if (n != 2) {
            snprintf(reason, reason_sz, "key expects <keycode|alias>");
            return -1;
        }
        int kc = 0;
        if (parse_keycode_token(tok[1], &kc) != 0) {
            snprintf(reason, reason_sz, "unknown key '%s'", tok[1]);
            return -1;
        }
        out->action = M5_BIND_KEY;
        out->keycode = kc;
        return 0;
    }
    if (strcmp(act, "touch") == 0) {
        if (n != 3) {
            snprintf(reason, reason_sz, "touch expects <x> <y>");
            return -1;
        }
        float x = 0.0f, y = 0.0f;
        if (parse_unit_float_token(tok[1], &x) != 0 ||
            parse_unit_float_token(tok[2], &y) != 0) {
            snprintf(reason, reason_sz, "touch coordinates must be in [0,1]");
            return -1;
        }
        out->action = M5_BIND_TOUCH;
        out->norm_x = x;
        out->norm_y = y;
        return 0;
    }
    if (strcmp(act, "swipe") == 0) {
        if (n != 6) {
            snprintf(reason, reason_sz, "swipe expects <x1> <y1> <x2> <y2> <ms>");
            return -1;
        }
        float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f;
        if (parse_unit_float_token(tok[1], &x1) != 0 ||
            parse_unit_float_token(tok[2], &y1) != 0 ||
            parse_unit_float_token(tok[3], &x2) != 0 ||
            parse_unit_float_token(tok[4], &y2) != 0) {
            snprintf(reason, reason_sz, "swipe coordinates must be in [0,1]");
            return -1;
        }
        unsigned long ms = 0;
        if (parse_uint_token(tok[5], (unsigned long)INT_MAX, &ms) != 0) {
            snprintf(reason, reason_sz, "swipe duration must be an integer 0..2147483647 ms");
            return -1;
        }
        out->action = M5_BIND_SWIPE;
        out->norm_x = x1;
        out->norm_y = y1;
        out->norm_x2 = x2;
        out->norm_y2 = y2;
        if (ms < 1) {
            out->duration_ms = 1;
            snprintf(reason, reason_sz, "swipe duration 0 clamped to 1 ms");
            return 1;
        }
        out->duration_ms = (int)ms;
        return 0;
    }
    if (strcmp(act, "layer_hold") == 0 || strcmp(act, "layer_toggle") == 0) {
        int is_hold = (strcmp(act, "layer_hold") == 0);
        if (n != 2) {
            snprintf(reason, reason_sz, "%s expects <layer>", act);
            return -1;
        }
        if (!valid_layer_name(tok[1])) {
            snprintf(reason, reason_sz, "invalid layer name '%s'", tok[1]);
            return -1;
        }
        int idx = find_named_layer(profile, tok[1]);
        if (idx < 1) {
            snprintf(reason, reason_sz, "unknown layer '%s'", tok[1]);
            return -1;
        }
        out->action = is_hold ? M5_BIND_LAYER_HOLD : M5_BIND_LAYER_TOGGLE;
        out->target_layer = idx;
        return 0;
    }
    snprintf(reason, reason_sz, "unknown action '%s'", act);
    return -1;
}

/* ---------------- Per-section entry handlers ---------------- */

static int apply_layer_entry(m5_control_profile_t *profile, m5_layer_profile_t *layer,
                             const char *section, const char *key, const char *value) {
    if (strcmp(key, "suppress_unmapped") == 0) {
        char buf[INPUT_VALUE_BUF];
        char *tok = NULL;
        int b = 0;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_bool_token(tok, &b) != 0) {
            input_warn(section, key, "expected true or false");
            return 0;
        }
        layer->suppress_unmapped = b;
        return 1;
    }
    m5_button_id_t btn = m5_button_from_name(key);
    if (btn == M5_BTN_NONE) {
        input_warn(section, key, "unknown key");
        return 0;
    }
    parsed_action_t pa;
    char reason[128];
    int rc = parse_button_action(profile, value, &pa, reason, sizeof(reason));
    if (rc < 0) {
        input_warn(section, key, reason[0] ? reason : "invalid action");
        return 0;
    }
    if (layer->button_count >= M5_MAX_BINDINGS_PER_LAYER) {
        input_warn(section, key, "too many bindings (max 32)");
        return 0;
    }
    m5_button_binding_t *b = &layer->buttons[layer->button_count];
    memset(b, 0, sizeof(*b));
    b->button = btn;
    b->action = pa.action;
    b->keycode = pa.keycode;
    b->norm_x = pa.norm_x;
    b->norm_y = pa.norm_y;
    b->norm_x2 = pa.norm_x2;
    b->norm_y2 = pa.norm_y2;
    b->duration_ms = pa.duration_ms;
    b->target_layer = pa.target_layer;
    layer->button_count++;
    if (rc > 0) input_warn(section, key, reason);
    return 1;
}

static int apply_stick_entry(m5_control_profile_t *profile, int stick_id,
                             const char *section, const char *key, const char *value) {
    m5_stick_profile_t *s = &profile->sticks[stick_id];
    char buf[INPUT_VALUE_BUF];
    char *tok = NULL;
    if (strcmp(key, "mode") == 0) {
        if (single_token(value, buf, sizeof(buf), &tok) != 0) {
            input_warn(section, key, "expected a single mode value");
            return 0;
        }
        m5_stick_mode_t mode;
        if (strcmp(tok, "passthrough") == 0) mode = M5_STICK_PASSTHROUGH;
        else if (strcmp(tok, "touch_joystick") == 0) mode = M5_STICK_TOUCH_JOYSTICK;
        else if (strcmp(tok, "touch_drag") == 0) mode = M5_STICK_TOUCH_DRAG;
        else if (strcmp(tok, "sensor_accel") == 0) mode = M5_STICK_SENSOR_ACCEL;
        else if (strcmp(tok, "sensor_gyro") == 0) mode = M5_STICK_SENSOR_GYRO;
        else {
            input_warn(section, key, "unknown stick mode");
            return 0;
        }
        ensure_stick_defaults(s);
        s->mode = mode;
        return 1;
    }
    if (strcmp(key, "center") == 0 || strcmp(key, "radius") == 0 ||
        strcmp(key, "anchor") == 0) {
        char *a = NULL, *b = NULL;
        float x = 0.0f, y = 0.0f;
        if (pair_tokens(value, buf, sizeof(buf), &a, &b) != 0 ||
            parse_unit_float_token(a, &x) != 0 ||
            parse_unit_float_token(b, &y) != 0) {
            input_warn(section, key, "expected two numbers in [0,1]");
            return 0;
        }
        ensure_stick_defaults(s);
        if (strcmp(key, "center") == 0) {
            s->center_x = x;
            s->center_y = y;
        } else if (strcmp(key, "radius") == 0) {
            s->radius_x = x;
            s->radius_y = y;
        } else {
            s->anchor_x = x;
            s->anchor_y = y;
        }
        return 1;
    }
    if (strcmp(key, "sensitivity") == 0) {
        float v = 0.0f;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_float_token(tok, &v) != 0 || !(v > 0.0f)) {
            input_warn(section, key, "expected positive number");
            return 0;
        }
        ensure_stick_defaults(s);
        s->sensitivity = v;
        return 1;
    }
    if (strcmp(key, "recenter") == 0 || strcmp(key, "invert_x") == 0 ||
        strcmp(key, "invert_y") == 0) {
        int b = 0;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_bool_token(tok, &b) != 0) {
            input_warn(section, key, "expected true or false");
            return 0;
        }
        ensure_stick_defaults(s);
        if (strcmp(key, "recenter") == 0) s->recenter = b;
        else if (strcmp(key, "invert_x") == 0) s->invert_x = b;
        else s->invert_y = b;
        return 1;
    }
    if (strcmp(key, "max_tilt_g") == 0 || strcmp(key, "max_rad_s") == 0) {
        float v = 0.0f;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_float_token(tok, &v) != 0 || !(v > 0.0f)) {
            input_warn(section, key, "expected positive number");
            return 0;
        }
        ensure_stick_defaults(s);
        if (strcmp(key, "max_tilt_g") == 0) s->max_tilt_g = v;
        else s->max_rad_s = v;
        return 1;
    }
    input_warn(section, key, "unknown key");
    return 0;
}

static int apply_cursor_entry(m5_control_profile_t *profile, const char *section,
                              const char *key, const char *value) {
    m5_cursor_config_t *c = &profile->cursor;
    char buf[INPUT_VALUE_BUF];
    char *tok = NULL;
    if (strcmp(key, "hotkey") == 0) {
        if (single_token(value, buf, sizeof(buf), &tok) != 0) {
            input_warn(section, key, "invalid hotkey");
            return 0;
        }
        m5_button_id_t btn = M5_BTN_NONE;
        m5_button_id_t chord = M5_BTN_NONE;
        if (m5_hotkey_parse(tok, &btn, &chord) != 0) {
            input_warn(section, key, "invalid hotkey");
            return 0;
        }
        ensure_cursor_defaults(c);
        c->hotkey_btn = btn;
        c->hotkey_chord_btn = chord;
        return 1;
    }
    if (strcmp(key, "stick") == 0) {
        if (single_token(value, buf, sizeof(buf), &tok) != 0) {
            input_warn(section, key, "expected left or right");
            return 0;
        }
        m5_stick_id_t id;
        if (strcmp(tok, "left") == 0) id = M5_STICK_LEFT;
        else if (strcmp(tok, "right") == 0) id = M5_STICK_RIGHT;
        else {
            input_warn(section, key, "expected left or right");
            return 0;
        }
        ensure_cursor_defaults(c);
        c->stick = id;
        return 1;
    }
    if (strcmp(key, "speed") == 0) {
        float v = 0.0f;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_float_token(tok, &v) != 0 || !(v > 0.0f) || v > 2000.0f) {
            input_warn(section, key, "speed must be > 0 and <= 2000");
            return 0;
        }
        ensure_cursor_defaults(c);
        c->speed_px_per_sec = v;
        return 1;
    }
    if (strcmp(key, "start_active") == 0 || strcmp(key, "log_coords") == 0) {
        int b = 0;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_bool_token(tok, &b) != 0) {
            input_warn(section, key, "expected true or false");
            return 0;
        }
        ensure_cursor_defaults(c);
        if (strcmp(key, "start_active") == 0) c->start_active = b;
        else c->log_coords = b;
        return 1;
    }
    input_warn(section, key, "unknown key");
    return 0;
}

static int apply_sensor_entry(m5_sensor_config_t *s, const char *section,
                              const char *key, const char *value) {
    char buf[INPUT_VALUE_BUF];
    char *tok = NULL;
    if (strcmp(key, "accel") == 0 || strcmp(key, "gyro") == 0) {
        int b = 0;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_bool_token(tok, &b) != 0) {
            input_warn(section, key, "expected true or false");
            return 0;
        }
        if (strcmp(key, "accel") == 0) s->accel_enabled = b;
        else s->gyro_enabled = b;
        return 1;
    }
    if (strcmp(key, "smoothing") == 0) {
        float v = 0.0f;
        if (single_token(value, buf, sizeof(buf), &tok) != 0 ||
            parse_unit_float_token(tok, &v) != 0) {
            input_warn(section, key, "expected a number in [0,1]");
            return 0;
        }
        s->smoothing = v;
        return 1;
    }
    input_warn(section, key, "unknown key");
    return 0;
}

/* ---------------- Public API ---------------- */

void talos_input_config_profile_init(m5_control_profile_t *profile) {
    if (!profile) return;
    memset(profile, 0, sizeof(*profile));
    profile->layer_count = 1; /* empty base layer */
    profile->cursor.enabled = 0;
    profile->cursor.start_active = 0;
    profile->cursor.hotkey_btn = M5_BTN_NONE;
    profile->cursor.hotkey_chord_btn = M5_BTN_NONE;
    profile->cursor.stick = M5_STICK_LEFT;
    profile->cursor.speed_px_per_sec = M5_DEFAULT_CURSOR_SPEED_PX;
    profile->cursor.log_coords = 1;
    for (int i = 0; i < M5_MAX_STICKS; i++) {
        profile->sticks[i].mode = M5_STICK_PASSTHROUGH;
        profile->sticks[i].max_tilt_g = M5_DEFAULT_MAX_TILT_G;
        profile->sticks[i].max_rad_s = M5_DEFAULT_MAX_RAD_S;
    }
    profile->sensor.accel_enabled = 0;
    profile->sensor.gyro_enabled = 0;
    profile->sensor.smoothing = 0.0f;
}

int talos_input_config_apply(const talos_config_t *cfg, m5_control_profile_t *profile) {
    if (!cfg || !profile) return 0;
    size_t kv_count = cfg->kv_count;
    if (kv_count > TALOS_CFG_MAX_KV) kv_count = TALOS_CFG_MAX_KV;
    if (kv_count == 0) return 0;

    /* Pass 1: register named layer sections in first-appearance order so
     * forward references (layer_hold/toggle) resolve and names stay ordered
     * even when sections are interleaved. */
    for (size_t i = 0; i < kv_count; i++) {
        const talos_config_kv_t *e = &cfg->kv[i];
        if (!e->section || !e->key || !e->value) continue;
        const char *arg = NULL;
        if (classify_section(e->section, &arg) != SEC_LAYER) continue;
        if (!valid_layer_name(arg)) continue;
        if (profile->layer_count == 0) {
            memset(&profile->layers[0], 0, sizeof(profile->layers[0]));
            profile->layer_count = 1;
        }
        if (profile->layer_count >= M5_MAX_LAYERS) continue;
        if (find_named_layer(profile, arg) >= 0) continue;
        m5_layer_profile_t *layer = &profile->layers[profile->layer_count];
        memset(layer, 0, sizeof(*layer));
        size_t len = strlen(arg);
        memcpy(layer->name, arg, len + 1);
        profile->layer_count++;
    }

    /* Pass 2: apply entries in file order. */
    int applied = 0;
    for (size_t i = 0; i < kv_count; i++) {
        const talos_config_kv_t *e = &cfg->kv[i];
        if (!e->section || !e->key || !e->value) continue;
        const char *arg = NULL;
        input_section_kind_t kind = classify_section(e->section, &arg);
        switch (kind) {
            case SEC_NONE:
                break;
            case SEC_UNKNOWN_INPUT:
                input_warn(e->section, e->key, "unknown section");
                break;
            case SEC_BASE: {
                m5_layer_profile_t *layer = ensure_base_layer(profile);
                applied += apply_layer_entry(profile, layer, e->section, e->key, e->value);
                break;
            }
            case SEC_LAYER: {
                if (!valid_layer_name(arg)) {
                    input_warn(e->section, e->key, "invalid layer name");
                    break;
                }
                int idx = find_named_layer(profile, arg);
                if (idx < 1) {
                    if (profile->layer_count >= M5_MAX_LAYERS) {
                        input_warn(e->section, e->key, "too many layers (max 8)");
                    } else {
                        input_warn(e->section, e->key, "unknown layer");
                    }
                    break;
                }
                applied += apply_layer_entry(profile, &profile->layers[idx],
                                             e->section, e->key, e->value);
                break;
            }
            case SEC_STICK: {
                int stick_id = -1;
                if (arg && strcmp(arg, "left") == 0) stick_id = M5_STICK_LEFT;
                else if (arg && strcmp(arg, "right") == 0) stick_id = M5_STICK_RIGHT;
                else if (arg && strcmp(arg, "dpad") == 0) stick_id = M5_STICK_DPAD;
                if (stick_id < 0) {
                    input_warn(e->section, e->key,
                               "unknown stick (expected left, right or dpad)");
                    break;
                }
                applied += apply_stick_entry(profile, stick_id, e->section, e->key,
                                             e->value);
                break;
            }
            case SEC_CURSOR:
                applied += apply_cursor_entry(profile, e->section, e->key, e->value);
                break;
            case SEC_SENSORS:
                applied += apply_sensor_entry(&profile->sensor, e->section, e->key,
                                              e->value);
                break;
        }
    }
    return applied;
}
