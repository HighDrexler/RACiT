#include "rsx_vertex_compact.h"
#include "rsx_commands.h"
#include "rsx_vertex_formats.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static float rsx_compact_be_f32(const u8* p)
{
    const u32 w = ((u32)p[0] << 24) | ((u32)p[1] << 16) |
                  ((u32)p[2] << 8) | (u32)p[3];
    float f;
    memcpy(&f, &w, sizeof(f));
    return f;
}

/* Exponent 0 (zero and denormals) -> signed zero, 31 -> infinity / NaN with the mantissa kept, else
 * the rebias; as selects, not branches (0.2.0.3: the half-float span loop branched per component on
 * mixed data). (em << 13) + (112 << 23) is (exp + 112) << 23 | man << 13 for exp 1..30. */
static inline float rsx_compact_be_f16(const u8* p)
{
    const u32 h = ((u32)p[0] << 8) | (u32)p[1];
    const u32 sign = (h & 0x8000u) << 16;
    const u32 em = h & 0x7FFFu;
    const u32 normal = (em << 13) + (112u << 23);
    const u32 special = 0x7F800000u | ((em & 0x3FFu) << 13);
    const u32 out = sign | (em < 0x0400u ? 0u : em >= 0x7C00u ? special : normal);
    float f;
    memcpy(&f, &out, sizeof(f));
    return f;
}

int rsx_vertex_decode_element(
    u32 type, u32 size, const u8* source, float out[4])
{
    if (!source || !out)
        return 0;
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    for (u32 component = 0; component < size && component < 4;
         component++) {
        switch (type) {
        case RSX_VTX_TYPE_FLOAT:
            out[component] = rsx_compact_be_f32(source + component * 4);
            break;
        case RSX_VTX_TYPE_HALF:
            out[component] = rsx_compact_be_f16(source + component * 2);
            break;
        case RSX_VTX_TYPE_UNORM8:
            out[component] = source[component] / 255.0f;
            break;
        case RSX_VTX_TYPE_UINT8:
            out[component] = (float)source[component];
            break;
        case RSX_VTX_TYPE_SNORM16: {
            const s16 value = (s16)(
                (source[component * 2] << 8) | source[component * 2 + 1]);
            out[component] = value / 32767.0f;
            break;
        }
        case RSX_VTX_TYPE_SINT16: {
            const s16 value = (s16)(
                (source[component * 2] << 8) | source[component * 2 + 1]);
            out[component] = (float)value;
            break;
        }
        case RSX_VTX_TYPE_CMP32: {
            const u32 word =
                ((u32)source[0] << 24) | ((u32)source[1] << 16) |
                ((u32)source[2] << 8) | (u32)source[3];
            s32 x = (s32)(word & 0x7FF);
            s32 y = (s32)((word >> 11) & 0x7FF);
            s32 z = (s32)((word >> 22) & 0x3FF);
            if (x & 0x400) x -= 0x800;
            if (y & 0x400) y -= 0x800;
            if (z & 0x200) z -= 0x400;
            out[0] = (float)x / 1023.0f;
            out[1] = (float)y / 1023.0f;
            out[2] = (float)z / 511.0f;
            out[3] = 1.0f;
            return 1;
        }
        default:
            return 0;
        }
    }
    return 1;
}

void rsx_vertex_layout_plan_init(
    rsx_vertex_layout_plan* plan, u32 input_mask)
{
    if (!plan)
        return;
    memset(plan, 0, sizeof(*plan));
    plan->mask = input_mask & 0xFFFFu;
    for (u32 attr = 0; attr < RSX_DSP_NUM_VERTEX_ATTR; attr++)
        plan->slot_by_attr[attr] = -1;
    for (u32 attr = 0; attr < RSX_DSP_NUM_VERTEX_ATTR; attr++) {
        if (!(plan->mask & (1u << attr)))
            continue;
        const u32 slot = plan->count++;
        plan->attrs[slot] = (u8)attr;
        plan->slot_by_attr[attr] = (s8)slot;
    }
    plan->stride = (u32)plan->count * 16u;
}

void rsx_vertex_fetch_default(const rsx_dispatch* rsx, u32 attr, float out[4])
{
    rsx_dsp_vertex_default(rsx, attr, out);
    if (attr != 3)
        return;
    const u32 base = (0x1C00u + attr * 0x10u) >> 2;
    const u32 written = rsx->seen[base] | rsx->seen[base + 1] |
        rsx->seen[base + 2] | rsx->seen[base + 3];
    /* Preserve the legacy white color fallback only for an unwritten
     * attribute. An explicit (0,0,0,1) is shader input, even when it equals
     * the hardware default; a shader may swizzle x into output alpha. */
    if (!written && out[0] == 0.0f && out[1] == 0.0f &&
        out[2] == 0.0f && out[3] == 1.0f)
        out[0] = out[1] = out[2] = 1.0f;
}

