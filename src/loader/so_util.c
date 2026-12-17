#define _GNU_SOURCE
#include "loader/abi_functions.h"
#include "loader/so_util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef PT_ARM_EXIDX
#define PT_ARM_EXIDX 0x70000001u
#endif

#ifndef R_ARM_NONE
#define R_ARM_NONE 0
#endif
#ifndef R_ARM_ABS32
#define R_ARM_ABS32 2
#endif
#ifndef R_ARM_GLOB_DAT
#define R_ARM_GLOB_DAT 21
#endif
#ifndef R_ARM_JUMP_SLOT
#define R_ARM_JUMP_SLOT 22
#endif
#ifndef R_ARM_RELATIVE
#define R_ARM_RELATIVE 23
#endif
#ifndef R_ARM_IRELATIVE
#define R_ARM_IRELATIVE 160
#endif

#define PAGE_SZ 4096u
#define PAGE_ALIGN_DOWN(x) ((x) & ~((uintptr_t)(PAGE_SZ - 1u)))
#define PAGE_ALIGN_UP(x)   (((x) + (PAGE_SZ - 1u)) & ~((uintptr_t)(PAGE_SZ - 1u)))

static so_module *g_modules_head = NULL;
static so_module *g_modules_tail = NULL;

static int pread_exact(int fd, void *dst, size_t sz, off_t off) {
    uint8_t *p = (uint8_t *)dst;
    size_t done = 0;
    while (done < sz) {
        ssize_t n = pread(fd, p + done, sz - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static uint8_t elf_flags_to_prot(Elf32_Word flags) {
    uint8_t p = 0;
    if (flags & PF_R) p |= PROT_READ;
    if (flags & PF_W) p |= PROT_WRITE;
    if (flags & PF_X) p |= PROT_EXEC;
    return p;
}

static void register_module(so_module *mod) {
    mod->next = NULL;
    if (!g_modules_head) {
        g_modules_head = mod;
        g_modules_tail = mod;
    } else {
        g_modules_tail->next = mod;
        g_modules_tail = mod;
    }
}

static void unregister_module(so_module *mod) {
    so_module **pp = &g_modules_head;
    so_module *prev = NULL;
    while (*pp) {
        if (*pp == mod) {
            *pp = mod->next;
            if (g_modules_tail == mod) {
                g_modules_tail = prev;
            }
            mod->next = NULL;
            return;
        }
        prev = *pp;
        pp = &(*pp)->next;
    }
}

int so_is_loaded_module(const void *handle) {
    if (!handle) return 0;
    for (so_module *m = g_modules_head; m; m = m->next) {
        if (m == handle) {
            return 1;
        }
    }
    return 0;
}

void so_run_fini(so_module *mod) {
    /* Finalizers only run for modules that reached so_initialize(); clearing the
     * flag keeps repeated calls (e.g. so_unload after an explicit fini) idempotent. */
    if (!mod || !mod->initialized) return;
    mod->initialized = 0;
    if (mod->fini_array) {
        for (size_t i = mod->fini_array_count; i > 0; i--) {
            uintptr_t fn = mod->fini_array[i - 1];
            if (fn != 0 && fn != (uintptr_t)-1) {
                ((void (*)(void))fn)();
            }
        }
    }
    if (mod->fini_func) {
        mod->fini_func();
    }
}

void so_unload(so_module *mod) {
    if (!mod) return;
    /* Guest finalizers and DSO-scoped destructors must run while code is still mapped. */
    so_run_fini(mod);
    if (mod->map_size > 0 && mod->load_base != (uintptr_t)0) {
        uintptr_t map_lo = mod->load_base + mod->min_vaddr;
        abi_cxa_atexit_purge_range(map_lo, map_lo + mod->map_size);
    }
    unregister_module(mod);
    if (mod->map_size > 0 && mod->load_base != (uintptr_t)0) {
        void *base = (void *)(mod->load_base + mod->min_vaddr);
        munmap(base, mod->map_size);
    }
    free(mod->page_prot);
    memset(mod, 0, sizeof(*mod));
}

so_module *so_first_module(void) {
    return g_modules_head;
}

so_module *so_find_module(const char *soname_or_path) {
    if (!soname_or_path) {
        return NULL;
    }
    const char *base_req = strrchr(soname_or_path, '/');
    base_req = base_req ? base_req + 1 : soname_or_path;

    for (so_module *m = g_modules_head; m; m = m->next) {
        const char *base_m = strrchr(m->name, '/');
        base_m = base_m ? base_m + 1 : m->name;
        if (strcmp(m->name, soname_or_path) == 0 || strcmp(base_m, base_req) == 0) {
            return m;
        }
    }
    return NULL;
}

static size_t query_dynsym_count_from_sections(int fd, const Elf32_Ehdr *eh) {
    if (eh->e_shoff == 0 || eh->e_shnum == 0 || eh->e_shentsize != sizeof(Elf32_Shdr)) {
        return 0;
    }
    Elf32_Shdr *shdrs = (Elf32_Shdr *)calloc(eh->e_shnum, sizeof(Elf32_Shdr));
    if (!shdrs) {
        return 0;
    }
    size_t count = 0;
    if (pread_exact(fd, shdrs, eh->e_shnum * sizeof(Elf32_Shdr), (off_t)eh->e_shoff) == 0) {
        for (uint16_t i = 0; i < eh->e_shnum; i++) {
            if (shdrs[i].sh_type == SHT_DYNSYM && shdrs[i].sh_entsize == sizeof(Elf32_Sym)) {
                count = shdrs[i].sh_size / sizeof(Elf32_Sym);
                break;
            }
        }
    }
    free(shdrs);
    return count;
}

int so_load(so_module *mod, const char *path, uintptr_t prefer_base) {
    if (!mod || !path) {
        return -1;
    }
    memset(mod, 0, sizeof(*mod));
    snprintf(mod->name, sizeof(mod->name), "%s", path);

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "[so_load] Failed to open %s: %s\n", path, strerror(errno));
        return -1;
    }

    Elf32_Ehdr eh;
    if (pread_exact(fd, &eh, sizeof(eh), 0) != 0) {
        fprintf(stderr, "[so_load] Failed to read ELF header: %s\n", path);
        close(fd);
        return -1;
    }
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
        eh.e_ident[EI_CLASS] != ELFCLASS32 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB ||
        eh.e_machine != EM_ARM) {
        fprintf(stderr, "[so_load] Unsupported ELF format (expected ELF32 ARM LE): %s\n", path);
        close(fd);
        return -1;
    }

    if (eh.e_phnum == 0 || eh.e_phentsize != sizeof(Elf32_Phdr)) {
        fprintf(stderr, "[so_load] Invalid program header table in %s\n", path);
        close(fd);
        return -1;
    }

    Elf32_Phdr *phdrs = (Elf32_Phdr *)calloc(eh.e_phnum, sizeof(Elf32_Phdr));
    if (!phdrs || pread_exact(fd, phdrs, eh.e_phnum * sizeof(Elf32_Phdr), (off_t)eh.e_phoff) != 0) {
        fprintf(stderr, "[so_load] Failed to read program headers: %s\n", path);
        free(phdrs);
        close(fd);
        return -1;
    }

    uintptr_t min_va = UINTPTR_MAX;
    uintptr_t max_va = 0;
    const Elf32_Phdr *dyn_phdr = NULL;
    const Elf32_Phdr *exidx_phdr = NULL;

    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        if (phdrs[i].p_type == PT_LOAD) {
            if (phdrs[i].p_filesz > phdrs[i].p_memsz ||
                phdrs[i].p_vaddr > UINTPTR_MAX - phdrs[i].p_memsz) {
                fprintf(stderr, "[so_load] Invalid PT_LOAD bounds in %s\n", path);
                free(phdrs);
                close(fd);
                return -1;
            }
            uintptr_t s = PAGE_ALIGN_DOWN(phdrs[i].p_vaddr);
            uintptr_t e = PAGE_ALIGN_UP(phdrs[i].p_vaddr + phdrs[i].p_memsz);
            if (e < s) {
                free(phdrs);
                close(fd);
                return -1;
            }
            if (s < min_va) min_va = s;
            if (e > max_va) max_va = e;
        } else if (phdrs[i].p_type == PT_DYNAMIC) {
            dyn_phdr = &phdrs[i];
        } else if (phdrs[i].p_type == PT_ARM_EXIDX) {
            exidx_phdr = &phdrs[i];
        }
    }

    if (min_va >= max_va || !dyn_phdr) {
        fprintf(stderr, "[so_load] Missing PT_LOAD or PT_DYNAMIC in %s\n", path);
        free(phdrs);
        close(fd);
        return -1;
    }

    size_t map_size = (size_t)(max_va - min_va);
    void *mapped = mmap((void *)prefer_base, map_size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped == MAP_FAILED) {
        fprintf(stderr, "[so_load] mmap(%zu) failed for %s: %s\n", map_size, path, strerror(errno));
        free(phdrs);
        close(fd);
        return -1;
    }

    mod->min_vaddr = min_va;
    mod->map_size = map_size;
    mod->load_base = (uintptr_t)mapped - min_va;
    mod->num_pages = map_size / PAGE_SZ;
    mod->page_prot = (uint8_t *)calloc(mod->num_pages, sizeof(uint8_t));
    if (!mod->page_prot) {
        munmap(mapped, map_size);
        free(phdrs);
        close(fd);
        memset(mod, 0, sizeof(*mod));
        return -1;
    }

    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        if (phdrs[i].p_type != PT_LOAD) {
            continue;
        }
        if (phdrs[i].p_filesz > 0) {
            void *seg_dst = (void *)(mod->load_base + phdrs[i].p_vaddr);
            if (pread_exact(fd, seg_dst, phdrs[i].p_filesz, (off_t)phdrs[i].p_offset) != 0) {
                fprintf(stderr, "[so_load] Failed reading PT_LOAD segment %u in %s\n", i, path);
                free(mod->page_prot);
                munmap(mapped, map_size);
                free(phdrs);
                close(fd);
                memset(mod, 0, sizeof(*mod));
                return -1;
            }
        }
        uint8_t prot = elf_flags_to_prot(phdrs[i].p_flags);
        uintptr_t p_start = PAGE_ALIGN_DOWN(phdrs[i].p_vaddr);
        uintptr_t p_end = PAGE_ALIGN_UP(phdrs[i].p_vaddr + phdrs[i].p_memsz);
        for (uintptr_t va = p_start; va < p_end; va += PAGE_SZ) {
            size_t idx = (size_t)((va - min_va) / PAGE_SZ);
            if (idx < mod->num_pages) {
                mod->page_prot[idx] |= prot;
            }
        }
        if ((phdrs[i].p_flags & PF_W) && mod->rw_region_count < SO_MAX_RW_REGIONS) {
            mod->rw_regions[mod->rw_region_count].start = mod->load_base + phdrs[i].p_vaddr;
            mod->rw_regions[mod->rw_region_count].end = mod->load_base + phdrs[i].p_vaddr + phdrs[i].p_memsz;
            mod->rw_region_count++;
        }
    }

    if (exidx_phdr && exidx_phdr->p_memsz >= 8) {
        mod->exidx_start = mod->load_base + exidx_phdr->p_vaddr;
        mod->exidx_count = (int)(exidx_phdr->p_memsz / 8u);
    }

    size_t sh_dynsym_count = query_dynsym_count_from_sections(fd, &eh);
    close(fd);
    free(phdrs);

    size_t dyn_max = dyn_phdr->p_memsz / sizeof(Elf32_Dyn);
    if (dyn_phdr->p_vaddr < min_va || dyn_phdr->p_vaddr > max_va ||
        dyn_phdr->p_memsz > max_va - dyn_phdr->p_vaddr) {
        fprintf(stderr, "[so_load] PT_DYNAMIC out of bounds in %s\n", path);
        goto load_fail;
    }
    const Elf32_Dyn *dyn = (const Elf32_Dyn *)(mod->load_base + dyn_phdr->p_vaddr);
    size_t rel_sz = 0, jmprel_sz = 0, init_arr_sz = 0, fini_arr_sz = 0;
    const uint32_t *dt_hash = NULL;
    uintptr_t dynstr_va = 0, dynsym_va = 0, dt_hash_va = 0;
    uintptr_t rel_va = 0, jmprel_va = 0, init_arr_va = 0, fini_arr_va = 0;
    uint32_t needed_offs[SO_MAX_DT_NEEDED];
    size_t needed_cnt = 0;

    for (size_t i = 0; i < dyn_max && dyn[i].d_tag != DT_NULL; i++) {
        uintptr_t dptr = dyn[i].d_un.d_ptr;
        int valid_va = (dptr >= min_va && dptr < max_va);
        switch (dyn[i].d_tag) {
            case DT_STRTAB:
                if (valid_va) { mod->dynstr = (const char *)(mod->load_base + dptr); dynstr_va = dptr; }
                break;
            case DT_STRSZ:        mod->dynstr_size = dyn[i].d_un.d_val; break;
            case DT_SYMTAB:
                if (valid_va) { mod->dynsym = (const Elf32_Sym *)(mod->load_base + dptr); dynsym_va = dptr; }
                break;
            case DT_HASH:
                if (valid_va) { dt_hash = (const uint32_t *)(mod->load_base + dptr); dt_hash_va = dptr; }
                break;
            case DT_REL:
                if (valid_va) { mod->rel_dyn = (const Elf32_Rel *)(mod->load_base + dptr); rel_va = dptr; }
                break;
            case DT_RELSZ:        rel_sz = dyn[i].d_un.d_val; break;
            case DT_JMPREL:
                if (valid_va) { mod->rel_plt = (const Elf32_Rel *)(mod->load_base + dptr); jmprel_va = dptr; }
                break;
            case DT_PLTRELSZ:     jmprel_sz = dyn[i].d_un.d_val; break;
            case DT_INIT:
                if (dptr != 0 && valid_va) mod->init_func = (void (*)(void))(mod->load_base + dptr);
                break;
            case DT_INIT_ARRAY:
                if (valid_va) { mod->init_array = (uintptr_t *)(mod->load_base + dptr); init_arr_va = dptr; }
                break;
            case DT_INIT_ARRAYSZ: init_arr_sz = dyn[i].d_un.d_val; break;
            case DT_FINI:
                if (dptr != 0 && valid_va) mod->fini_func = (void (*)(void))(mod->load_base + dptr);
                break;
            case DT_FINI_ARRAY:
                if (valid_va) { mod->fini_array = (uintptr_t *)(mod->load_base + dptr); fini_arr_va = dptr; }
                break;
            case DT_FINI_ARRAYSZ: fini_arr_sz = dyn[i].d_un.d_val; break;
            case DT_NEEDED:
                if (needed_cnt < SO_MAX_DT_NEEDED) needed_offs[needed_cnt++] = (uint32_t)dyn[i].d_un.d_val;
                break;
            default: break;
        }
    }

    /* Bound each dynamic table against the mapped image before deriving entry
     * counts; unchecked DT_*SZ values would drive out-of-bounds reads in
     * relocation, init/fini, and symbol-table walks. */
    if ((rel_sz > 0 && (!mod->rel_dyn || rel_sz > (size_t)(max_va - rel_va))) ||
        (jmprel_sz > 0 && (!mod->rel_plt || jmprel_sz > (size_t)(max_va - jmprel_va))) ||
        (init_arr_sz > 0 && (!mod->init_array || init_arr_sz > (size_t)(max_va - init_arr_va))) ||
        (fini_arr_sz > 0 && (!mod->fini_array || fini_arr_sz > (size_t)(max_va - fini_arr_va)))) {
        fprintf(stderr, "[so_load] Dynamic table size out of bounds in %s\n", path);
        goto load_fail;
    }

    if (mod->dynstr) {
        if (mod->dynstr_size == 0 ||
            mod->dynstr_size > (size_t)(max_va - dynstr_va)) {
            fprintf(stderr, "[so_load] Invalid DT_STRTAB/DT_STRSZ in %s\n", path);
            goto load_fail;
        }
    } else if (mod->dynstr_size > 0) {
        fprintf(stderr, "[so_load] DT_STRSZ without valid DT_STRTAB in %s\n", path);
        goto load_fail;
    }

    mod->rel_dyn_count = rel_sz / sizeof(Elf32_Rel);
    mod->rel_plt_count = jmprel_sz / sizeof(Elf32_Rel);
    mod->init_array_count = init_arr_sz / sizeof(uintptr_t);
    mod->fini_array_count = fini_arr_sz / sizeof(uintptr_t);
    if (dt_hash) {
        if ((size_t)(max_va - dt_hash_va) < 2u * sizeof(uint32_t)) {
            fprintf(stderr, "[so_load] DT_HASH header out of bounds in %s\n", path);
            goto load_fail;
        }
        if (!mod->dynsym) {
            fprintf(stderr, "[so_load] DT_HASH without valid DT_SYMTAB in %s\n", path);
            goto load_fail;
        }
        uint32_t nchain = dt_hash[1]; /* nchain equals number of symbols in .dynsym */
        if (nchain > (size_t)(max_va - dynsym_va) / sizeof(Elf32_Sym)) {
            fprintf(stderr, "[so_load] DT_HASH nchain %u out of bounds in %s\n", nchain, path);
            goto load_fail;
        }
        mod->num_dynsym = nchain;
    } else if (mod->dynsym) {
        if (sh_dynsym_count > (size_t)(max_va - dynsym_va) / sizeof(Elf32_Sym)) {
            fprintf(stderr, "[so_load] DT_SYMTAB size out of bounds in %s\n", path);
            goto load_fail;
        }
        mod->num_dynsym = sh_dynsym_count;
    } else {
        mod->num_dynsym = 0;
    }

    if (mod->dynstr && mod->dynstr_size > 0) {
        for (size_t i = 0; i < needed_cnt && mod->dt_needed_count < SO_MAX_DT_NEEDED; i++) {
            uint32_t off = needed_offs[i];
            if (off < mod->dynstr_size) {
                size_t max_len = mod->dynstr_size - off;
                size_t slen = strnlen(mod->dynstr + off, max_len);
                if (slen > 0 && slen < 128) {
                    memcpy(mod->dt_needed[mod->dt_needed_count], mod->dynstr + off, slen);
                    mod->dt_needed[mod->dt_needed_count][slen] = '\0';
                    mod->dt_needed_count++;
                }
            }
        }
    }

    register_module(mod);
    return 0;

