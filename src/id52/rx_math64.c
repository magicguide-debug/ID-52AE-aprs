#include <stdint.h>

/* Freestanding 64-bit integer helpers for RX600 (-mbig-endian-data, -nostdlib).
 * Uses only 32-bit shifts/ops so GCC emits ZERO libgcc helper calls. */

uint64_t __udivdi3(uint64_t n, uint64_t d) {
    uint32_t n_hi = (uint32_t)(n >> 32);
    uint32_t n_lo = (uint32_t)n;
    uint32_t d_hi = (uint32_t)(d >> 32);
    uint32_t d_lo = (uint32_t)d;
    uint32_t q_hi = 0U, q_lo = 0U;
    uint32_t r_hi = 0U, r_lo = 0U;
    int i;

    if (d_hi == 0U && d_lo == 0U) return 0ULL;

    for (i = 0; i < 64; i++) {
        uint32_t n_msb = (n_hi >> 31) & 1U;
        n_hi = (n_hi << 1) | (n_lo >> 31);
        n_lo <<= 1;

        r_hi = (r_hi << 1) | (r_lo >> 31);
        r_lo = (r_lo << 1) | n_msb;

        q_hi = (q_hi << 1) | (q_lo >> 31);
        q_lo <<= 1;

        if (r_hi > d_hi || (r_hi == d_hi && r_lo >= d_lo)) {
            uint32_t borrow = (r_lo < d_lo) ? 1U : 0U;
            r_lo -= d_lo;
            r_hi -= d_hi + borrow;
            q_lo |= 1U;
        }
    }
    return ((uint64_t)q_hi << 32) | (uint64_t)q_lo;
}

int64_t __divdi3(int64_t a, int64_t b) {
    uint8_t neg = 0U;
    uint64_t ua, ub, uq;
    if (a < 0) { ua = (uint64_t)(-(a + 1)) + 1ULL; neg ^= 1U; } else { ua = (uint64_t)a; }
    if (b < 0) { ub = (uint64_t)(-(b + 1)) + 1ULL; neg ^= 1U; } else { ub = (uint64_t)b; }
    uq = __udivdi3(ua, ub);
    return neg ? -(int64_t)uq : (int64_t)uq;
}

uint64_t __muldi3(uint64_t a, uint64_t b) {
    uint32_t a_lo = (uint32_t)a;
    uint32_t a_hi = (uint32_t)(a >> 32);
    uint32_t b_lo = (uint32_t)b;
    uint32_t b_hi = (uint32_t)(b >> 32);

    uint32_t a0 = a_lo & 0xFFFFU;
    uint32_t a1 = a_lo >> 16;
    uint32_t b0 = b_lo & 0xFFFFU;
    uint32_t b1 = b_lo >> 16;

    uint32_t p00 = a0 * b0;
    uint32_t p01 = a0 * b1;
    uint32_t p10 = a1 * b0;
    uint32_t p11 = a1 * b1;

    uint32_t mid = (p00 >> 16) + (p01 & 0xFFFFU) + (p10 & 0xFFFFU);
    uint32_t lo = (p00 & 0xFFFFU) | (mid << 16);
    uint32_t hi = p11 + (p01 >> 16) + (p10 >> 16) + (mid >> 16) + a_lo * b_hi + a_hi * b_lo;

    return ((uint64_t)hi << 32) | (uint64_t)lo;
}