void rsx_vertex_fetch_plan_init(
    rsx_vertex_fetch_plan* plan, const rsx_dispatch* rsx,
    const rsx_vertex_layout_plan* layout,
    rsx_vertex_guest_ptr_fn guest_ptr, void* guest_user)
{
    if (!plan || !rsx || !layout)
        return;
    memset(plan, 0, sizeof(*plan));
    plan->layout = *layout;
    plan->base_offset = rsx_dsp_vertex_data_base_offset(rsx);
    plan->divider_mask = rsx_dsp_reg(rsx, 0x1FC0);
    plan->guest_ptr = guest_ptr;
    plan->guest_user = guest_user;
    for (u32 attr = 0; attr < RSX_DSP_NUM_VERTEX_ATTR; attr++) {
        rsx_vertex_fetch_attr* fetch = &plan->attr[attr];
        rsx_dsp_get_vertex_attr(rsx, attr, &fetch->desc);
        fetch->elem_size =
            rsx_vertex_attrib_size(fetch->desc.type, fetch->desc.size);
        /* Stride 0 is not "tightly packed": every vertex reads the SAME
         * element, a per-draw constant. A Crack in Time draws each particle
         * as a quad whose centre, size and colour are stride-0 attributes;
         * reading consecutive elements gave three of the four corners the
         * memory after it, and fire, projectiles and sparks drew nothing. */
        fetch->stride = fetch->desc.stride;
        rsx_vertex_fetch_default(rsx, attr, fetch->default_value);
        /* RSX_STRIDE0=reg (experiment): a stride-0 array reads the
         * attribute's VERTEX_DATA register instead of memory. */
        { static int s0 = -1;
          if (s0 < 0) { const char* e = getenv("RSX_STRIDE0"); s0 = (e && !strcmp(e, "reg")) ? 1 : 0; }
          if (s0 && !fetch->desc.stride && fetch->desc.type && fetch->desc.size) {
              fetch->desc.type = 0; fetch->desc.size = 0; fetch->elem_size = 0;
          } }
    }
}

u32 rsx_vertex_inline_layout(
    const rsx_dispatch* rsx, u32 offsets[RSX_DSP_NUM_VERTEX_ATTR])
{
    u32 packed = 0, declared = 0;
    for (u32 attr = 0; attr < RSX_DSP_NUM_VERTEX_ATTR; attr++) {
        rsx_dsp_vertex_attr desc;
        rsx_dsp_get_vertex_attr(rsx, attr, &desc);
        if (offsets)
            offsets[attr] = packed;
        if (!desc.type || !desc.size)
            continue;
        packed += rsx_vertex_attrib_size(desc.type, desc.size);
        if (desc.stride > declared)
            declared = desc.stride;
    }
    return declared ? declared : packed;
}

void rsx_vertex_fetch_plan_set_inline(
    rsx_vertex_fetch_plan* plan, const rsx_dispatch* rsx,
    const u8* data, u32 bytes)
{
    if (!plan)
        return;
    plan->inline_data = NULL;
    plan->inline_bytes = 0;
    if (!data || !bytes || !rsx)
        return;
    plan->inline_stride = rsx_vertex_inline_layout(rsx, plan->inline_off);
    plan->inline_data = data;
    plan->inline_bytes = bytes;
}

