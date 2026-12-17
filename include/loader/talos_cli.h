#ifndef LOADER_TALOS_CLI_H
#define LOADER_TALOS_CLI_H

#include "loader/talos_app.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TALOS_CLI_OK = 0,
    TALOS_CLI_HELP = 1,
    TALOS_CLI_ERROR = -1
} talos_cli_status_t;

/* --accel-stick selection: which stick drives synthetic accelerometer tilt. */
typedef enum {
    TALOS_ACCEL_STICK_NONE  = -1,
    TALOS_ACCEL_STICK_LEFT  = M5_STICK_LEFT,
    TALOS_ACCEL_STICK_RIGHT = M5_STICK_RIGHT
} talos_accel_stick_t;

/*
 * Parsed CLI options for talos_run_cli().
 *
 * m2.device_profile points at &device inside the same struct: never copy a
 * talos_cli_options_t by value; keep it alive for the entire run and pass it
 * by pointer.
 */
typedef struct {
    m2_config_t          m2;
    m3_graphics_config_t m3;
    m4_audio_config_t    m4;
    m5_input_config_t    m5;
    m2_device_profile_t  device;
    int                  use_m2, use_m3, use_m4, use_m5;
    int                  disable_input;
    int                  force_m1_only;
    int                  input_is_libdir;
    const char          *cli_libs[TALOS_MAX_MODULES];
    size_t               cli_lib_count;
    const char          *config_path;
    const char          *generate_config_path;
    const char          *apk_path_positional;
    const char          *ini_path_positional;
    /* Set by talos_cli_parse() when the caller should print usage after an error
     * (unknown option paths), matching the historical inline parser behavior. */
    int                  want_usage;
    /* Set when runtime_mode came from an explicit --engine/--native-activity/
     * --cocos2dx flag or INI runtime_mode, rather than the default/profile. */
    int                  runtime_mode_explicit;
    /* Control-profile overrides captured by talos_cli_parse() and merged in
     * talos_runtime_prepare() as profile defaults -> CLI -> INI (INI wins). */
    int                  cursor_hotkey_set;       /* --cursor-hotkey supplied */
    m5_button_id_t       cursor_hotkey_btn;       /* parsed hotkey (chord first button) */
    m5_button_id_t       cursor_hotkey_chord_btn; /* parsed chord button or M5_BTN_NONE */
    int                  accel_stick_set;         /* --accel-stick supplied */
    talos_accel_stick_t  accel_stick;             /* selected accel tilt stick */
} talos_cli_options_t;

/* Populate opts with the default configuration plus profile overrides. */
void talos_cli_options_init(talos_cli_options_t *opts,
                            const talos_game_profile_t *profile);

/*
 * Parse argv[1..argc) into opts in order. talos_cli_options_init() must have
 * populated opts first: parse relies on it having wired
 * m2.device_profile = &opts->device. Returns TALOS_CLI_OK on success,
 * TALOS_CLI_HELP for -h/--help (caller prints usage), or TALOS_CLI_ERROR
 * after printing the diagnostic to stderr.
 */
talos_cli_status_t talos_cli_parse(talos_cli_options_t *opts,
                                   int argc, char **argv,
                                   const talos_game_profile_t *profile);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_CLI_H */
