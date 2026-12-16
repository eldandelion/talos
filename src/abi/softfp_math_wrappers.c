#include "loader/abi_bionic.h"
#include "loader/jni_and_stubs.h"

#include <math.h>
#include <stdlib.h>
#include <time.h>
#include <wchar.h>

/* All guest Android libraries are compiled armeabi-v7a softfp (aapcs), whereas
 * ArkOS and Debian armhf use hardfp (aapcs-vfp). Every float/double function
 * called directly by guest code MUST use ABI_SOFTFP (__attribute__((pcs("aapcs")))). */

static ABI_SOFTFP double s_acos(double x) { return acos(x); }
static ABI_SOFTFP float  s_acosf(float x) { return acosf(x); }
static ABI_SOFTFP double s_asin(double x) { return asin(x); }
static ABI_SOFTFP float  s_asinf(float x) { return asinf(x); }
static ABI_SOFTFP double s_atan(double x) { return atan(x); }
static ABI_SOFTFP double s_atan2(double y, double x) { return atan2(y, x); }
static ABI_SOFTFP float  s_atan2f(float y, float x) { return atan2f(y, x); }
static ABI_SOFTFP float  s_atanf(float x) { return atanf(x); }
static ABI_SOFTFP double s_ceil(double x) { return ceil(x); }
static ABI_SOFTFP float  s_ceilf(float x) { return ceilf(x); }
static ABI_SOFTFP double s_cos(double x) { return cos(x); }
static ABI_SOFTFP float  s_cosf(float x) { return cosf(x); }
static ABI_SOFTFP double s_cosh(double x) { return cosh(x); }
static ABI_SOFTFP double s_difftime(time_t t1, time_t t0) { return difftime(t1, t0); }
static ABI_SOFTFP double s_exp(double x) { return exp(x); }
static ABI_SOFTFP float  s_exp2f(float x) { return exp2f(x); }
static ABI_SOFTFP float  s_expf(float x) { return expf(x); }
static ABI_SOFTFP float  s_fabsf(float x) { return fabsf(x); }
static ABI_SOFTFP double s_floor(double x) { return floor(x); }
static ABI_SOFTFP float  s_floorf(float x) { return floorf(x); }
static ABI_SOFTFP float  s_fminf(float x, float y) { return fminf(x, y); }
static ABI_SOFTFP double s_fmod(double x, double y) { return fmod(x, y); }
static ABI_SOFTFP float  s_fmodf(float x, float y) { return fmodf(x, y); }
static ABI_SOFTFP double s_frexp(double x, int *exp_out) { return frexp(x, exp_out); }
static ABI_SOFTFP double s_ldexp(double x, int exp_in) { return ldexp(x, exp_in); }
static ABI_SOFTFP double s_log(double x) { return log(x); }
static ABI_SOFTFP double s_log10(double x) { return log10(x); }
static ABI_SOFTFP float  s_log10f(float x) { return log10f(x); }
static ABI_SOFTFP float  s_logf(float x) { return logf(x); }
static ABI_SOFTFP long   s_lrintf(float x) { return lrintf(x); }
static ABI_SOFTFP long   s_lroundf(float x) { return lroundf(x); }
static ABI_SOFTFP double s_modf(double x, double *iptr) { return modf(x, iptr); }
static ABI_SOFTFP float  s_modff(float x, float *iptr) { return modff(x, iptr); }
static ABI_SOFTFP double s_pow(double x, double y) { return pow(x, y); }
static ABI_SOFTFP float  s_powf(float x, float y) { return powf(x, y); }
static ABI_SOFTFP double s_rint(double x) { return rint(x); }
static ABI_SOFTFP double s_round(double x) { return round(x); }
static ABI_SOFTFP float  s_roundf(float x) { return roundf(x); }
static ABI_SOFTFP double s_sin(double x) { return sin(x); }
static ABI_SOFTFP float  s_sinf(float x) { return sinf(x); }
static ABI_SOFTFP double s_sinh(double x) { return sinh(x); }
static ABI_SOFTFP double s_sqrt(double x) { return sqrt(x); }
static ABI_SOFTFP float  s_sqrtf(float x) { return sqrtf(x); }
static ABI_SOFTFP double s_tan(double x) { return tan(x); }
static ABI_SOFTFP float  s_tanf(float x) { return tanf(x); }
static ABI_SOFTFP double s_trunc(double x) { return trunc(x); }
static ABI_SOFTFP float  s_truncf(float x) { return truncf(x); }
static ABI_SOFTFP double s_tanh(double x) { return tanh(x); }
static ABI_SOFTFP double s_strtod(const char *nptr, char **endptr) { return strtod(nptr, endptr); }
static ABI_SOFTFP double s_wcstod(const wchar_t *nptr, wchar_t **endptr) { return wcstod(nptr, endptr); }
static ABI_SOFTFP int    s___isfinitef(float x) { return isfinite(x) ? 1 : 0; }
static ABI_SOFTFP int    s_isnan(double x) { return isnan(x) ? 1 : 0; }