void rsx_vertex_fetch_plan_prepare(
    rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* refs, u32 count)
{
    if (!plan)
        return;
    /* 0.2.0.28: a per-vertex attribute's elements are (vertex_id + base_index) & 0xFFFFF whatever the
     * attribute (rsx_vertex_element_index), so their range is found once for all of them -- it was a
     * pass over every reference for each attribute (6-11 a draw at the galacton_ship spawn view: 1.6%
     * of the walker in the 0.2.0.27 profile). Attributes with a frequency divider still pass alone. */
    int pv_done = 0;
    u32 pv_first = UINT_MAX, pv_last = 0;
    for (u32 slot = 0; slot < plan->layout.count; slot++) {
        const u32 attr = plan->layout.attrs[slot];
        rsx_vertex_fetch_attr* fetch = &plan->attr[attr];
        fetch->stable_base = NULL;
        fetch->stable_first = 0;
        fetch->stable_last = 0;
        if (!refs || !count ||
            !fetch->desc.type || !fetch->desc.size || !fetch->elem_size)
            continue;

        /* INLINE_ARRAY: the stream is already one contiguous, correctly
         * strided array per attribute, which is exactly what stable_base
         * describes -- so it needs no resolver and no bounds fallback, only
         * the right base. */
        if (plan->inline_data) {
            const u32 stride =
                plan->inline_stride ? plan->inline_stride
                : (fetch->stride ? fetch->stride : fetch->elem_size);
            const u32 off = plan->inline_off[attr];
            if (!stride || off + fetch->elem_size > stride)
                continue;
            const u32 verts = plan->inline_bytes / stride;
            if (!verts)
                continue;
            fetch->stride = stride;
            fetch->stable_base = plan->inline_data + off;
            fetch->stable_first = 0;
            fetch->stable_last = verts - 1;
            continue;
        }

        if (!plan->guest_ptr)
            continue;

        u32 first = UINT_MAX;
        u32 last = 0;
        if (rsx_vertex_freq_plain(fetch->desc.frequency, (plan->divider_mask >> attr) & 1u)) {
            if (!pv_done) {
                for (u32 i = 0; i < count; i++) {
                    const u32 element = (refs[i].vertex_id + refs[i].base_index) & 0x000FFFFFu;
                    if (element < pv_first) pv_first = element;
                    if (element > pv_last) pv_last = element;
                }
                pv_done = 1;
            }
            first = pv_first; last = pv_last;
        } else
        for (u32 i = 0; i < count; i++) {
            const u32 element = rsx_vertex_element_index(
                refs[i].vertex_id, refs[i].base_index,
                fetch->desc.frequency,
                (plan->divider_mask >> attr) & 1u);
            if (element < first) first = element;
            if (element > last) last = element;
        }

        const u64 prefix = rsx_dsp_resolve_vertex_offset(
            plan->base_offset, fetch->desc.offset);
        const u64 start = prefix + (u64)first * fetch->stride;
        const u64 end =
            prefix + (u64)last * fetch->stride + fetch->elem_size;
        if (start > UINT_MAX || end > 0x100000000ull || end <= start ||
            end - start > UINT_MAX)
            continue;

        const u8* base = plan->guest_ptr(
            plan->guest_user, fetch->desc.location, (u32)start,
            (u32)(end - start));
        if (!base)
            continue;
        fetch->stable_base = base;
        fetch->stable_first = first;
        fetch->stable_last = last;
    }
}

/* One attribute of one vertex, exactly as rsx_vertex_fetch_one does it. */
static int rsx_vertex_fetch_attr_value(
    const rsx_vertex_fetch_plan* plan, u32 attr,
    const rsx_vertex_ref* ref, float* value)
{
    const rsx_vertex_fetch_attr* fetch = &plan->attr[attr];
    if (!fetch->desc.type || !fetch->desc.size) {
        memcpy(value, fetch->default_value, 16);
        return 1;
    }

    const u32 element = rsx_vertex_element_index(
        ref->vertex_id, ref->base_index, fetch->desc.frequency,
        (plan->divider_mask >> attr) & 1u);
    const u8* source = NULL;
    if (fetch->stable_base &&
        element >= fetch->stable_first && element <= fetch->stable_last) {
        source = fetch->stable_base +
            (u64)(element - fetch->stable_first) * fetch->stride;
    } else if (plan->inline_data) {
        /* An inline draw has no vertex array to fall back to: the array
         * offsets still hold whatever the last ordinary draw bound, and
         * reading them would feed this draw another mesh's vertices.
         * An attribute the stream does not supply gets its default,
         * which is what the hardware feeds. */
        source = NULL;
    } else if (plan->guest_ptr) {
        const u32 offset =
            rsx_dsp_resolve_vertex_offset(plan->base_offset,
                                          fetch->desc.offset) +
            element * fetch->stride;
        source = plan->guest_ptr(
            plan->guest_user, fetch->desc.location, offset,
            fetch->elem_size);
    }

    if (source && rsx_vertex_decode_element(
            fetch->desc.type, fetch->desc.size, source, value))
        return 1;
    if (attr == 0)
        return 0;
    memcpy(value, fetch->default_value, 16);
    return 1;
}

int rsx_vertex_fetch_one(
    const rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* ref, u8* out)
{
    if (!plan || !ref || (!out && plan->layout.stride))
        return 0;
    for (u32 slot = 0; slot < plan->layout.count; slot++)
        if (!rsx_vertex_fetch_attr_value(plan, plan->layout.attrs[slot], ref,
                                   (float*)(out + slot * 16u)))
            return 0;
    return 1;
}

/* An element outside the span prepare mapped: the per-element path.
 * 1 = done, 0 = no way here (the caller fetches this attribute per vertex),
 * -1 = the draw fails (attribute 0 unreadable). */