load_fail:
    munmap(mapped, map_size);
    free(mod->page_prot);
    memset(mod, 0, sizeof(*mod));
    return -1;
}

static int apply_rel_table(so_module *mod, const Elf32_Rel *rels, size_t count,
                           int pass_relative_only,
                           const so_default_dynlib *dynlib, size_t num_dynlib, int strict) {
    for (size_t i = 0; i < count; i++) {
        uint32_t type = ELF32_R_TYPE(rels[i].r_info);
        uint32_t sym_idx = ELF32_R_SYM(rels[i].r_info);
        uint32_t r_offset = rels[i].r_offset;
        if (r_offset < mod->min_vaddr || mod->map_size < sizeof(uintptr_t) ||
            (size_t)(r_offset - mod->min_vaddr) > mod->map_size - sizeof(uintptr_t)) {
            fprintf(stderr, "[so_reloc] r_offset 0x%x out of bounds in %s\n", r_offset, mod->name);
            return -1;
        }
        uintptr_t *target = (uintptr_t *)(mod->load_base + r_offset);

        if (pass_relative_only) {
            if (type == R_ARM_NONE) {
                continue;
            }
            if (type == R_ARM_RELATIVE) {
                *target += mod->load_base;
            } else if (type == R_ARM_IRELATIVE) {
                fprintf(stderr, "[so_relocate] Unsupported R_ARM_IRELATIVE in %s\n", mod->name);
                return -1;
            }
            continue;
        }

        if (type == R_ARM_NONE || type == R_ARM_RELATIVE) {
            continue;
        }
        if (type != R_ARM_ABS32 && type != R_ARM_GLOB_DAT && type != R_ARM_JUMP_SLOT) {
            fprintf(stderr, "[so_resolve] Unsupported relocation type %u in %s\n", type, mod->name);
            return -1;
        }

        if (!mod->dynsym || !mod->dynstr || sym_idx == 0 ||
            mod->num_dynsym == 0 || sym_idx >= mod->num_dynsym) {
            fprintf(stderr, "[so_resolve] Invalid symbol index %u in %s\n", sym_idx, mod->name);
            return -1;
        }

        const Elf32_Sym *sym = &mod->dynsym[sym_idx];
        if (sym->st_name >= mod->dynstr_size) {
            fprintf(stderr, "[so_resolve] Invalid st_name %u in %s\n", sym->st_name, mod->name);
            return -1;
        }
        const char *sym_name = mod->dynstr + sym->st_name;
        uintptr_t resolved = 0;
        int found = 0;

        if (sym->st_shndx != SHN_UNDEF) {
            resolved = mod->load_base + sym->st_value;
            found = 1;
        } else {
            if (strcmp(sym_name, "__exidx_start") == 0 && mod->exidx_start != 0) {
                resolved = mod->exidx_start;
                found = 1;
            } else if (strcmp(sym_name, "__exidx_end") == 0 && mod->exidx_start != 0) {
                resolved = mod->exidx_start + (uintptr_t)mod->exidx_count * 8u;
                found = 1;
            }
            if (!found) {
                for (size_t j = 0; j < num_dynlib; j++) {
                    if (strcmp(dynlib[j].symbol, sym_name) == 0) {
                        resolved = dynlib[j].func;
                        found = 1;
                        break;
                    }
                }
            }
            if (!found) {
                uintptr_t guest_sym = so_symbol_global(sym_name);
                if (guest_sym != 0) {
                    resolved = guest_sym;
                    found = 1;
                }
            }
            if (!found) {
                uintptr_t ext_sym = abi_dlsym_lookup_external(sym_name);
                if (ext_sym != 0) {
                    resolved = ext_sym;
                    found = 1;
                }
            }
        }

        if (!found) {
            if (ELF32_ST_BIND(sym->st_info) == STB_WEAK) {
                resolved = 0;
            } else {
                fprintf(stderr, "[so_resolve] UNRESOLVED symbol in %s: %s (rel type %u)\n",
                        mod->name, sym_name, type);
                if (strict) {
                    return -1;
                }
                continue;
            }
        }

        if (type == R_ARM_ABS32) {
            *target = resolved + *target;
        } else {
            *target = resolved;
        }
    }
    return 0;
}

