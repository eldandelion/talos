#include "loader/talos_config.h"
#include "loader/talos_strutil.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CFG_LINE_MAX 4096

/* Find the first '=' that is not inside a quoted region. */
static char *find_unquoted_eq(char *s) {
    int in_quote = 0;
    for (char *p = s; *p; p++) {
        if (*p == '"') in_quote = !in_quote;
        else if (*p == '=' && !in_quote) return p;
    }
    return NULL;
}

/*
 * Strip a trailing comment from a value: '#' or ';' only counts when it is
 * outside quotes AND preceded by whitespace (or is the first character).
 * Keys are never passed here, so '#' delimiters in [jni.hooks] keys survive.
 */
static void strip_value_comment(char *v) {
    int in_quote = 0;
    int prev_ws = 1;
    for (char *p = v; *p; p++) {
        if (*p == '"') {
            in_quote = !in_quote;
            prev_ws = 0;
            continue;
        }
        if (!in_quote && (*p == '#' || *p == ';') && prev_ws) {
            *p = '\0';
            return;
        }
        prev_ws = isspace((unsigned char)*p) != 0;
    }
}

/* Remove one layer of surrounding double quotes, preserving inner content. */
static void unquote_value(char *v) {
    size_t n = strlen(v);
    if (n >= 2 && v[0] == '"' && v[n - 1] == '"') {
        memmove(v, v + 1, n - 2);
        v[n - 2] = '\0';
    }
}

static void cfg_copy_str(char *dst, size_t dst_sz, const char *src) {
    if (dst_sz == 0) return;
    snprintf(dst, dst_sz, "%s", src);
}

/*
 * Resolve [paths] entries: absolute paths and "./savedata" are kept as-is;
 * "~/..." expands $HOME; other relative paths resolve against the .ini dir.
 */
static void cfg_resolve_path(const talos_config_t *cfg, const char *value,
                             char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (!value || !*value) {
        out[0] = '\0';
        return;
    }
    if (value[0] == '/' || strcmp(value, "./savedata") == 0) {
        cfg_copy_str(out, out_sz, value);
        return;
    }
    if (value[0] == '~' && (value[1] == '/' || value[1] == '\0')) {
        const char *home = getenv("HOME");
        out[0] = '\0';
        talos_append_str(out, out_sz, home ? home : "");
        if (value[1] == '/') talos_append_str(out, out_sz, value + 1);
        return;
    }
    const char *base = (cfg && cfg->base_dir[0] && strcmp(cfg->base_dir, ".") != 0)
                           ? cfg->base_dir
                           : "";
    out[0] = '\0';
    if (base[0]) {
        talos_append_str(out, out_sz, base);
        talos_append_str(out, out_sz, "/");
    } else {
        /* No directory component in the ini path: keep paths cwd-relative. */
    }
    talos_append_str(out, out_sz, value);
}

static void cfg_store_kv(talos_config_t *cfg, const char *section,
                         const char *key, const char *value) {
    if (cfg->kv_count >= TALOS_CFG_MAX_KV) return;
    talos_config_kv_t *e = &cfg->kv[cfg->kv_count];
    e->section = talos_strdup(section);
    e->key = talos_strdup(key);
    e->value = talos_strdup(value);
    if (!e->section || !e->key || !e->value) {
        free(e->section);
        free(e->key);
        free(e->value);
        e->section = e->key = e->value = NULL;
        return;
    }
    cfg->kv_count++;
}

/* Split "a.so, b.so" or TOML-style ["a.so", "b.so"] into cfg->order[]. */
static void cfg_split_order(talos_config_t *cfg, char *value) {
    char *p = talos_trim_inplace(value);
    if (*p == '[') p++;
    size_t plen = strlen(p);
    while (plen > 0 && isspace((unsigned char)p[plen - 1])) p[--plen] = '\0';
    if (plen > 0 && p[plen - 1] == ']') p[plen - 1] = '\0';

    while (*p && cfg->order_count < TALOS_CFG_MAX_LIBS) {
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        char *tok = talos_trim_inplace(p);
        size_t tl = strlen(tok);
        if (tl >= 2 && tok[0] == '"' && tok[tl - 1] == '"') {
            tok[tl - 1] = '\0';
            tok++;
        }
        tok = talos_trim_inplace(tok);
        if (*tok) {
            cfg_copy_str(cfg->order[cfg->order_count],
                         sizeof(cfg->order[cfg->order_count]), tok);
            cfg->order_count++;
        }
        if (!comma) break;
        p = comma + 1;
    }
}

static void cfg_add_deny(talos_config_t *cfg, const char *value) {
    if (cfg->deny_count >= TALOS_CFG_MAX_DENY) return;
    char *dup = talos_strdup(value);
    if (!dup) return;
    cfg->deny_prefixes[cfg->deny_count++] = dup;
}

