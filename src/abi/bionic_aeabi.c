#include "loader/abi_bionic.h"

#include <stdint.h>
#include <string.h>

ABI_HIDDEN int abi___aeabi_idiv0(void) {
    return 0;
}

ABI_HIDDEN uint64_t abi___aeabi_ldiv0(void) {
    return 0;
}

ABI_HIDDEN uint64_t abi___gnu_uldivmod_helper(uint64_t a, uint64_t b, uint64_t *rem) {
    if (b == 0) {
        if (rem) *rem = 0;
        return abi___aeabi_ldiv0();
    }
    uint64_t q = a / b;
    if (rem) *rem = a - q * b;
    return q;
}

ABI_HIDDEN int64_t abi_ldivmod_c(int64_t a, int64_t b, int64_t *rem) {
    if (b == 0) {
        if (rem) *rem = 0;
        return (int64_t)abi___aeabi_ldiv0();
    }
    int64_t q = a / b;
    if (rem) *rem = a - q * b;
    return q;
}

ABI_HIDDEN uint64_t abi___aeabi_llsl(uint64_t v, int shift) {
    return (shift >= 64) ? 0ULL : (v << shift);
}

ABI_HIDDEN uint64_t abi___aeabi_llsr(uint64_t v, int shift) {
    return (shift >= 64) ? 0ULL : (v >> shift);
}

ABI_HIDDEN void *abi___aeabi_memcpy(void *dst, const void *src, size_t n) {
    return memcpy(dst, src, n);
}

ABI_HIDDEN void *abi___aeabi_memmove(void *dst, const void *src, size_t n) {
    return memmove(dst, src, n);
}

ABI_HIDDEN void *abi___aeabi_memset(void *s, size_t n, int c) {
    /* Note AEABI argument order: (void *s, size_t n, int c)! */
    return memset(s, c, n);
}
