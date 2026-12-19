/* compat.h -- portability layer for the boards benchmark.
 *
 * Provides portable wrappers for the GNU/Clang builtins used across the
 * board implementations, and for monotonic wall time, so the code builds
 * with:
 *   - Clang          (native builtins, reference path)
 *   - GCC < 17       (SWAR bit-reverse fallback; __builtin_bitreverse64
 *                    only exists in GCC 17+)
 *   - MSVC (x64)     (intrin.h intrinsics + QueryPerformanceCounter)
 *
 * Included from eng.h, so every translation unit gets it.
 *
 * Verification status: the Clang path is exercised by the normal build.
 * The MSVC/GCC fallback paths use standard intrinsics / SWAR and are
 * compile-tested only where a matching compiler is available.
 * PORT_FORCE_SWAR_BITREVERSE forces the SWAR path even on Clang so the
 * fallback can be validated against the builtin.
 */
#ifndef COMPAT_H
#define COMPAT_H

#include <stdint.h>
#include <time.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
/* MSVC C mode lacks the C99 'inline' keyword (use __inline). */
#ifndef __cplusplus
#define inline __inline
#endif
#endif

/* ---------- population count ---------- */
static inline int port_popcountll(uint64_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
    return (int)__popcnt64(x);              /* x64 */
#else
    return __builtin_popcountll(x);
#endif
}

/* ---------- count trailing zeros (64-bit) ---------- */
/* Like the builtins, the result is undefined for x == 0. */
static inline int port_ctzll(uint64_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long i;
    _BitScanForward64(&i, x);                /* x64 */
    return (int)i;
#else
    return __builtin_ctzll(x);
#endif
}

/* ---------- count trailing zeros (32-bit) ---------- */
static inline int port_ctz(uint32_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long i;
    _BitScanForward(&i, x);
    return (int)i;
#else
    return __builtin_ctz(x);
#endif
}

/* ---------- count leading zeros (64-bit) ---------- */
/* Like the builtins, the result is undefined for x == 0. */
static inline int port_clzll(uint64_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long i;
    _BitScanReverse64(&i, x);                /* x64 */
    return 63 - (int)i;
#else
    return __builtin_clzll(x);
#endif
}

/* ---------- bit reverse (64-bit) ---------- */
static inline uint64_t port_bitreverse64(uint64_t v) {
#if defined(__clang__) && !defined(PORT_FORCE_SWAR_BITREVERSE)
    return __builtin_bitreverse64(v);
#else
    /* Portable SWAR fallback (GCC < 17, MSVC). */
    v = ((v & 0x5555555555555555ULL) << 1) | ((v >> 1) & 0x5555555555555555ULL);
    v = ((v & 0x3333333333333333ULL) << 2) | ((v >> 2) & 0x3333333333333333ULL);
    v = ((v & 0x0F0F0F0F0F0F0F0FULL) << 4) | ((v >> 4) & 0x0F0F0F0F0F0F0F0FULL);
    v = ((v & 0x00FF00FF00FF00FFULL) << 8) | ((v >> 8) & 0x00FF00FF00FF00FFULL);
    v = ((v & 0x0000FFFF0000FFFFULL) << 16) | ((v >> 16) & 0x0000FFFF0000FFFFULL);
    return (v << 32) | (v >> 32);
#endif
}

/* ---------- monotonic time, seconds ---------- */
#if defined(_WIN32) && !defined(CLOCK_MONOTONIC)
/* Old MSVC SDKs have no clock_gettime/CLOCK_MONOTONIC: use QPC.
 * (MinGW and recent Windows SDKs define CLOCK_MONOTONIC and take the
 * clock_gettime path below.) */
#include <windows.h>
static inline double port_now_s(void) {
    LARGE_INTEGER freq, ctr;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&ctr);
    return (double)ctr.QuadPart / (double)freq.QuadPart;
}
#else
static inline double port_now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
#endif

#endif /* COMPAT_H */
