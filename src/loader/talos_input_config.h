#ifndef LOADER_TALOS_INPUT_CONFIG_H
#define LOADER_TALOS_INPUT_CONFIG_H

#include "loader/m5_input.h"
#include "loader/talos_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fill a control profile with parser defaults: one empty base layer, cursor
 * disabled with default speed/logging, passthrough sticks with default sensor
 * ranges, sensors disabled. */
void talos_input_config_profile_init(m5_control_profile_t *profile);

/* Apply [input.*] entries from cfg->kv in file order to profile.
 *
 * Sections: [input], [input.layer.<name>], [input.stick.<left|right|dpad>],
 * [input.cursor], [input.sensors]. Non-input sections are ignored. Named
 * layers are ordered by first appearance (max 8 layers including base, max 32
 * bindings per layer, max 3 sticks). Duplicate entries are appended in order;
 * the M5 engine resolves bindings in reverse, so the last occurrence wins
 * (entries beyond the 32-binding cap are skipped with a warning). Invalid
 * keys/values and limit overflows print
 *   [CFG] WARN: [input] <section>.<key>: <reason>
 * to stderr and are skipped; parsing never aborts. Control characters in
 * warning fields are replaced with '?'.
 *
 * The profile should be initialized with talos_input_config_profile_init (or
 * hold defaults/CLI values for INI override layering); fields without a
 * matching INI entry are preserved. Any applied [input.cursor] entry sets
 * cursor.enabled = 1; applying to a cursor/stick section also repairs
 * out-of-range preexisting cursor stick/speed or non-positive stick
 * max_tilt_g/max_rad_s back to their defaults. Returns the number of applied
 * entries (0 for non-input configs, leaving the profile untouched). NULL args
 * return 0. */
int talos_input_config_apply(const talos_config_t *cfg, m5_control_profile_t *profile);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_INPUT_CONFIG_H */