static int rsx_vertex_fetch_slot_slow(
    const rsx_vertex_fetch_plan* plan, const rsx_vertex_fetch_attr* fetch,
    u32 attr, u32 element, float* v)
{
    if (!plan->guest_ptr) return 0;
    const u8* src = plan->guest_ptr(plan->guest_user, fetch->desc.location,
        rsx_dsp_resolve_vertex_offset(plan->base_offset, fetch->desc.offset) + element * fetch->stride, fetch->elem_size);
    if (!src || !rsx_vertex_decode_element(fetch->desc.type, fetch->desc.size, src, v)) {
        if (attr == 0) return -1;
        memcpy(v, fetch->default_value, 16);
    }
    return 1;
}

/* One attribute for every reference whose element lies in the attribute's
 * stable span. Results are bit-identical to rsx_vertex_decode_element.
 * 0 = format not handled here.
 *
 * The format switch, the component count and the frequency rule are decided
 * once per attribute, not once per vertex: the loop used to switch on the
 * type for every vertex, and with `out` a byte pointer (it may alias
 * anything) every field of the plan was loaded again each time round. It is
 * the render thread's biggest single function (8.6% of it at the owner's
 * worst spot, v113-android.35 profile). tests/test_vertex_fetch_fast.c
 * checks it byte for byte against the old loop. */
#define RSX_FETCH_SPAN_LOOP(BODY)                                                   \
    for (u32 i = 0; i < count; i++) {                                              \
        const u32 element = per_vertex                                             \
            ? ((refs[i].vertex_id + refs[i].base_index) & 0x000FFFFFu)              \
            : rsx_vertex_element_index(refs[i].vertex_id, refs[i].base_index,      \
                                       freq, modulo);                              \
        float* const v = (float*)(out + (u64)i * vstride);                         \
        if (__builtin_expect(element < first || element > last, 0)) {              \
            const int r_ = rsx_vertex_fetch_slot_slow(plan, fetch, attr, element, v); \
            if (r_ <= 0) return r_;                                                 \
            continue;                                                              \
        }                                                                          \
        const u8* const src = base + (u64)(element - first) * stride;             \
        BODY                                                                       \
    }
static inline float rsx_fetch_bef32(const u8* p)
{
    u32 w; memcpy(&w, p, 4);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    w = __builtin_bswap32(w);
#else
    w = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
#endif
    float f; memcpy(&f, &w, 4); return f;
}
#if defined(__aarch64__) && !defined(RSX_FETCH_SCALAR)
/* 0.2.0.21: the per-vertex bodies below in NEON, lane for lane the scalar ones (rsx_compact_be_f16's
 * flush of zero-exponent halves included, so not the FCVT instruction): one load of exactly the
 * attribute's bytes (nothing past them is read), the components converted together, one 16-byte store
 * with the (0, 0, 0, 1) defaults in the lanes from n on. Divisions stay divisions (vdivq_f32 rounds as
 * the scalar division does). Vertex conversion was ~6% of the walker in the 0.2.0.20 profiles, the
 * half-float helper alone 2%. tests/test_vertex_fetch_fast.c, built for arm64 and run on the device,
 * checks them byte for byte against the scalar loop; -DRSX_FETCH_SCALAR keeps the scalar bodies. */
