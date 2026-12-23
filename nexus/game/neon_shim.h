/* The few NEON intrinsics game/spu_native.c uses, in plain C, for the Windows test build of this tree: the native SPU
 * loops can then be run against the lifted ones without an Android device (android/tests/spu_native_test.c, and in the
 * game with NEXUS_SPU_NATIVE_CHECK=1). Lane by lane as the Arm manual describes them; nothing here is made for speed. */
#pragma once
#include <stdint.h>
#include <string.h>

typedef uint8_t  uint8x16_t __attribute__((vector_size(16), aligned(16)));
typedef uint8_t  uint8x8_t  __attribute__((vector_size(8)));
typedef uint16_t uint16x8_t __attribute__((vector_size(16)));
typedef int16_t  int16x8_t  __attribute__((vector_size(16)));
typedef int16_t  int16x4_t  __attribute__((vector_size(8)));
typedef uint16_t uint16x4_t __attribute__((vector_size(8)));
typedef uint32_t uint32x4_t __attribute__((vector_size(16)));
typedef int32_t  int32x4_t  __attribute__((vector_size(16)));
typedef uint32_t uint32x2_t __attribute__((vector_size(8)));
typedef uint64_t uint64x2_t __attribute__((vector_size(16)));
typedef float    float32x4_t __attribute__((vector_size(16)));
typedef struct { uint8x16_t val[2]; } uint8x16x2_t;
typedef struct { uint8x16_t val[3]; } uint8x16x3_t;
typedef struct { uint32x4_t val[4]; } uint32x4x4_t;

#define NS static inline __attribute__((always_inline))
#define NS_LD(T, name, E) NS T name(const E* p) { T v; memcpy(&v, p, sizeof v); return v; }
#define NS_ST(T, name, E) NS void name(E* p, T v) { memcpy(p, &v, sizeof v); }
NS_LD(uint8x16_t, vld1q_u8, uint8_t)
NS_LD(uint8x8_t, vld1_u8, uint8_t)
NS_LD(uint16x8_t, vld1q_u16, uint16_t)
NS_LD(uint32x4_t, vld1q_u32, uint32_t)
NS_LD(float32x4_t, vld1q_f32, float)
NS_ST(uint8x16_t, vst1q_u8, uint8_t)
NS_ST(uint8x8_t, vst1_u8, uint8_t)
#define NS_CAST(name, T, F) NS T name(F v) { return (T)v; }
NS_CAST(vreinterpretq_u32_f32, uint32x4_t, float32x4_t)
NS_CAST(vreinterpretq_f32_u32, float32x4_t, uint32x4_t)
NS_CAST(vreinterpretq_u8_u32, uint8x16_t, uint32x4_t)
NS_CAST(vreinterpretq_u32_u8, uint32x4_t, uint8x16_t)
NS_CAST(vreinterpretq_u16_u8, uint16x8_t, uint8x16_t)
NS_CAST(vreinterpretq_u16_u32, uint16x8_t, uint32x4_t)
NS_CAST(vreinterpretq_u64_u16, uint64x2_t, uint16x8_t)
NS_CAST(vreinterpretq_u64_u32, uint64x2_t, uint32x4_t)
NS_CAST(vreinterpretq_u32_u64, uint32x4_t, uint64x2_t)
NS_CAST(vreinterpretq_s32_u32, int32x4_t, uint32x4_t)
NS_CAST(vreinterpretq_s32_f32, int32x4_t, float32x4_t)
NS_CAST(vreinterpret_u16_u8, uint16x4_t, uint8x8_t)
NS_CAST(vreinterpret_u8_u16, uint8x8_t, uint16x4_t)
NS_CAST(vreinterpret_s16_u8, int16x4_t, uint8x8_t)
NS_CAST(vreinterpret_u32_u16, uint32x2_t, uint16x4_t)
NS_CAST(vreinterpret_u8_u32, uint8x8_t, uint32x2_t)

