/* neon_shim.h -- the few NEON intrinsics the racacit_native_*.h of game/spu use, for x86-64, so that
 * test_native_cull.c, _mix.c, _broad.c and _rand.c can check the NEON forms on the PC. Same results as the ARM instructions with the SPU
 * threads' FPCR (toward zero, flush to zero) when MXCSR is set the same way (0xFFC0); NaN bits may differ. */
#ifndef RACACIT_NEON_SHIM_H
#define RACACIT_NEON_SHIM_H
#include <stdint.h>
#include <string.h>
#include <immintrin.h>
#define NS static inline __attribute__((always_inline))
typedef uint8_t uint8x16_t __attribute__((vector_size(16)));
typedef uint8_t uint8x8_t __attribute__((vector_size(8)));
typedef uint16_t uint16x8_t __attribute__((vector_size(16)));
typedef uint32_t uint32x4_t __attribute__((vector_size(16)));
typedef int32_t int32x4_t __attribute__((vector_size(16)));
typedef float float32x4_t __attribute__((vector_size(16)));
typedef uint64_t uint64x2_t __attribute__((vector_size(16)));
typedef struct { uint8x16_t val[2]; } uint8x16x2_t;
#define NS_LD(name, V, T) NS V name(const T* p) { V v; memcpy(&v, p, sizeof v); return v; }
NS_LD(vld1q_u8, uint8x16_t, uint8_t) NS_LD(vld1_u8, uint8x8_t, uint8_t) NS_LD(vld1q_u32, uint32x4_t, uint32_t)
NS_LD(vld1q_s32, int32x4_t, int32_t) NS_LD(vld1q_f32, float32x4_t, float)
NS void vst1q_u8(uint8_t* p, uint8x16_t v) { memcpy(p, &v, 16); }
NS void vst1_u8(uint8_t* p, uint8x8_t v) { memcpy(p, &v, 8); }
NS void vst1q_u32(uint32_t* p, uint32x4_t v) { memcpy(p, &v, 16); }
NS void vst1q_f32(float* p, float32x4_t v) { memcpy(p, &v, 16); }
NS uint8x8_t vget_low_u8(uint8x16_t v) { return __builtin_shufflevector(v, v, 0, 1, 2, 3, 4, 5, 6, 7); }
NS uint8x16_t vcombine_u8(uint8x8_t a, uint8x8_t b) { return __builtin_shufflevector(a, b, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15); }
#define NS_RE(name, V, W) NS V name(W v) { return (V)v; }
NS_RE(vreinterpretq_u32_u8, uint32x4_t, uint8x16_t) NS_RE(vreinterpretq_u8_u32, uint8x16_t, uint32x4_t)
NS_RE(vreinterpretq_u16_u8, uint16x8_t, uint8x16_t) NS_RE(vreinterpretq_u32_u16, uint32x4_t, uint16x8_t)
NS_RE(vreinterpretq_s32_u32, int32x4_t, uint32x4_t) NS_RE(vreinterpretq_u32_s32, uint32x4_t, int32x4_t)
NS_RE(vreinterpretq_f32_u32, float32x4_t, uint32x4_t) NS_RE(vreinterpretq_u32_f32, uint32x4_t, float32x4_t)
NS_RE(vreinterpretq_s32_f32, int32x4_t, float32x4_t) NS_RE(vreinterpretq_u8_f32, uint8x16_t, float32x4_t)
NS_RE(vreinterpretq_u64_u32, uint64x2_t, uint32x4_t) NS_RE(vreinterpretq_f32_u64, float32x4_t, uint64x2_t)
NS uint8x16_t vrev32q_u8(uint8x16_t v) { return __builtin_shufflevector(v, v, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
NS uint8x16_t vrev16q_u8(uint8x16_t v) { return __builtin_shufflevector(v, v, 1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14); }
NS uint32x4_t vzip1q_u32(uint32x4_t a, uint32x4_t b) { return __builtin_shufflevector(a, b, 0, 4, 1, 5); }
NS uint32x4_t vzip2q_u32(uint32x4_t a, uint32x4_t b) { return __builtin_shufflevector(a, b, 2, 6, 3, 7); }
NS uint64x2_t vzip1q_u64(uint64x2_t a, uint64x2_t b) { return __builtin_shufflevector(a, b, 0, 2); }
NS uint64x2_t vzip2q_u64(uint64x2_t a, uint64x2_t b) { return __builtin_shufflevector(a, b, 1, 3); }
NS uint16x8_t vuzp1q_u16(uint16x8_t a, uint16x8_t b) { return __builtin_shufflevector(a, b, 0, 2, 4, 6, 8, 10, 12, 14); }
NS uint16x8_t vuzp2q_u16(uint16x8_t a, uint16x8_t b) { return __builtin_shufflevector(a, b, 1, 3, 5, 7, 9, 11, 13, 15); }
NS uint32x4_t vdupq_n_u32(uint32_t x) { return (uint32x4_t){ x, x, x, x }; }
NS int32x4_t vdupq_n_s32(int32_t x) { return (int32x4_t){ x, x, x, x }; }
NS uint16x8_t vdupq_n_u16(uint16_t x) { return (uint16x8_t){ x, x, x, x, x, x, x, x }; }
NS uint32x4_t vminq_u32(uint32x4_t a, uint32x4_t b) { return (uint32x4_t)_mm_min_epu32((__m128i)a, (__m128i)b); }
NS uint32x4_t vmaxq_u32(uint32x4_t a, uint32x4_t b) { return (uint32x4_t)_mm_max_epu32((__m128i)a, (__m128i)b); }
NS uint32_t vmaxvq_u32(uint32x4_t v) { uint32_t m = v[0]; for (int i = 1; i < 4; i++) if (v[i] > m) m = v[i]; return m; }
NS int32x4_t vminq_s32(int32x4_t a, int32x4_t b) { return (int32x4_t)_mm_min_epi32((__m128i)a, (__m128i)b); }
NS uint16x8_t vmaxq_u16(uint16x8_t a, uint16x8_t b) { return (uint16x8_t)_mm_max_epu16((__m128i)a, (__m128i)b); }
NS uint32_t vminvq_u32(uint32x4_t v) { uint32_t m = v[0]; for (int i = 1; i < 4; i++) if (v[i] < m) m = v[i]; return m; }
NS uint32_t vaddvq_u32(uint32x4_t v) { return v[0] + v[1] + v[2] + v[3]; }
NS uint16_t vmaxvq_u16(uint16x8_t v) { uint16_t m = v[0]; for (int i = 1; i < 8; i++) if (v[i] > m) m = v[i]; return m; }
NS uint32x4_t vandq_u32(uint32x4_t a, uint32x4_t b) { return a & b; }
NS uint32x4_t vorrq_u32(uint32x4_t a, uint32x4_t b) { return a | b; }
NS uint32x4_t veorq_u32(uint32x4_t a, uint32x4_t b) { return a ^ b; }
NS uint32x4_t vbicq_u32(uint32x4_t a, uint32x4_t b) { return a & ~b; }
NS uint32x4_t vmvnq_u32(uint32x4_t a) { return ~a; }
NS uint32x4_t vbslq_u32(uint32x4_t m, uint32x4_t a, uint32x4_t b) { return (m & a) | (~m & b); }
NS uint32x4_t vtstq_u32(uint32x4_t a, uint32x4_t b) { return (uint32x4_t)((a & b) != 0); }
#define vshrq_n_s32(v, n) ((int32x4_t)((v) >> (n)))
#define vshlq_n_u32(v, n) ((uint32x4_t)((v) << (n)))
#define vsriq_n_u32(a, b, n) ((uint32x4_t)(((a) & ~(0xFFFFFFFFu >> (n))) | ((b) >> (n))))
#define vgetq_lane_u32(v, i) ((v)[i])
#define vgetq_lane_u64(v, i) ((v)[i])
#define vdupq_laneq_f32(v, i) ((float32x4_t){ (v)[i], (v)[i], (v)[i], (v)[i] })
#define vcvtq_n_f32_s32(v, n) ((float32x4_t)_mm_mul_ps(_mm_cvtepi32_ps((__m128i)(v)), _mm_set1_ps(1.0f / (float)(1u << (n)))))
/* intrinsics, not operators: the compiler must not work with another rounding mode in mind */
NS float32x4_t vaddq_f32(float32x4_t a, float32x4_t b) { return (float32x4_t)_mm_add_ps((__m128)a, (__m128)b); }
NS float32x4_t vsubq_f32(float32x4_t a, float32x4_t b) { return (float32x4_t)_mm_sub_ps((__m128)a, (__m128)b); }
NS float32x4_t vmulq_f32(float32x4_t a, float32x4_t b) { return (float32x4_t)_mm_mul_ps((__m128)a, (__m128)b); }
NS float32x4_t vpaddq_f32(float32x4_t a, float32x4_t b) { return (float32x4_t)_mm_hadd_ps((__m128)a, (__m128)b); }
/* for 0 <= v * 2^n < 2^31 */
#define vcvtq_n_u32_f32(v, n) ((uint32x4_t)_mm_cvttps_epi32(_mm_mul_ps((__m128)(v), _mm_set1_ps((float)(1u << (n))))))
NS float32x4_t vnegq_f32(float32x4_t a) { return (float32x4_t)((uint32x4_t)a ^ 0x80000000u); }
NS float32x4_t vfmaq_f32(float32x4_t c, float32x4_t a, float32x4_t b) { return (float32x4_t)_mm_fmadd_ps((__m128)a, (__m128)b, (__m128)c); }
#define vfmaq_laneq_f32(c, a, v, i) vfmaq_f32(c, a, vdupq_laneq_f32(v, i))
NS uint32x4_t vcgtq_f32(float32x4_t a, float32x4_t b) { return (uint32x4_t)_mm_cmpgt_ps((__m128)a, (__m128)b); }
NS uint32x4_t vceqq_f32(float32x4_t a, float32x4_t b) { return (uint32x4_t)_mm_cmpeq_ps((__m128)a, (__m128)b); }
NS uint8x16_t vqtbl2q_u8(uint8x16x2_t t, uint8x16_t i)
{
    uint8x16_t r;
    for (int k = 0; k < 16; k++) r[k] = i[k] < 32 ? t.val[i[k] >> 4][i[k] & 15] : 0;
    return r;
}
/* for racacit_native_broad.h and racacit_native_rand.h */
typedef int8_t int8x16_t __attribute__((vector_size(16)));
NS_LD(vld1q_u16, uint16x8_t, uint16_t) NS_LD(vld1q_s8, int8x16_t, int8_t)
NS_RE(vreinterpretq_u8_u16, uint8x16_t, uint16x8_t) NS_RE(vreinterpretq_u16_u32, uint16x8_t, uint32x4_t) NS_RE(vreinterpretq_s8_u8, int8x16_t, uint8x16_t)
NS uint8x16_t vdupq_n_u8(uint8_t x) { return (uint8x16_t){ x, x, x, x, x, x, x, x, x, x, x, x, x, x, x, x }; }
NS uint8x16_t vandq_u8(uint8x16_t a, uint8x16_t b) { return a & b; }
NS uint8x16_t veorq_u8(uint8x16_t a, uint8x16_t b) { return a ^ b; }
NS uint8x16_t vaddq_u8(uint8x16_t a, uint8x16_t b) { return a + b; }
NS uint16x8_t vaddq_u16(uint16x8_t a, uint16x8_t b) { return a + b; }
NS uint16x8_t vandq_u16(uint16x8_t a, uint16x8_t b) { return a & b; }
NS uint16_t vaddvq_u16(uint16x8_t v) { uint32_t s = 0; for (int i = 0; i < 8; i++) s += v[i]; return (uint16_t)s; }
NS uint8_t vaddvq_u8(uint8x16_t v) { uint32_t s = 0; for (int i = 0; i < 16; i++) s += v[i]; return (uint8_t)s; }
NS uint8x16_t vcntq_u8(uint8x16_t v) { for (int i = 0; i < 16; i++) v[i] = (uint8_t)__builtin_popcount(v[i]); return v; }
NS uint8x16_t vqsubq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)_mm_subs_epu8((__m128i)a, (__m128i)b); }
NS uint8x16_t vshlq_u8(uint8x16_t a, int8x16_t b)
{ for (int i = 0; i < 16; i++) a[i] = b[i] >= 8 || b[i] <= -8 ? 0 : b[i] >= 0 ? (uint8_t)(a[i] << b[i]) : (uint8_t)(a[i] >> -b[i]); return a; }
NS uint8x16_t vqtbl1q_u8(uint8x16_t t, uint8x16_t i) { uint8x16_t r; for (int k = 0; k < 16; k++) r[k] = i[k] < 16 ? t[i[k]] : 0; return r; }
NS uint32x4_t vcgtq_s32(int32x4_t a, int32x4_t b) { return (uint32x4_t)(a > b); }
NS float32x4_t vabsq_f32(float32x4_t a) { return (float32x4_t)((uint32x4_t)a & 0x7FFFFFFFu); }
NS float32x4_t vfmsq_f32(float32x4_t c, float32x4_t a, float32x4_t b) { return (float32x4_t)_mm_fnmadd_ps((__m128)a, (__m128)b, (__m128)c); }
#define vshrq_n_u32(v, n) ((uint32x4_t)((v) >> (n)))
#define vextq_u32(a, b, n) ((uint32x4_t)__builtin_shufflevector((uint32x4_t)(a), (uint32x4_t)(b), (n), (n) + 1, (n) + 2, (n) + 3))
#undef NS_LD
#undef NS_RE