static void cfg_add_setting(talos_config_t *cfg, const char *section,
                            const char *key, const char *value) {
    if (cfg->settings_count >= TALOS_CFG_MAX_SETTINGS) return;
    talos_config_kv_t *e = &cfg->settings[cfg->settings_count];
    e->section = talos_strdup(section);
    e->key = talos_strdup(key);
    e->value = talos_strdup(value);
    if (!e->section || !e->key || !e->value) {
        free(e->section);
        free(e->key);
        free(e->value);
        e->section = e->key = e->value = NULL;
        return;
    }
    cfg->settings_count++;
}

/*
 * Parse a [jni.hooks] key:
 *   [static ]<class>#<member><signature>       -> method hooks
 *   [static_]field <class>#<field>:<type>      -> field hooks
 * The value is the return spec. '.' in class names is normalized to '/'.
 */
static int cfg_parse_hook(talos_config_t *cfg, const char *key,
                          const char *value, int line_no) {
    if (cfg->hook_count >= TALOS_CFG_MAX_HOOKS) {
        fprintf(stderr, "[CFG] Error at line %d: too many hooks (max %d), ignoring: %s\n",
                line_no, TALOS_CFG_MAX_HOOKS, key);
        return -1;
    }

    talos_jni_hook_entry_t *h = &cfg->hooks[cfg->hook_count];
    memset(h, 0, sizeof(*h));

    char kbuf[1024];
    cfg_copy_str(kbuf, sizeof(kbuf), key);
    char *p = talos_trim_inplace(kbuf);

    if (strncmp(p, "static_field", 12) == 0 && isspace((unsigned char)p[12])) {
        h->kind = TALOS_HOOK_STATIC_FIELD;
        p += 12;
    } else if (strncmp(p, "static", 6) == 0 && isspace((unsigned char)p[6])) {
        h->kind = TALOS_HOOK_STATIC_METHOD;
        p += 6;
    } else if (strncmp(p, "field", 5) == 0 && isspace((unsigned char)p[5])) {
        h->kind = TALOS_HOOK_FIELD;
        p += 5;
    } else {
        h->kind = TALOS_HOOK_METHOD;
    }
    p = talos_trim_inplace(p);

    char *hash = strchr(p, '#');
    if (!hash) {
        fprintf(stderr, "[CFG] Error at line %d: hook key missing '#' delimiter: %s\n",
                line_no, key);
        return -1;
    }
    *hash = '\0';
    char *cls = talos_trim_inplace(p);
    char *member = talos_trim_inplace(hash + 1);
    if (!*cls || !*member) {
        fprintf(stderr, "[CFG] Error at line %d: empty class or member in hook key: %s\n",
                line_no, key);
        return -1;
    }

    for (char *c = cls; *c; c++)
        if (*c == '.') *c = '/';

    if (h->kind == TALOS_HOOK_FIELD || h->kind == TALOS_HOOK_STATIC_FIELD) {
        char *colon = strchr(member, ':');
        if (colon) {
            *colon = '\0';
            h->member_name = talos_strdup(talos_trim_inplace(member));
            h->signature = talos_strdup(talos_trim_inplace(colon + 1));
        } else {
            h->member_name = talos_strdup(member);
            h->signature = talos_strdup("");
        }
    } else {
        char *paren = strchr(member, '(');
        if (paren) {
            *paren = '\0';
            h->member_name = talos_strdup(talos_trim_inplace(member));
            char sigbuf[512];
            snprintf(sigbuf, sizeof(sigbuf), "(%s", paren + 1);
            h->signature = talos_strdup(sigbuf);
        } else {
            h->member_name = talos_strdup(member);
            h->signature = talos_strdup("");
        }
    }
    h->class_name = talos_strdup(cls);
    h->return_spec = talos_strdup(value);

    if (!h->class_name || !h->member_name || !h->signature || !h->return_spec) {
        free(h->class_name);
        free(h->member_name);
        free(h->signature);
        free(h->return_spec);
        memset(h, 0, sizeof(*h));
        fprintf(stderr, "[CFG] Error at line %d: out of memory parsing hook: %s\n",
                line_no, key);
        return -1;
    }

    cfg->hook_count++;
    return 0;
}

static void cfg_warn_unapplied_key(const char *key, int line_no) {
    fprintf(stderr, "[CFG] WARN: key '%s' accepted but not applied (line %d)\n",
            key, line_no);
}