#include <arm_neon.h>
#define RSX_FETCH_NEON 1
/* `bytes` (0..8, a constant of the attribute) from p into the low bytes of a u64, in memory order. */
static inline __attribute__((always_inline)) u64 rsx_fetch_ld8(const u8* p, u32 bytes)
{
    u64 t = 0;
    switch (bytes) {
    case 8: memcpy(&t, p, 8); break;
    case 6: { u32 a; u16 b; memcpy(&a, p, 4); memcpy(&b, p + 4, 2); t = (u64)a | ((u64)b << 32); } break;
    case 4: { u32 a; memcpy(&a, p, 4); t = a; } break;
    case 3: { u16 a; memcpy(&a, p, 2); t = (u64)a | ((u64)p[2] << 16); } break;
    case 2: { u16 a; memcpy(&a, p, 2); t = a; } break;
    case 1: t = p[0]; break;
    default: break;
    }
    return t;
}
/* rsx_compact_be_f16 on four lanes (h: the half's 16 bits, already in host order). */
static inline float32x4_t rsx_fetch_f16x4(uint32x4_t h)
{
    const uint32x4_t sign = vshlq_n_u32(vandq_u32(h, vdupq_n_u32(0x8000u)), 16);
    const uint32x4_t em = vandq_u32(h, vdupq_n_u32(0x7FFFu));
    const uint32x4_t normal = vaddq_u32(vshlq_n_u32(em, 13), vdupq_n_u32(112u << 23));
    const uint32x4_t special = vorrq_u32(vdupq_n_u32(0x7F800000u), vshlq_n_u32(vandq_u32(em, vdupq_n_u32(0x3FFu)), 13));
    uint32x4_t r = vbslq_u32(vcgeq_u32(em, vdupq_n_u32(0x7C00u)), special, normal);
    r = vbicq_u32(r, vcltq_u32(em, vdupq_n_u32(0x0400u)));
    return vreinterpretq_f32_u32(vorrq_u32(sign, r));
}
/* n big-endian 16-bit components, as u16 lanes in host order (lanes from n on: 0). */
static inline __attribute__((always_inline)) uint16x4_t rsx_fetch_be16x4(const u8* src, u32 n)
{
    return vreinterpret_u16_u8(vrev16_u8(vcreate_u8(rsx_fetch_ld8(src, 2u * n))));
}
#else
#define RSX_FETCH_NEON 0
#endif
static int rsx_vertex_fetch_slot_fast(
    const rsx_vertex_fetch_plan* plan, const rsx_vertex_fetch_attr* fetch,
    u32 attr, const rsx_vertex_ref* refs, u32 count, u8* out, u32 vstride)
{
    const u32 type = fetch->desc.type;
    const u32 n = fetch->desc.size < 4 ? fetch->desc.size : 4;
    const u32 freq = fetch->desc.frequency;
    const u32 modulo = (plan->divider_mask >> attr) & 1u;
    const int per_vertex = rsx_vertex_freq_plain(freq, modulo);
    const u8* const base = fetch->stable_base;
    const u32 first = fetch->stable_first, last = fetch->stable_last, stride = fetch->stride;
#if RSX_FETCH_NEON
    static const u32 k_lane[4] = { 0u, 1u, 2u, 3u };
    const uint32x4_t keep = vcltq_u32(vld1q_u32(k_lane), vdupq_n_u32(n));   /* lanes below n */
    static const float k_dflt[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    const float32x4_t dflt = vld1q_f32(k_dflt);
#endif
    switch (type) {
    case RSX_VTX_TYPE_FLOAT:
        /* The common case by far: words byte-swapped, the rest of the vector (0, 0, 0, 1). */
        switch (n) {
#if RSX_FETCH_NEON
        case 4: RSX_FETCH_SPAN_LOOP({ vst1q_f32(v, vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(src)))); }) break;
        case 3: RSX_FETCH_SPAN_LOOP({ u32 c2; memcpy(&c2, src + 8, 4);
                                      const float32x4_t x = vreinterpretq_f32_u8(vrev32q_u8(vcombine_u8(vld1_u8(src), vcreate_u8((u64)c2))));
                                      vst1q_f32(v, vbslq_f32(keep, x, dflt)); }) break;
        case 2: RSX_FETCH_SPAN_LOOP({ const float32x4_t x = vreinterpretq_f32_u8(vrev32q_u8(vcombine_u8(vld1_u8(src), vcreate_u8(0))));
                                      vst1q_f32(v, vbslq_f32(keep, x, dflt)); }) break;
#else
        case 4: RSX_FETCH_SPAN_LOOP({ v[0] = rsx_fetch_bef32(src); v[1] = rsx_fetch_bef32(src + 4);
                                      v[2] = rsx_fetch_bef32(src + 8); v[3] = rsx_fetch_bef32(src + 12); }) break;
        case 3: RSX_FETCH_SPAN_LOOP({ v[0] = rsx_fetch_bef32(src); v[1] = rsx_fetch_bef32(src + 4);
                                      v[2] = rsx_fetch_bef32(src + 8); v[3] = 1.0f; }) break;
        case 2: RSX_FETCH_SPAN_LOOP({ v[0] = rsx_fetch_bef32(src); v[1] = rsx_fetch_bef32(src + 4);
                                      v[2] = 0.0f; v[3] = 1.0f; }) break;
#endif
        case 1: RSX_FETCH_SPAN_LOOP({ v[0] = rsx_fetch_bef32(src); v[1] = v[2] = 0.0f; v[3] = 1.0f; }) break;
        default: RSX_FETCH_SPAN_LOOP({ (void)src; v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f; }) break;
        }
        return 1;
#if RSX_FETCH_NEON
    case RSX_VTX_TYPE_HALF:
        RSX_FETCH_SPAN_LOOP({ const float32x4_t x = rsx_fetch_f16x4(vmovl_u16(rsx_fetch_be16x4(src, n)));
                              vst1q_f32(v, vbslq_f32(keep, x, dflt)); })
        return 1;
    case RSX_VTX_TYPE_UNORM8:
        RSX_FETCH_SPAN_LOOP({ const uint32x4_t b = vmovl_u16(vget_low_u16(vmovl_u8(vcreate_u8(rsx_fetch_ld8(src, n)))));
                              const float32x4_t x = vdivq_f32(vcvtq_f32_u32(b), vdupq_n_f32(255.0f));
                              vst1q_f32(v, vbslq_f32(keep, x, dflt)); })
        return 1;
    case RSX_VTX_TYPE_UINT8:
        RSX_FETCH_SPAN_LOOP({ const uint32x4_t b = vmovl_u16(vget_low_u16(vmovl_u8(vcreate_u8(rsx_fetch_ld8(src, n)))));
                              vst1q_f32(v, vbslq_f32(keep, vcvtq_f32_u32(b), dflt)); })
        return 1;
    case RSX_VTX_TYPE_SNORM16:
        RSX_FETCH_SPAN_LOOP({ const int32x4_t w = vmovl_s16(vreinterpret_s16_u16(rsx_fetch_be16x4(src, n)));
                              const float32x4_t x = vdivq_f32(vcvtq_f32_s32(w), vdupq_n_f32(32767.0f));
                              vst1q_f32(v, vbslq_f32(keep, x, dflt)); })
        return 1;
    case RSX_VTX_TYPE_SINT16:
        RSX_FETCH_SPAN_LOOP({ const int32x4_t w = vmovl_s16(vreinterpret_s16_u16(rsx_fetch_be16x4(src, n)));
                              vst1q_f32(v, vbslq_f32(keep, vcvtq_f32_s32(w), dflt)); })
        return 1;
#else
    case RSX_VTX_TYPE_HALF:
        RSX_FETCH_SPAN_LOOP({ v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
                              for (u32 c = 0; c < n; c++) v[c] = rsx_compact_be_f16(src + c * 2); })
        return 1;
    case RSX_VTX_TYPE_UNORM8:
        RSX_FETCH_SPAN_LOOP({ v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
                              for (u32 c = 0; c < n; c++) v[c] = src[c] / 255.0f; })
        return 1;
    case RSX_VTX_TYPE_UINT8:
        RSX_FETCH_SPAN_LOOP({ v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
                              for (u32 c = 0; c < n; c++) v[c] = (float)src[c]; })
        return 1;
    case RSX_VTX_TYPE_SNORM16:
        RSX_FETCH_SPAN_LOOP({ v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
                              for (u32 c = 0; c < n; c++) v[c] = (s16)((src[c * 2] << 8) | src[c * 2 + 1]) / 32767.0f; })
        return 1;
    case RSX_VTX_TYPE_SINT16:
        RSX_FETCH_SPAN_LOOP({ v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f;
                              for (u32 c = 0; c < n; c++) v[c] = (float)(s16)((src[c * 2] << 8) | src[c * 2 + 1]); })
        return 1;
#endif
    case RSX_VTX_TYPE_CMP32:
        /* rsx_vertex_decode_element's CMP32 case, inline (0.2.0.3: it was a call, its loop and its
         * type switch for every vertex -- the span loop's hottest line at 12-25k draws a frame). */
        if (!n) { RSX_FETCH_SPAN_LOOP({ (void)src; v[0] = v[1] = v[2] = 0.0f; v[3] = 1.0f; }) return 1; }
#if RSX_FETCH_NEON
        {   /* x, y, z sign-extended from bits 0-10, 11-21, 22-31: shifted up to bit 31, then down arithmetically */
            static const s32 k_up[4] = { 21, 10, 0, 0 }, k_down[4] = { -21, -21, -22, 0 };
            static const float k_div[4] = { 1023.0f, 1023.0f, 511.0f, 1.0f };
            static const u32 k_w[4] = { 0u, 0u, 0u, 0xFFFFFFFFu };
            const int32x4_t up = vld1q_s32(k_up), down = vld1q_s32(k_down);
            const float32x4_t div = vld1q_f32(k_div), one = vdupq_n_f32(1.0f);
            const uint32x4_t w_lane = vld1q_u32(k_w);
            RSX_FETCH_SPAN_LOOP({ u32 word; memcpy(&word, src, 4); word = __builtin_bswap32(word);
                                  const int32x4_t xyz = vshlq_s32(vshlq_s32(vdupq_n_s32((s32)word), up), down);
                                  vst1q_f32(v, vbslq_f32(w_lane, one, vdivq_f32(vcvtq_f32_s32(xyz), div))); })
            return 1;
        }
#endif
        RSX_FETCH_SPAN_LOOP({ const u32 word = ((u32)src[0] << 24) | ((u32)src[1] << 16) | ((u32)src[2] << 8) | (u32)src[3];
                              s32 x = (s32)(word & 0x7FF); s32 y = (s32)((word >> 11) & 0x7FF); s32 z = (s32)((word >> 22) & 0x3FF);
                              if (x & 0x400) x -= 0x800;
                              if (y & 0x400) y -= 0x800;
                              if (z & 0x200) z -= 0x400;
                              v[0] = (float)x / 1023.0f; v[1] = (float)y / 1023.0f; v[2] = (float)z / 511.0f; v[3] = 1.0f; })
        return 1;
    default:
        return 0;
    }
}
#undef RSX_FETCH_SPAN_LOOP

