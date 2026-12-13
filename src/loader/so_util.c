#define _GNU_SOURCE
#include "loader/abi_functions.h"
#include "loader/so_util.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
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

void so_unload(so_module *mod) {
    if (!mod) return;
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
    if (dyn_phdr->p_vaddr < min_va || dyn_phdr->p_vaddr + dyn_phdr->p_memsz > max_va) {
        munmap(mapped, map_size);
        free(mod->page_prot);
        memset(mod, 0, sizeof(*mod));
        return -1;
    }
    const Elf32_Dyn *dyn = (const Elf32_Dyn *)(mod->load_base + dyn_phdr->p_vaddr);
    size_t rel_sz = 0, jmprel_sz = 0, init_arr_sz = 0, fini_arr_sz = 0;
    const uint32_t *dt_hash = NULL;

    for (size_t i = 0; i < dyn_max && dyn[i].d_tag != DT_NULL; i++) {
        uintptr_t dptr = dyn[i].d_un.d_ptr;
        int valid_va = (dptr >= min_va && dptr < max_va);
        switch (dyn[i].d_tag) {
            case DT_STRTAB:       if (valid_va) mod->dynstr = (const char *)(mod->load_base + dptr); break;
            case DT_STRSZ:        mod->dynstr_size = dyn[i].d_un.d_val; break;
            case DT_SYMTAB:       if (valid_va) mod->dynsym = (const Elf32_Sym *)(mod->load_base + dptr); break;
            case DT_HASH:         if (valid_va) dt_hash = (const uint32_t *)(mod->load_base + dptr); break;
            case DT_REL:          if (valid_va) mod->rel_dyn = (const Elf32_Rel *)(mod->load_base + dptr); break;
            case DT_RELSZ:        rel_sz = dyn[i].d_un.d_val; break;
            case DT_JMPREL:       if (valid_va) mod->rel_plt = (const Elf32_Rel *)(mod->load_base + dptr); break;
            case DT_PLTRELSZ:     jmprel_sz = dyn[i].d_un.d_val; break;
            case DT_INIT:         if (dptr != 0 && valid_va) mod->init_func = (void (*)(void))(mod->load_base + dptr); break;
            case DT_INIT_ARRAY:   if (valid_va) mod->init_array = (uintptr_t *)(mod->load_base + dptr); break;
            case DT_INIT_ARRAYSZ: init_arr_sz = dyn[i].d_un.d_val; break;
            case DT_FINI:         if (dptr != 0 && valid_va) mod->fini_func = (void (*)(void))(mod->load_base + dptr); break;
            case DT_FINI_ARRAY:   if (valid_va) mod->fini_array = (uintptr_t *)(mod->load_base + dptr); break;
            case DT_FINI_ARRAYSZ: fini_arr_sz = dyn[i].d_un.d_val; break;
            default: break;
        }
    }

    mod->rel_dyn_count = rel_sz / sizeof(Elf32_Rel);
    mod->rel_plt_count = jmprel_sz / sizeof(Elf32_Rel);
    mod->init_array_count = init_arr_sz / sizeof(uintptr_t);
    mod->fini_array_count = fini_arr_sz / sizeof(uintptr_t);
    if (dt_hash) {
        mod->num_dynsym = dt_hash[1]; /* nchain equals number of symbols in .dynsym */
    } else {
        mod->num_dynsym = sh_dynsym_count;
    }

    register_module(mod);
    return 0;
}

static int apply_rel_table(so_module *mod, const Elf32_Rel *rels, size_t count,
                           int pass_relative_only,
                           const so_default_dynlib *dynlib, size_t num_dynlib, int strict) {
    for (size_t i = 0; i < count; i++) {
        uint32_t type = ELF32_R_TYPE(rels[i].r_info);
        uint32_t sym_idx = ELF32_R_SYM(rels[i].r_info);
        if (rels[i].r_offset < mod->min_vaddr ||
            rels[i].r_offset + sizeof(uintptr_t) > mod->min_vaddr + mod->map_size) {
            fprintf(stderr, "[so_reloc] r_offset 0x%x out of bounds in %s\n", rels[i].r_offset, mod->name);
            return -1;
        }
        uintptr_t *target = (uintptr_t *)(mod->load_base + rels[i].r_offset);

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
            (mod->num_dynsym > 0 && sym_idx >= mod->num_dynsym)) {
            fprintf(stderr, "[so_resolve] Invalid symbol index %u in %s\n", sym_idx, mod->name);
            return -1;
        }

        const Elf32_Sym *sym = &mod->dynsym[sym_idx];
        if (mod->dynstr_size > 0 && sym->st_name >= mod->dynstr_size) {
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
}

uintptr_t so_symbol(const so_module *mod, const char *symbol) {
    if (!mod || !symbol || !mod->dynsym || !mod->dynstr) {
        return 0;
    }
    for (size_t i = 0; i < mod->num_dynsym; i++) {
        const Elf32_Sym *s = &mod->dynsym[i];
        if (s->st_shndx == SHN_UNDEF || s->st_name == 0 ||
            ELF32_ST_BIND(s->st_info) == STB_LOCAL ||
            (mod->dynstr_size > 0 && s->st_name >= mod->dynstr_size)) {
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

void hook_arm(uintptr_t addr, uintptr_t dst) {
#if defined(__arm__)
    uintptr_t page = PAGE_ALIGN_DOWN(addr);
    size_t span = (PAGE_ALIGN_UP(addr + 8u) > page + PAGE_SZ) ? (2u * PAGE_SZ) : PAGE_SZ;
    mprotect((void *)page, span, PROT_READ | PROT_WRITE | PROT_EXEC);
    uint32_t *p = (uint32_t *)addr;
    p[0] = 0xE51FF004u; /* ldr pc, [pc, #-4] */
    p[1] = (uint32_t)dst;
    __builtin___clear_cache((char *)addr, (char *)(addr + 8u));
#else
    (void)addr;
    (void)dst;
#endif
}

void hook_thumb(uintptr_t addr, uintptr_t dst) {
#if defined(__arm__)
    uintptr_t raw = addr & ~(uintptr_t)1u;
    uintptr_t page = PAGE_ALIGN_DOWN(raw);
    size_t span = (PAGE_ALIGN_UP(raw + 12u) > page + PAGE_SZ) ? (2u * PAGE_SZ) : PAGE_SZ;
    mprotect((void *)page, span, PROT_READ | PROT_WRITE | PROT_EXEC);
    uint16_t *p = (uint16_t *)raw;
    if (raw & 2u) {
        *p++ = 0xBF00u; /* Thumb nop for 4-byte literal alignment */
    }
    p[0] = 0xF8DFu; /* ldr.w pc, [pc] */
    p[1] = 0xF000u;
    p[2] = (uint16_t)(dst & 0xFFFFu);
    p[3] = (uint16_t)(dst >> 16);
    __builtin___clear_cache((char *)raw, (char *)(raw + 12u));
#else
    (void)addr;
    (void)dst;
#endif
}

void hook_addr(uintptr_t addr, uintptr_t dst) {
    if (addr & 1u) {
        hook_thumb(addr, dst);
    } else {
        hook_arm(addr, dst);
    }
}