static void cfg_apply_entry(talos_config_t *cfg, const char *section,
                            const char *key, char *value, int line_no) {
    if (strcmp(section, "app") == 0) {
        if (strcmp(key, "name") == 0) {
            cfg_copy_str(cfg->name, sizeof(cfg->name), value);
            cfg_warn_unapplied_key(key, line_no);
        }
        else if (strcmp(key, "package") == 0)         cfg_copy_str(cfg->package, sizeof(cfg->package), value);
        else if (strcmp(key, "activity") == 0)        cfg_copy_str(cfg->activity, sizeof(cfg->activity), value);
        else if (strcmp(key, "version_code") == 0)    cfg->version_code = atoi(value);
        else if (strcmp(key, "version_name") == 0)    cfg_copy_str(cfg->version_name, sizeof(cfg->version_name), value);
        else if (strcmp(key, "runtime_mode") == 0)    cfg_copy_str(cfg->runtime_mode, sizeof(cfg->runtime_mode), value);
        else if (strcmp(key, "width") == 0)           cfg->width = atoi(value);
        else if (strcmp(key, "height") == 0)          cfg->height = atoi(value);
        else if (strcmp(key, "dpi") == 0)             cfg->dpi = atoi(value);
        else if (strcmp(key, "gles") == 0)            cfg->gles = atoi(value);
        else if (strcmp(key, "frames") == 0)          cfg->frames = atoi(value);
        else if (strcmp(key, "vsync") == 0) {
            cfg->vsync = atoi(value);
            cfg_warn_unapplied_key(key, line_no);
        }
        else if (strcmp(key, "fullscreen") == 0) {
            cfg->fullscreen = atoi(value);
            cfg_warn_unapplied_key(key, line_no);
        }
        else if (strcmp(key, "device_model") == 0)         cfg_copy_str(cfg->device_model, sizeof(cfg->device_model), value);
        else if (strcmp(key, "device_manufacturer") == 0)  cfg_copy_str(cfg->device_manufacturer, sizeof(cfg->device_manufacturer), value);
        else if (strcmp(key, "device_hardware") == 0)      cfg_copy_str(cfg->device_hardware, sizeof(cfg->device_hardware), value);
        else if (strcmp(key, "device_abi") == 0)           cfg_copy_str(cfg->device_abi, sizeof(cfg->device_abi), value);
        else if (strcmp(key, "sdk_int") == 0)              cfg->sdk_int = atoi(value);
    } else if (strcmp(section, "libraries") == 0) {
        if (strcmp(key, "order") == 0)               cfg_split_order(cfg, value);
        else if (strcmp(key, "il2cpp_lib") == 0)     cfg_copy_str(cfg->il2cpp_lib, sizeof(cfg->il2cpp_lib), value);
    } else if (strcmp(section, "paths") == 0) {
        if (strcmp(key, "data_dir") == 0)            cfg_resolve_path(cfg, value, cfg->data_dir, sizeof(cfg->data_dir));
        else if (strcmp(key, "obb") == 0)            cfg_resolve_path(cfg, value, cfg->obb, sizeof(cfg->obb));
        else if (strcmp(key, "assets_dir") == 0)     cfg_resolve_path(cfg, value, cfg->assets_dir, sizeof(cfg->assets_dir));
        else if (strcmp(key, "apk") == 0)            cfg_resolve_path(cfg, value, cfg->apk, sizeof(cfg->apk));
    } else if (strcmp(section, "jni.deny") == 0) {
        int disabled = (strcmp(value, "false") == 0 || strcmp(value, "0") == 0);
        if (!disabled) cfg_add_deny(cfg, key);
    } else if (strcmp(section, "jni.settings") == 0) {
        cfg_add_setting(cfg, section, key, value);
    } else if (strcmp(section, "jni.hooks") == 0) {
        cfg_parse_hook(cfg, key, value, line_no);
    }
}