NS uint32x4_t vdupq_n_u32(uint32_t x) { return (uint32x4_t){ x, x, x, x }; }
NS uint8x8_t vget_low_u8(uint8x16_t v) { uint8x8_t r; memcpy(&r, &v, 8); return r; }
NS uint16x4_t vget_low_u16(uint16x8_t v) { uint16x4_t r; memcpy(&r, &v, 8); return r; }
NS uint16x4_t vget_high_u16(uint16x8_t v) { uint16x4_t r; memcpy(&r, (const char*)&v + 8, 8); return r; }
#define NS_LANEQ(NAME, V, E, N, EXPR) NS V NAME(V a, V b) { V r; for (int i = 0; i < (N); i++) r[i] = (E)(EXPR); return r; }
NS_LANEQ(vzip1q_u32, uint32x4_t, uint32_t, 4, (i & 1) ? b[i >> 1] : a[i >> 1])
NS_LANEQ(vzip2q_u32, uint32x4_t, uint32_t, 4, (i & 1) ? b[2 + (i >> 1)] : a[2 + (i >> 1)])
NS_LANEQ(vzip1q_u64, uint64x2_t, uint64_t, 2, i ? b[0] : a[0])
NS_LANEQ(vzip2q_u64, uint64x2_t, uint64_t, 2, i ? b[1] : a[1])
NS_LANEQ(vuzp1q_u16, uint16x8_t, uint16_t, 8, i < 4 ? a[2 * i] : b[2 * i - 8])
NS_LANEQ(vzip1_u16, uint16x4_t, uint16_t, 4, (i & 1) ? b[i >> 1] : a[i >> 1])
NS_LANEQ(vzip2_u16, uint16x4_t, uint16_t, 4, (i & 1) ? b[2 + (i >> 1)] : a[2 + (i >> 1)])
NS_LANEQ(vzip1_u32, uint32x2_t, uint32_t, 2, i ? b[0] : a[0])
NS_LANEQ(vzip2_u32, uint32x2_t, uint32_t, 2, i ? b[1] : a[1])
NS uint8x16_t vrev32q_u8(uint8x16_t a) { uint8x16_t r; for (int i = 0; i < 16; i++) r[i] = a[i ^ 3]; return r; }
NS uint8x16_t vrev16q_u8(uint8x16_t a) { uint8x16_t r; for (int i = 0; i < 16; i++) r[i] = a[i ^ 1]; return r; }
NS uint8x8_t vrev16_u8(uint8x8_t a) { uint8x8_t r; for (int i = 0; i < 8; i++) r[i] = a[i ^ 1]; return r; }
NS int32x4_t vmovl_s16(int16x4_t a) { return (int32x4_t){ a[0], a[1], a[2], a[3] }; }
#define vshll_n_u16(a, n) ns_shll(a, n)
NS uint32x4_t ns_shll(uint16x4_t a, int n) { uint32x4_t r; for (int i = 0; i < 4; i++) r[i] = (uint32_t)a[i] << n; return r; }
NS float32x4_t vcvtq_f32_s32(int32x4_t a) { float32x4_t r; for (int i = 0; i < 4; i++) r[i] = (float)a[i]; return r; }