int so_relocate(so_module *mod) {
    if (!mod) return -1;
    if (apply_rel_table(mod, mod->rel_dyn, mod->rel_dyn_count, 1, NULL, 0, 1) != 0) {
        return -1;
    }
    if (apply_rel_table(mod, mod->rel_plt, mod->rel_plt_count, 1, NULL, 0, 1) != 0) {
        return -1;
    }
    return 0;
}

int so_resolve(so_module *mod, const so_default_dynlib *dynlib, size_t num_dynlib, int strict) {
    if (!mod) return -1;
    if (apply_rel_table(mod, mod->rel_dyn, mod->rel_dyn_count, 0, dynlib, num_dynlib, strict) != 0) {
        return -1;
    }
    if (apply_rel_table(mod, mod->rel_plt, mod->rel_plt_count, 0, dynlib, num_dynlib, strict) != 0) {
        return -1;
    }
    return 0;
}

int so_finalize_protections(so_module *mod) {
    if (!mod || !mod->page_prot) return -1;
    for (size_t i = 0; i < mod->num_pages; i++) {
        uintptr_t addr = mod->load_base + mod->min_vaddr + i * PAGE_SZ;
        int prot = mod->page_prot[i] ? (int)mod->page_prot[i] : PROT_NONE;
        if (mprotect((void *)addr, PAGE_SZ, prot) != 0) {
            fprintf(stderr, "[so_finalize] mprotect(%p, 0x%x) failed: %s\n",
                    (void *)addr, prot, strerror(errno));
            return -1;
        }
        if (prot & PROT_EXEC) {
            __builtin___clear_cache((char *)addr, (char *)(addr + PAGE_SZ));
        }
    }
    return 0;
}

