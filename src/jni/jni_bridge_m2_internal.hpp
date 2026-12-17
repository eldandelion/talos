#ifndef TALOS_JNI_BRIDGE_M2_INTERNAL_HPP
#define TALOS_JNI_BRIDGE_M2_INTERNAL_HPP

#include "loader/so_util.h"

#include <stddef.h>

/* Locate a loaded module by preferred soname/path suffix, else by symbol presence. */
so_module *find_module_by_name_or_symbol(so_module *mods, size_t mod_count,
                                         const char *preferred_name, const char *sym_name);

#endif /* TALOS_JNI_BRIDGE_M2_INTERNAL_HPP */
