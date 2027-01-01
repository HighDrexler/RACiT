/* The button prompts' memory search (button_prompts.cpp scan()): its tests start, in a 16-byte step, with byte 6 = A8 (the
 * HUD's "R2 + square" entry, the quick select ring's badges), with bytes 0..1 = 00 '1' (letter_font) or E0 07 (font_state).
 * 1 = none of the four steps in q[0..63] has any of them. Tested by tests/prompt_prefilter_test.cpp. Little endian. */
#pragma once
#include <arm_neon.h>
#include <cstdint>
static inline int scan_nothing_here(const uint8_t* q)
{
    const uint32x4x4_t v = vld4q_u32((const uint32_t*)q);   /* val[k] = word k of each of the four steps */
    const uint32x4_t lo = vandq_u32(v.val[0], vdupq_n_u32(0xFFFFu));
    const uint32x4_t first = vorrq_u32(vceqq_u32(lo, vdupq_n_u32(0x07E0u)), vceqq_u32(lo, vdupq_n_u32(0x3100u)));
    const uint32x4_t b6 = vceqq_u32(vandq_u32(v.val[1], vdupq_n_u32(0xFF0000u)), vdupq_n_u32(0xA80000u));
    return vmaxvq_u32(vorrq_u32(first, b6)) == 0;
}