NS float32x4_t vaddq_f32(float32x4_t a, float32x4_t b) { return a + b; }
NS float32x4_t vmulq_f32(float32x4_t a, float32x4_t b) { return a * b; }
NS float32x4_t vnegq_f32(float32x4_t a) { return (float32x4_t)((uint32x4_t)a ^ vdupq_n_u32(0x80000000u)); }
NS float32x4_t vfmaq_f32(float32x4_t a, float32x4_t b, float32x4_t c)
{ float32x4_t r; for (int i = 0; i < 4; i++) r[i] = __builtin_fmaf(b[i], c[i], a[i]); return r; }
#define vfmaq_laneq_f32(a, b, v, lane) ns_fma_lane(a, b, (v)[lane])
NS float32x4_t ns_fma_lane(float32x4_t a, float32x4_t b, float c) { return vfmaq_f32(a, b, (float32x4_t){ c, c, c, c }); }
#define vdupq_laneq_f32(v, lane) ns_dup_f((v)[lane])
NS float32x4_t ns_dup_f(float c) { return (float32x4_t){ c, c, c, c }; }
NS uint32x4_t vcgtq_f32(float32x4_t a, float32x4_t b) { return (uint32x4_t)(a > b); }
NS uint32x4_t vceqzq_u32(uint32x4_t a) { return (uint32x4_t)(a == vdupq_n_u32(0)); }
NS uint32x4_t vcltzq_s32(int32x4_t a) { return (uint32x4_t)(a >> 31); }
NS uint32x4_t vandq_u32(uint32x4_t a, uint32x4_t b) { return a & b; }
NS uint16x8_t vandq_u16(uint16x8_t a, uint16x8_t b) { return a & b; }
NS uint32x4_t veorq_u32(uint32x4_t a, uint32x4_t b) { return a ^ b; }
NS uint32x4_t vbicq_u32(uint32x4_t a, uint32x4_t b) { return a & ~b; }
NS uint32x4_t vaddq_u32(uint32x4_t a, uint32x4_t b) { return a + b; }
NS uint32x4_t vmaxq_u32(uint32x4_t a, uint32x4_t b) { uint32x4_t r; for (int i = 0; i < 4; i++) r[i] = a[i] > b[i] ? a[i] : b[i]; return r; }
NS uint32x4_t vbslq_u32(uint32x4_t m, uint32x4_t a, uint32x4_t b) { return (a & m) | (b & ~m); }
NS uint16x8_t vmaxq_u16(uint16x8_t a, uint16x8_t b) { uint16x8_t r; for (int i = 0; i < 8; i++) r[i] = a[i] > b[i] ? a[i] : b[i]; return r; }
NS uint16_t vmaxvq_u16(uint16x8_t a) { uint16_t m = 0; for (int i = 0; i < 8; i++) if (a[i] > m) m = a[i]; return m; }
NS uint32_t vmaxvq_u32(uint32x4_t a) { uint32_t m = 0; for (int i = 0; i < 4; i++) if (a[i] > m) m = a[i]; return m; }
NS uint16_t vaddvq_u16(uint16x8_t a) { uint16_t s = 0; for (int i = 0; i < 8; i++) s = (uint16_t)(s + a[i]); return s; }
#define vgetq_lane_u64(v, n) ((v)[n])
NS uint8x16_t vqtbl2q_u8(uint8x16x2_t t, uint8x16_t c)
{ uint8_t b[32]; uint8x16_t r; memcpy(b, &t, 32); for (int i = 0; i < 16; i++) r[i] = c[i] < 32 ? b[c[i]] : 0; return r; }
NS uint8x8_t vqtbl2_u8(uint8x16x2_t t, uint8x8_t c)
{ uint8_t b[32]; uint8x8_t r; memcpy(b, &t, 32); for (int i = 0; i < 8; i++) r[i] = c[i] < 32 ? b[c[i]] : 0; return r; }
NS uint8x16_t vqtbl3q_u8(uint8x16x3_t t, uint8x16_t c)
{ uint8_t b[48]; uint8x16_t r; memcpy(b, &t, 48); for (int i = 0; i < 16; i++) r[i] = c[i] < 48 ? b[c[i]] : 0; return r; }
NS void vst4q_u32(uint32_t* p, uint32x4x4_t v)
{ for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) memcpy(p + 4 * i + k, (const char*)&v.val[k] + 4 * i, 4); }
/* for runtime/spu/spu_helpers_neon2.h (tests/spu_neon2_test.c) */
NS_LD(int32x4_t, vld1q_s32, int32_t)
NS_ST(uint16x8_t, vst1q_u16, uint16_t)
NS_ST(uint32x4_t, vst1q_u32, uint32_t)
NS_ST(int32x4_t, vst1q_s32, int32_t)
NS uint8x16_t vdupq_n_u8(uint8_t x) { uint8x16_t r; for (int i = 0; i < 16; i++) r[i] = x; return r; }
NS uint16x8_t vdupq_n_u16(uint16_t x) { uint16x8_t r; for (int i = 0; i < 8; i++) r[i] = x; return r; }
NS uint8x16_t vandq_u8(uint8x16_t a, uint8x16_t b) { return a & b; }
NS uint8x16_t vorrq_u8(uint8x16_t a, uint8x16_t b) { return a | b; }
NS uint8x16_t veorq_u8(uint8x16_t a, uint8x16_t b) { return a ^ b; }
NS uint16x8_t vorrq_u16(uint16x8_t a, uint16x8_t b) { return a | b; }
NS uint16x8_t veorq_u16(uint16x8_t a, uint16x8_t b) { return a ^ b; }
NS uint32x4_t vorrq_u32(uint32x4_t a, uint32x4_t b) { return a | b; }
NS uint8x16_t vtstq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)((a & b) != 0); }
NS uint16x8_t vtstq_u16(uint16x8_t a, uint16x8_t b) { return (uint16x8_t)((a & b) != 0); }
NS uint32x4_t vtstq_u32(uint32x4_t a, uint32x4_t b) { return (uint32x4_t)((a & b) != 0); }
#define vdupq_laneq_u32(v, lane) vdupq_n_u32((v)[lane])
#define vdupq_laneq_u16(v, lane) vdupq_n_u16((v)[lane])
#define vgetq_lane_u32(v, lane) ((v)[lane])
#define vsetq_lane_u32(x, v, lane) ns_set((x), (v), (lane))
NS uint32x4_t ns_set(uint32_t x, uint32x4_t v, int n) { v[n] = x; return v; }
NS uint8x16_t vqtbl1q_u8(uint8x16_t t, uint8x16_t c) { uint8x16_t r; for (int i = 0; i < 16; i++) r[i] = c[i] < 16 ? t[c[i]] : 0; return r; }
NS uint32_t vaddvq_u32(uint32x4_t a) { return a[0] + a[1] + a[2] + a[3]; }
NS uint8_t vaddv_u8(uint8x8_t a) { uint8_t s = 0; for (int i = 0; i < 8; i++) s = (uint8_t)(s + a[i]); return s; }
NS uint8x8_t vget_high_u8(uint8x16_t v) { uint8x8_t r; memcpy(&r, (const char*)&v + 8, 8); return r; }
NS int32x4_t vtrn2q_s32(int32x4_t a, int32x4_t b) { return (int32x4_t){ a[1], b[1], a[3], b[3] }; }
#define vshrq_n_s32(v, n) ((v) >> (n))
#define vextq_u32(a, b, n) ns_ext(a, b, n)
NS uint32x4_t ns_ext(uint32x4_t a, uint32x4_t b, int n) { uint32x4_t r; for (int i = 0; i < 4; i++) r[i] = i + n < 4 ? a[i + n] : b[i + n - 4]; return r; }
NS int32x4_t vmlaq_s32(int32x4_t a, int32x4_t b, int32x4_t c) { return a + b * c; }
NS int32x4_t vminq_s32(int32x4_t a, int32x4_t b) { int32x4_t r; for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? a[i] : b[i]; return r; }
NS uint32x4_t vminq_u32(uint32x4_t a, uint32x4_t b) { uint32x4_t r; for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? a[i] : b[i]; return r; }
NS int32x4_t vcvtq_s32_f32(float32x4_t a) { int32x4_t r; for (int i = 0; i < 4; i++) r[i] = a[i] != a[i] ? 0 : a[i] >= 2147483648.0f ? 2147483647 : a[i] <= -2147483648.0f ? -2147483647 - 1 : (int32_t)a[i]; return r; }
NS uint32x4_t vcvtq_u32_f32(float32x4_t a) { uint32x4_t r; for (int i = 0; i < 4; i++) r[i] = a[i] != a[i] || a[i] <= 0 ? 0 : a[i] >= 4294967296.0f ? 0xFFFFFFFFu : (uint32_t)a[i]; return r; }
NS float32x4_t vreinterpretq_f32_s32(int32x4_t a) { return (float32x4_t)a; }
NS uint32x4_t vreinterpretq_u32_s32(int32x4_t a) { return (uint32x4_t)a; }
NS int32x4_t vdupq_n_s32(int32_t x) { return (int32x4_t){ x, x, x, x }; }
#undef NS_LD
#undef NS_ST
#undef NS_CAST
#undef NS_LANEQ