/* Every attribute of references [0, count) (the body of rsx_vertex_fetch_many). */
static int rsx_vertex_fetch_run(
    const rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* refs, u32 count,
    u8* out, u32 vstride)
{
    for (u32 slot = 0; slot < plan->layout.count; slot++) {
        const u32 attr = plan->layout.attrs[slot];
        const rsx_vertex_fetch_attr* fetch = &plan->attr[attr];
        u8* col = out + slot * 16u;
        if (!fetch->desc.type || !fetch->desc.size) {
            for (u32 i = 0; i < count; i++) memcpy(col + (u64)i * vstride, fetch->default_value, 16);
            continue;
        }
        if (fetch->stable_base && !plan->inline_data) {
            const int r = rsx_vertex_fetch_slot_fast(plan, fetch, attr, refs, count, col, vstride);
            if (r < 0) return 0;
            if (r > 0) continue;
        }
        /* Inline streams, unmapped spans and unknown formats: per vertex. */
        rsx_vertex_fetch_plan one = *plan;
        one.layout.count = 1;
        one.layout.attrs[0] = (u8)attr;
        one.layout.stride = 16;
        for (u32 i = 0; i < count; i++)
            if (!rsx_vertex_fetch_one(&one, &refs[i], col + (u64)i * vstride))
                return 0;
    }
    return 1;
}