void so_initialize(so_module *mod) {
    if (!mod) return;
    int trace = getenv("SO_TRACE") != NULL;
    if (mod->init_func) {
        if (trace) {
            fprintf(stderr, "[so_init] %s DT_INIT=0x%lx (off=0x%lx)\n",
                    mod->name, (unsigned long)mod->init_func,
                    (unsigned long)((uintptr_t)mod->init_func - mod->load_base));
        }
        mod->init_func();
    }
    for (size_t i = 0; i < mod->init_array_count; i++) {
        uintptr_t fn = mod->init_array[i];
        if (fn != 0 && fn != (uintptr_t)-1) {
            if (trace) {
                fprintf(stderr, "[so_init] %s init_array[%zu/%zu]=0x%lx (off=0x%lx)\n",
                        mod->name, i, mod->init_array_count,
                        (unsigned long)fn, (unsigned long)(fn - mod->load_base));
            }
            ((void (*)(void))fn)();
        }
    }
    mod->initialized = 1;
}

uintptr_t so_symbol(const so_module *mod, const char *symbol) {
    if (!mod || !symbol || !mod->dynsym || !mod->dynstr) {
        return 0;
    }
    for (size_t i = 0; i < mod->num_dynsym; i++) {
        const Elf32_Sym *s = &mod->dynsym[i];
        if (s->st_shndx == SHN_UNDEF || s->st_name == 0 ||
            ELF32_ST_BIND(s->st_info) == STB_LOCAL ||
            s->st_name >= mod->dynstr_size) {
            continue;
        }
        if (strcmp(mod->dynstr + s->st_name, symbol) == 0) {
            return mod->load_base + s->st_value;
        }
    }
    return 0;
}