int talos_config_load(const char *path, talos_config_t *cfg) {
    if (!path || !cfg) return -1;
    memset(cfg, 0, sizeof(*cfg));

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "[CFG] Failed to open config file: %s\n", path);
        return -1;
    }

    cfg->base_dir[0] = '\0';
    const char *last_slash = strrchr(path, '/');
    if (last_slash) {
        size_t dlen = (last_slash == path) ? 1 : (size_t)(last_slash - path);
        if (dlen >= sizeof(cfg->base_dir)) dlen = sizeof(cfg->base_dir) - 1;
        memcpy(cfg->base_dir, path, dlen);
        cfg->base_dir[dlen] = '\0';
    }

    char line[CFG_LINE_MAX];
    char section[256] = "";
    int have_section = 0;
    int first_line = 1;
    int line_no = 0;

    while (fgets(line, sizeof(line), fp)) {
        line_no++;
        char *s = line;

        if (first_line) {
            first_line = 0;
            /* Strip UTF-8 BOM if present */
            if ((unsigned char)s[0] == 0xEFu && (unsigned char)s[1] == 0xBBu &&
                (unsigned char)s[2] == 0xBFu)
                s += 3;
        }

        /* A full buffer without a newline means the line exceeds
         * CFG_LINE_MAX - 1 chars: peek at what follows to tell an
         * exactly-max-length line (or EOF-terminated line) from truncation,
         * then drain the rest so it cannot be misread as several broken
         * entries. */
        size_t len = strlen(line);
        if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
            int c = fgetc(fp);
            if (c == '\r') {
                int next = fgetc(fp);
                c = (next == '\n') ? '\n' : next;
            }
            if (c != EOF && c != '\n') {
                while (c != EOF && c != '\n') c = fgetc(fp);
                fprintf(stderr, "[CFG] WARN at line %d: line too long (max %d bytes), skipped\n",
                        line_no, CFG_LINE_MAX - 1);
                continue;
            }
        }

        s[strcspn(s, "\r\n")] = '\0';
        char *t = talos_trim_inplace(s);
        if (!*t) continue;

        /* Whole-line comments */
        if (*t == '#' || *t == ';') continue;

        if (*t == '[') {
            char *close = strchr(t, ']');
            if (!close) {
                fprintf(stderr, "[CFG] Error at line %d: unterminated section header: %s\n",
                        line_no, t);
                continue;
            }
            *close = '\0';
            char *name = talos_trim_inplace(t + 1);
            if (!*name) {
                fprintf(stderr, "[CFG] Error at line %d: empty section name\n", line_no);
                continue;
            }
            cfg_copy_str(section, sizeof(section), name);
            have_section = 1;
            continue;
        }

        if (!have_section) {
            fprintf(stderr, "[CFG] Error at line %d: key outside of any section: %s\n",
                    line_no, t);
            continue;
        }

        char *eq = find_unquoted_eq(t);
        if (!eq) {
            if (strcmp(section, "jni.deny") == 0) {
                strip_value_comment(t);
                char *bare = talos_trim_inplace(t);
                if (*bare) {
                    cfg_store_kv(cfg, section, bare, "true");
                    cfg_add_deny(cfg, bare);
                }
                continue;
            }
            fprintf(stderr, "[CFG] Error at line %d: missing '=' in entry: %s\n",
                    line_no, t);
            continue;
        }
        *eq = '\0';

        char *key = talos_trim_inplace(t);
        char *value = talos_trim_inplace(eq + 1);
        if (!*key) {
            fprintf(stderr, "[CFG] Error at line %d: empty key\n", line_no);
            continue;
        }

        strip_value_comment(value);
        value = talos_trim_inplace(value);
        /* Hook return specs keep their quotes: "\"str\"" must stay quoted so
         * the runtime distinguishes a string literal from a bare token. */
        if (strcmp(section, "jni.hooks") != 0)
            unquote_value(value);

        cfg_store_kv(cfg, section, key, value);
        cfg_apply_entry(cfg, section, key, value, line_no);
    }

    fclose(fp);
    printf("[CFG] Loaded %s: %zu entries, %zu hooks, %zu deny prefixes\n",
           path, cfg->kv_count, cfg->hook_count, cfg->deny_count);
    return 0;
}

void talos_config_free(talos_config_t *cfg) {
    if (!cfg) return;

    for (size_t i = 0; i < cfg->deny_count; i++)
        free(cfg->deny_prefixes[i]);
    for (size_t i = 0; i < cfg->settings_count; i++) {
        free(cfg->settings[i].section);
        free(cfg->settings[i].key);
        free(cfg->settings[i].value);
    }
    for (size_t i = 0; i < cfg->hook_count; i++) {
        free(cfg->hooks[i].class_name);
        free(cfg->hooks[i].member_name);
        free(cfg->hooks[i].signature);
        free(cfg->hooks[i].return_spec);
    }
    for (size_t i = 0; i < cfg->kv_count; i++) {
        free(cfg->kv[i].section);
        free(cfg->kv[i].key);
        free(cfg->kv[i].value);
    }
    memset(cfg, 0, sizeof(*cfg));
}

const char *talos_config_get_value(const talos_config_t *cfg,
                                   const char *section, const char *key) {
    if (!cfg || !section || !key) return NULL;
    for (size_t i = 0; i < cfg->kv_count; i++) {
        if (strcmp(cfg->kv[i].section, section) == 0 &&
            strcmp(cfg->kv[i].key, key) == 0)
            return cfg->kv[i].value;
    }
    return NULL;
}

size_t talos_config_get_section(const talos_config_t *cfg, const char *section,
                                const talos_config_kv_t **out_items,
                                size_t max_items) {
    if (!cfg || !section || !out_items) return 0;
    *out_items = NULL;
    size_t count = 0;
    for (size_t i = 0; i < cfg->kv_count; i++) {
        if (strcmp(cfg->kv[i].section, section) != 0) continue;
        if (!*out_items) *out_items = &cfg->kv[i];
        count++;
        if (max_items > 0 && count >= max_items) break;
    }
    return count;
}