/* 0.2.0.28: the attributes are converted a block of vertices at a time. Each attribute's pass wrote 16
 * bytes of every vertex across the whole output (stride 96-176 bytes at the galacton_ship spawn view,
 * 6-11 attributes, ~44 KB of input and 2-4 times that out for a new buffer) and read the interleaved
 * input again: 6-11 sweeps of a block that does not stay in L1. A block of RACACIT_FETCH_CHUNK vertices
 * (default 128; 0 = the whole draw at once, as before) keeps both in L1 across its attributes. On the
 * Thor (tests/bench_fetch_chunk.c, 11 attributes): 1.22-1.26x on a mid core for 400-1,500 vertices, 1.04x on
 * the big core; under ~128 vertices nothing to gain (one block). The same
 * bytes come out (an attribute 0 that fails still fails the draw: a failed block returns at once, and
 * nothing reads the output then). */
static u32 s_fetch_chunk = ~0u;
int rsx_vertex_fetch_many(
    const rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* refs, u32 count,
    u8* out)
{
    if (!plan || (!refs && count))
        return 0;
    const u32 vstride = plan->layout.stride;
    if (!vstride || !count)
        return 1;
    if (!out)
        return 0;
    if (__builtin_expect(s_fetch_chunk == ~0u, 0)) {
        const char* e = getenv("RACACIT_FETCH_CHUNK");
        const long v = e && *e ? strtol(e, NULL, 10) : 128;
        s_fetch_chunk = v > 0 && v < 1000000 ? (u32)v : 0u;
    }
    const u32 chunk = s_fetch_chunk && plan->layout.count > 1 ? s_fetch_chunk : count;
    for (u32 b = 0; b < count; b += chunk) {
        const u32 n = count - b < chunk ? count - b : chunk;
        if (!rsx_vertex_fetch_run(plan, refs + b, n, out + (u64)b * vstride, vstride))
            return 0;
    }
    return 1;
}

static u64 rsx_vertex_remap_hash(u64 value)
{
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdull;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ull;
    value ^= value >> 33;
    return value;
}

