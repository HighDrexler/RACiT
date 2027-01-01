/* The button prompts' memory search (button_prompts.cpp scan()): its three tests start with bytes 0..1 = E0 07, byte 6 = A8
 * or byte 6 = A5 of a 16-byte step. 1 = none of the four steps in q[0..63] has any of them. Shared with the test
 * (tests/prompt_prefilter_test.cpp). Little endian, as every arm64 Android. */
#pragma once
#include <arm_neon.h>
#include <cstdint>
static inline int scan_nothing_here(const uint8_t* q)
{
    const uint32x4x4_t v = vld4q_u32((const uint32_t*)q);   /* val[k] = word k of each of the four steps */
    const uint32x4_t e007 = vceqq_u32(vandq_u32(v.val[0], vdupq_n_u32(0xFFFFu)), vdupq_n_u32(0x07E0u));
    const uint32x4_t b6 = vandq_u32(v.val[1], vdupq_n_u32(0xFF0000u));
    const uint32x4_t any = vorrq_u32(e007, vorrq_u32(vceqq_u32(b6, vdupq_n_u32(0xA80000u)), vceqq_u32(b6, vdupq_n_u32(0xA50000u))));
    return vmaxvq_u32(any) == 0;
}