/* After spu_helpers.h: the Android build's float helpers (SPU_XF_APPROX) in place of the PC's exact ones. */
#if defined(SPU_XF_APPROX)
#include "spu_recomp.h"
#include "spu_helpers.h"
static inline float32x4_t tnc_op(u128 a)
{
    const int32x4_t p = vminq_s32((int32x4_t)vld1q_f32(a._f32), vdupq_n_s32(0x7F7FFFFF));
    return (float32x4_t)vminq_u32((uint32x4_t)p, vdupq_n_u32(0xFF7FFFFFu));
}
static inline u128 tnc_r(float32x4_t v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline u128 tnc_fa(u128 a, u128 b) { return tnc_r(vaddq_f32(vld1q_f32(a._f32), vld1q_f32(b._f32))); }
static inline u128 tnc_fs(u128 a, u128 b) { return tnc_r(vsubq_f32(vld1q_f32(a._f32), tnc_op(b))); }
static inline u128 tnc_fm(u128 a, u128 b) { return tnc_r(vmulq_f32(tnc_op(a), tnc_op(b))); }
static inline u128 tnc_fma(u128 a, u128 b, u128 c) { return tnc_r(vfmaq_f32(vld1q_f32(c._f32), tnc_op(a), tnc_op(b))); }
static inline u128 tnc_fms(u128 a, u128 b, u128 c) { return tnc_r(vfmaq_f32(vnegq_f32(vld1q_f32(c._f32)), tnc_op(a), tnc_op(b))); }
static inline u128 tnc_fnms(u128 a, u128 b, u128 c) { return tnc_r(vfmaq_f32(vld1q_f32(c._f32), vnegq_f32(tnc_op(a)), tnc_op(b))); }
static inline u128 tnc_fcgt(u128 a, u128 b)
{
    const int32x4_t ia = vld1q_s32(a._s32), ib = vld1q_s32(b._s32);
    const uint32x4_t eq = vceqq_f32((float32x4_t)ia, (float32x4_t)ib), both = (uint32x4_t)((ia & ib) < 0);
    const uint32x4_t gt = vbslq_u32(both, (uint32x4_t)(ia < ib), (uint32x4_t)(ia > ib));
    return tnc_r((float32x4_t)vbicq_u32(gt, eq));
}
#define spu_fa tnc_fa
#define spu_fs tnc_fs
#define spu_fm tnc_fm
#define spu_fma tnc_fma
#define spu_fms tnc_fms
#define spu_fnms tnc_fnms
#define spu_fcgt tnc_fcgt
#endif
#endif