int rsx_vertex_remap_build(
    rsx_vertex_remap* remap, rsx_vertex_ref* refs, u32 count,
    u32* unique_count)
{
    if (!remap || (!refs && count) || !unique_count)
        return 0;
    *unique_count = count;
    if (!count)
        return 1;

    if (count > remap->occurrence_capacity) {
        u32* occurrences = (u32*)realloc(
            remap->occurrence_to_unique, (size_t)count * sizeof(u32));
        if (!occurrences)
            return 0;
        remap->occurrence_to_unique = occurrences;
        remap->occurrence_capacity = count;
    }

    if (count > UINT_MAX / 2u)
        return 0;
    u32 slot_capacity = 16u;
    const u32 required_slots = count * 2u;
    while (slot_capacity < required_slots) {
        if (slot_capacity > UINT_MAX / 2u)
            return 0;
        slot_capacity *= 2u;
    }
    if (slot_capacity > remap->slot_capacity) {
        rsx_vertex_remap_slot* slots = (rsx_vertex_remap_slot*)realloc(
            remap->slots, (size_t)slot_capacity * sizeof(*slots));
        if (!slots)
            return 0;
        remap->slots = slots;
        remap->slot_capacity = slot_capacity;
        memset(remap->slots, 0,
               (size_t)remap->slot_capacity * sizeof(*remap->slots));
        remap->generation = 1u;
    } else {
        remap->generation++;
        if (!remap->generation) {
            memset(remap->slots, 0,
                   (size_t)remap->slot_capacity * sizeof(*remap->slots));
            remap->generation = 1u;
        }
    }

    u32 unique = 0;

    /* One base index and a compact id range (an ordinary indexed mesh): a
     * table indexed by the id itself, no hashing or probing. Same first-use
     * numbering as the hash path below. */
    {
        u32 lo = refs[0].vertex_id, hi = lo, same_base = 1;
        const u32 b0 = refs[0].base_index;
        for (u32 i = 1; i < count; i++) {
            const u32 v = refs[i].vertex_id;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
            same_base &= refs[i].base_index == b0;
        }
        const u64 range = (u64)hi - lo + 1u;
        if (same_base && range <= (u64)count * 4u + 4096u) {
            if (range > remap->direct_capacity) {
                u64* d = (u64*)realloc(remap->direct, (size_t)range * sizeof(u64));
                if (!d) goto hashed;
                memset(d + remap->direct_capacity, 0,
                       (size_t)(range - remap->direct_capacity) * sizeof(u64));
                remap->direct = d;
                remap->direct_capacity = (u32)range;
            }
            if (remap->generation == 1u)       /* the slots were just cleared: so is this */
                memset(remap->direct, 0, (size_t)remap->direct_capacity * sizeof(u64));
            const u64 gen = (u64)remap->generation << 32;
            for (u32 occurrence = 0; occurrence < count; occurrence++) {
                const rsx_vertex_ref ref = refs[occurrence];
                u64* d = &remap->direct[ref.vertex_id - lo];
                if ((*d & 0xFFFFFFFF00000000ull) != gen) {
                    *d = gen | unique;
                    refs[unique] = ref;
                    remap->occurrence_to_unique[occurrence] = unique;
                    unique++;
                } else {
                    remap->occurrence_to_unique[occurrence] = (u32)*d;
                }
            }
            *unique_count = unique;
            return 1;
        }
    }
hashed:;
    const u32 mask = remap->slot_capacity - 1u;
    for (u32 occurrence = 0; occurrence < count; occurrence++) {
        const rsx_vertex_ref ref = refs[occurrence];
        const u64 key = ((u64)ref.base_index << 32) | ref.vertex_id;
        u32 slot_index = (u32)rsx_vertex_remap_hash(key) & mask;
        for (;;) {
            rsx_vertex_remap_slot* slot = &remap->slots[slot_index];
            if (slot->generation != remap->generation) {
                slot->key = key;
                slot->value = unique;
                slot->generation = remap->generation;
                refs[unique] = ref;
                remap->occurrence_to_unique[occurrence] = unique;
                unique++;
                break;
            }
            if (slot->key == key) {
                remap->occurrence_to_unique[occurrence] = slot->value;
                break;
            }
            slot_index = (slot_index + 1u) & mask;
        }
    }
    *unique_count = unique;
    return 1;
}

u32 rsx_vertex_remap_index(
    const rsx_vertex_remap* remap, u32 occurrence)
{
    return remap && occurrence < remap->occurrence_capacity
        ? remap->occurrence_to_unique[occurrence] : occurrence;
}

void rsx_vertex_remap_destroy(rsx_vertex_remap* remap)
{
    if (!remap)
        return;
    free(remap->occurrence_to_unique);
    free(remap->slots);
    free(remap->direct);
    memset(remap, 0, sizeof(*remap));
}

int rsx_vertex_topology_plan(
    u32 primitive, int refs_remapped, int* indexed)
{
    if (!indexed)
        return 0;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES:
        *indexed = refs_remapped != 0;
        return 1;
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_QUADS:
        *indexed = 1;
        return 1;
    default:
        *indexed = 0;
        return 0;
    }
}