static const so_default_dynlib k_softfp_math[] = {
    {"acos",        (uintptr_t)s_acos},
    {"acosf",       (uintptr_t)s_acosf},
    {"asin",        (uintptr_t)s_asin},
    {"asinf",       (uintptr_t)s_asinf},
    {"atan",        (uintptr_t)s_atan},
    {"atan2",       (uintptr_t)s_atan2},
    {"atan2f",      (uintptr_t)s_atan2f},
    {"atanf",       (uintptr_t)s_atanf},
    {"ceil",        (uintptr_t)s_ceil},
    {"ceilf",       (uintptr_t)s_ceilf},
    {"cos",         (uintptr_t)s_cos},
    {"cosf",        (uintptr_t)s_cosf},
    {"cosh",        (uintptr_t)s_cosh},
    {"difftime",    (uintptr_t)s_difftime},
    {"exp",         (uintptr_t)s_exp},
    {"exp2f",       (uintptr_t)s_exp2f},
    {"expf",        (uintptr_t)s_expf},
    {"fabsf",       (uintptr_t)s_fabsf},
    {"floor",       (uintptr_t)s_floor},
    {"floorf",      (uintptr_t)s_floorf},
    {"fminf",       (uintptr_t)s_fminf},
    {"fmod",        (uintptr_t)s_fmod},
    {"fmodf",       (uintptr_t)s_fmodf},
    {"frexp",       (uintptr_t)s_frexp},
    {"ldexp",       (uintptr_t)s_ldexp},
    {"log",         (uintptr_t)s_log},
    {"log10",       (uintptr_t)s_log10},
    {"log10f",      (uintptr_t)s_log10f},
    {"logf",        (uintptr_t)s_logf},
    {"lrintf",      (uintptr_t)s_lrintf},
    {"lroundf",     (uintptr_t)s_lroundf},
    {"modf",        (uintptr_t)s_modf},
    {"modff",       (uintptr_t)s_modff},
    {"pow",         (uintptr_t)s_pow},
    {"powf",        (uintptr_t)s_powf},
    {"rint",        (uintptr_t)s_rint},
    {"round",       (uintptr_t)s_round},
    {"roundf",      (uintptr_t)s_roundf},
    {"sin",         (uintptr_t)s_sin},
    {"sinf",        (uintptr_t)s_sinf},
    {"sinh",        (uintptr_t)s_sinh},
    {"sqrt",        (uintptr_t)s_sqrt},
    {"sqrtf",       (uintptr_t)s_sqrtf},
    {"tan",         (uintptr_t)s_tan},
    {"tanf",        (uintptr_t)s_tanf},
    {"tanh",        (uintptr_t)s_tanh},
    {"trunc",       (uintptr_t)s_trunc},
    {"truncf",      (uintptr_t)s_truncf},
    {"strtod",      (uintptr_t)s_strtod},
    {"wcstod",      (uintptr_t)s_wcstod},
    {"__isfinitef", (uintptr_t)s___isfinitef},
    {"isnan",       (uintptr_t)s_isnan},
};

const so_default_dynlib *softfp_math_get_entries(size_t *out_count) {
    if (out_count) {
        *out_count = sizeof(k_softfp_math) / sizeof(k_softfp_math[0]);
    }
    return k_softfp_math;
}