uintptr_t so_symbol_global(const char *symbol) {
    for (so_module *m = g_modules_head; m; m = m->next) {
        uintptr_t addr = so_symbol(m, symbol);
        if (addr != 0) {
            return addr;
        }
    }
    return 0;
}

uintptr_t so_find_exidx(uintptr_t pc, int *pcount) {
    for (so_module *m = g_modules_head; m; m = m->next) {
        uintptr_t start = m->load_base + m->min_vaddr;
        uintptr_t end = start + m->map_size;
        if (pc >= start && pc < end && m->exidx_start && m->exidx_count > 0) {
            if (pcount) {
                *pcount = m->exidx_count;
            }
            return m->exidx_start;
        }
    }
    return 0;
}

int so_read_dt_needed(const char *path, char out_needed[][128],
                      size_t max_needed, size_t *out_count) {
    if (!path || !out_needed || !out_count) return -1;
    *out_count = 0;

    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;

    Elf32_Ehdr eh;
    if (pread_exact(fd, &eh, sizeof(eh), 0) != 0 ||
        memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
        eh.e_ident[EI_CLASS] != ELFCLASS32) {
        close(fd);
        return -1;
    }

    Elf32_Phdr *phdrs = (Elf32_Phdr *)calloc(eh.e_phnum, sizeof(Elf32_Phdr));
    if (!phdrs) { close(fd); return -1; }
    if (pread_exact(fd, phdrs, eh.e_phnum * sizeof(Elf32_Phdr), (off_t)eh.e_phoff) != 0) {
        free(phdrs); close(fd); return -1;
    }

    const Elf32_Phdr *dyn_phdr = NULL;
    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        if (phdrs[i].p_type == PT_DYNAMIC) { dyn_phdr = &phdrs[i]; break; }
    }
    if (!dyn_phdr) { free(phdrs); close(fd); return -1; }

    size_t dyn_count = dyn_phdr->p_filesz / sizeof(Elf32_Dyn);
    Elf32_Dyn *dyns = (Elf32_Dyn *)calloc(dyn_count > 0 ? dyn_count : 1, sizeof(Elf32_Dyn));
    if (!dyns) { free(phdrs); close(fd); return -1; }
    if (pread_exact(fd, dyns, dyn_phdr->p_filesz, (off_t)dyn_phdr->p_offset) != 0) {
        free(dyns); free(phdrs); close(fd); return -1;
    }

    uint32_t strtab_vaddr = 0;
    uint32_t strsz = 0;
    uint32_t needed_offs[SO_MAX_DT_NEEDED];
    size_t needed_cnt = 0;

    for (size_t i = 0; i < dyn_count && dyns[i].d_tag != DT_NULL; i++) {
        switch (dyns[i].d_tag) {
            case DT_STRTAB: strtab_vaddr = dyns[i].d_un.d_ptr; break;
            case DT_STRSZ:  strsz = (uint32_t)dyns[i].d_un.d_val; break;
            case DT_NEEDED: if (needed_cnt < SO_MAX_DT_NEEDED && needed_cnt < max_needed)
                                needed_offs[needed_cnt++] = (uint32_t)dyns[i].d_un.d_val;
                            break;
            default: break;
        }
    }

    if (needed_cnt == 0 || strtab_vaddr == 0 || strsz == 0) {
        free(dyns); free(phdrs); close(fd); return 0;
    }

    /* Convert strtab vaddr to file offset via PT_LOAD segments */
    off_t strtab_file_off = -1;
    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        if (phdrs[i].p_type != PT_LOAD) continue;
        if (strtab_vaddr >= phdrs[i].p_vaddr &&
            strtab_vaddr < phdrs[i].p_vaddr + phdrs[i].p_filesz) {
            strtab_file_off = (off_t)(phdrs[i].p_offset + (strtab_vaddr - phdrs[i].p_vaddr));
            break;
        }
    }

    if (strtab_file_off < 0) {
        free(dyns); free(phdrs); close(fd); return -1;
    }

    char *strtab = (char *)malloc(strsz);
    if (!strtab) { free(dyns); free(phdrs); close(fd); return -1; }
    if (pread_exact(fd, strtab, strsz, strtab_file_off) != 0) {
        free(strtab); free(dyns); free(phdrs); close(fd); return -1;
    }

    for (size_t i = 0; i < needed_cnt; i++) {
        uint32_t off = needed_offs[i];
        if (off < strsz) {
            size_t slen = strnlen(strtab + off, strsz - off);
            if (slen > 0 && slen < 128) {
                memcpy(out_needed[*out_count], strtab + off, slen);
                out_needed[*out_count][slen] = '\0';
                (*out_count)++;
            }
        }
    }

    free(strtab);
    free(dyns);
    free(phdrs);
    close(fd);
    return 0;
}

