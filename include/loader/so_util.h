#ifndef LOADER_SO_UTIL_H
#define LOADER_SO_UTIL_H

#include <elf.h>
#include <stddef.h>
#include <stdint.h>

#ifndef ABI_HIDDEN
#define ABI_HIDDEN __attribute__((visibility("hidden")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SO_MAX_RW_REGIONS 8
#define SO_MAX_DT_NEEDED  32

typedef struct {
    const char *symbol;
    uintptr_t   func;
} so_default_dynlib;

typedef struct {
    uintptr_t start;
    uintptr_t end;
} so_rw_region;

typedef struct so_module {
    struct so_module *next;

    char      name[256];
    uintptr_t load_base;       /* Reservation base (ELF vaddr 0 maps here for ET_DYN) */
    uintptr_t min_vaddr;
    size_t    map_size;

    void     (*init_func)(void);
    uintptr_t *init_array;
    size_t     init_array_count;
    void     (*fini_func)(void);
    uintptr_t *fini_array;
    size_t     fini_array_count;

    const Elf32_Sym *dynsym;
    size_t           num_dynsym;
    const char      *dynstr;
    size_t           dynstr_size;

    const Elf32_Rel *rel_dyn;
    size_t           rel_dyn_count;
    const Elf32_Rel *rel_plt;
    size_t           rel_plt_count;

    uintptr_t        exidx_start;
    int              exidx_count; /* Number of 8-byte __EIT_entry records */

    so_rw_region     rw_regions[SO_MAX_RW_REGIONS];
    size_t           rw_region_count;

    /* Per-page combined protection flags tracked for mprotect finalization */
    uint8_t         *page_prot;
    size_t           num_pages;

    char   dt_needed[SO_MAX_DT_NEEDED][128];
    size_t dt_needed_count;
} so_module;

/* Load / unload an ELF32 ARM shared library. */
int so_load(so_module *mod, const char *path, uintptr_t prefer_base);
void so_unload(so_module *mod);
int so_is_loaded_module(const void *handle);

/* Apply R_ARM_RELATIVE and internal relocations, then resolve external UND symbols. */
int so_relocate(so_module *mod);
int so_resolve(so_module *mod, const so_default_dynlib *dynlib, size_t num_dynlib, int strict);

/* Finalize mprotect page permissions, flush I-cache, and run DT_INIT + DT_INIT_ARRAY. */
int so_finalize_protections(so_module *mod);
void so_initialize(so_module *mod);

/* Look up an exported symbol inside a specific module or across all loaded modules. */
uintptr_t so_symbol(const so_module *mod, const char *symbol);
uintptr_t so_symbol_global(const char *symbol);
so_module *so_find_module(const char *soname_or_path);
so_module *so_first_module(void);

/* Runtime ARM/Thumb detour patching (for future IL2CPP/Unity hooks). */
void hook_arm(uintptr_t addr, uintptr_t dst);
void hook_thumb(uintptr_t addr, uintptr_t dst);
void hook_addr(uintptr_t addr, uintptr_t dst);

/* Exposes PT_ARM_EXIDX tables to __gnu_Unwind_Find_exidx. */
uintptr_t so_find_exidx(uintptr_t pc, int *pcount);

/* Read DT_NEEDED entries from an ELF32 file without loading it. */
int so_read_dt_needed(const char *path, char out_needed[][128],
                      size_t max_needed, size_t *out_count);

/* Topologically sort .so files by DT_NEEDED dependencies (Kahn's algorithm). */
int talos_sort_libs_by_deps(const char *lib_dir, char libs[][128], size_t count);

/* Master Talos Bionic/NDK/EGL/GLES symbol table accessors & runtime registration. */
const so_default_dynlib *talos_get_dynlib(size_t *out_count);
uintptr_t talos_lookup_dynlib(const char *name);
int talos_dynlib_register(const so_default_dynlib *entries, size_t count);

/* Dynamic dlsym interposer hooks (e.g., for il2cpp_init GC_add_roots registration). */
typedef uintptr_t (*so_dlsym_interposer_fn)(uintptr_t real_addr);
typedef uintptr_t (*so_gles_resolver_fn)(const char *symbol);
ABI_HIDDEN int abi_dlsym_register_interposer(const char *symbol, so_dlsym_interposer_fn fn);
ABI_HIDDEN void abi_dlsym_clear_interposers(void);
ABI_HIDDEN void abi_dlsym_set_gles_resolver(so_gles_resolver_fn fn);
ABI_HIDDEN void abi_dlsym_set_opensl_resolver(so_gles_resolver_fn fn);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_SO_UTIL_H */
