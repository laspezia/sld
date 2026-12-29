/*
 * Not a part of the original Argon2. The original takes the variant for the machine it is built on; our programs are built once for all
 * machines, so the variant is chosen when the program runs. All of them give the same hashes.
 */
#include "argon2.h"
#include "core.h"

#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif

void fill_segment_sse2(const argon2_instance_t *instance, argon2_position_t position);
void fill_segment_avx2(const argon2_instance_t *instance, argon2_position_t position);

#define OSXSAVE_AND_AVX ((1u << 27) | (1u << 28))
#define AVX2 (1u << 5)
#define XMM_AND_YMM 6u

static int has_avx2(void) {
#if defined(_MSC_VER)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) {
        return 0;
    }
    __cpuidex(r, 1, 0);
    if (((unsigned)r[2] & OSXSAVE_AND_AVX) != OSXSAVE_AND_AVX || (_xgetbv(0) & XMM_AND_YMM) != XMM_AND_YMM) {
        return 0;
    }
    __cpuidex(r, 7, 0);
    return ((unsigned)r[1] & AVX2) != 0;
#else
    unsigned a, b, c, d, high;
    if (__get_cpuid_max(0, 0) < 7) {
        return 0;
    }
    __cpuid_count(1, 0, a, b, c, d);
    if ((c & OSXSAVE_AND_AVX) != OSXSAVE_AND_AVX) {
        return 0;
    }
    /* Whether the system keeps the wide registers when it switches threads */
    __asm__ volatile("xgetbv" : "=a"(a), "=d"(high) : "c"(0));
    if ((a & XMM_AND_YMM) != XMM_AND_YMM) {
        return 0;
    }
    __cpuid_count(7, 0, a, b, c, d);
    return (b & AVX2) != 0;
#endif
}

void fill_segment(const argon2_instance_t *instance, argon2_position_t position) {
    /* Several threads may ask at once, all of them find the same */
    static volatile int found = -1;
    int fast = found;
    if (fast < 0) {
        found = fast = has_avx2();
    }
    if (fast) {
        fill_segment_avx2(instance, position);
    } else {
        fill_segment_sse2(instance, position);
    }
}