static const char *const k_system_libs[] = {
    "libc.so", "libm.so", "libdl.so", "libpthread.so", "liblog.so",
    "libz.so", "libandroid.so", "libEGL.so", "libGLESv1_CM.so",
    "libGLESv2.so", "libGLESv3.so", "libOpenSLES.so", "libstdc++.so",
    "libjnigraphics.so", "libmediandk.so", "libvulkan.so", NULL
};

static int is_system_lib(const char *name) {
    for (int i = 0; k_system_libs[i]; i++) {
        if (strcmp(name, k_system_libs[i]) == 0) return 1;
    }
    return 0;
}

static int canonical_priority(const char *name) {
    if (strcmp(name, "libmain.so") == 0) return 0;
    if (strcmp(name, "libunity.so") == 0) return 1;
    if (strcmp(name, "libil2cpp.so") == 0) return 2;
    return 3;
}

int talos_sort_libs_by_deps(const char *lib_dir, char libs[][128], size_t count) {
    if (!libs || count <= 1) return 0;

    #define SORT_MAX_LIBS 32
    if (count > SORT_MAX_LIBS) {
        fprintf(stderr, "[SO] Error: %zu libraries exceed DT_NEEDED sort limit (%d); leaving order unchanged\n",
                count, SORT_MAX_LIBS);
        return -1;
    }

    /* Read DT_NEEDED for each lib; heap scratch keeps the stack frame small. */
    char (*needed)[SO_MAX_DT_NEEDED][128] = calloc(count, sizeof(*needed));
    char (*sorted)[128] = calloc(count, sizeof(*sorted));
    if (!needed || !sorted) {
        fprintf(stderr, "[SO] Error: out of memory sorting %zu libraries by DT_NEEDED\n", count);
        free(sorted);
        free(needed);
        return -1;
    }
    size_t needed_counts[SORT_MAX_LIBS];
    memset(needed_counts, 0, sizeof(needed_counts));

    for (size_t i = 0; i < count; i++) {
        char pathbuf[1024];
        const char *path = libs[i];
        if (lib_dir && lib_dir[0] && !strchr(libs[i], '/')) {
            size_t dl = strlen(lib_dir);
            size_t nl = strlen(libs[i]);
            if (dl + 1 + nl < sizeof(pathbuf)) {
                memcpy(pathbuf, lib_dir, dl);
                pathbuf[dl] = '/';
                memcpy(pathbuf + dl + 1, libs[i], nl);
                pathbuf[dl + 1 + nl] = '\0';
                path = pathbuf;
            }
        }
        so_read_dt_needed(path, needed[i], SO_MAX_DT_NEEDED, &needed_counts[i]);
    }

    /* Build adjacency: edge from dep -> lib (dep must come before lib) */
    size_t indegree[SORT_MAX_LIBS];
    memset(indegree, 0, sizeof(indegree));

    for (size_t lib = 0; lib < count; lib++) {
        for (size_t n = 0; n < needed_counts[lib]; n++) {
            if (is_system_lib(needed[lib][n])) continue;
            for (size_t dep = 0; dep < count; dep++) {
                if (dep == lib) continue;
                /* Extract basename from libs[dep] for comparison */
                const char *base = strrchr(libs[dep], '/');
                base = base ? base + 1 : libs[dep];
                if (strcmp(base, needed[lib][n]) == 0) {
                    indegree[lib]++;
                    break;
                }
            }
        }
    }

    /* Kahn's algorithm with canonical priority tie-breaking */
    size_t sorted_count = 0;
    int visited[SORT_MAX_LIBS];
    memset(visited, 0, sizeof(visited));

    while (sorted_count < count) {
        int best = -1;
        int best_pri = 999;
        for (size_t i = 0; i < count; i++) {
            if (visited[i]) continue;
            if (indegree[i] != 0) continue;
            const char *base = strrchr(libs[i], '/');
            base = base ? base + 1 : libs[i];
            int pri = canonical_priority(base);
            const char *best_base = NULL;
            if (best >= 0) {
                best_base = strrchr(libs[best], '/');
                best_base = best_base ? best_base + 1 : libs[best];
            }
            if (pri < best_pri ||
                (pri == best_pri && (best < 0 || strcmp(base, best_base) < 0))) {
                best = (int)i;
                best_pri = pri;
            }
        }

        if (best < 0) {
            /* Cycle detected: append remaining in input order */
            fprintf(stderr, "[SO] Warning: DT_NEEDED cycle detected; appending remaining %zu lib(s) in input order\n",
                    count - sorted_count);
            for (size_t i = 0; i < count; i++) {
                if (!visited[i]) {
                    strncpy(sorted[sorted_count], libs[i], 127);
                    sorted[sorted_count][127] = '\0';
                    sorted_count++;
                    visited[i] = 1;
                }
            }
            break;
        }

        visited[best] = 1;
        strncpy(sorted[sorted_count], libs[best], 127);
        sorted[sorted_count][127] = '\0';
        sorted_count++;

        /* Decrease indegree for libs that depend on 'best' */
        const char *best_base = strrchr(libs[best], '/');
        best_base = best_base ? best_base + 1 : libs[best];
        for (size_t lib = 0; lib < count; lib++) {
            if (visited[lib]) continue;
            for (size_t n = 0; n < needed_counts[lib]; n++) {
                if (strcmp(needed[lib][n], best_base) == 0) {
                    indegree[lib]--;
                    break;
                }
            }
        }
    }

    memcpy(libs, sorted, count * 128);
    free(sorted);
    free(needed);
    return 0;
}
