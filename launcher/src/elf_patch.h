#pragma once
// Turns one release's decrypted EBOOT.elf into another's with a patch made by scripts/make_elf_patch.py (the format
// is described there). For a game whose discs carry two near-identical programs: one build then plays both, always
// running the program it is made from. Every number in the patch is checked before it is used; the caller checks the
// SHA-256 of what comes out.
#include <cstdint>
#include <string>

struct ElfPatch {
    std::string from, to;   // SHA-256, lowercase hex
    uint32_t size = 0;      // of the program it makes
};
inline bool elf_patch_head(const std::string& p, ElfPatch* h)
{
    if (p.size() < 76 || p.compare(0, 8, "RACITEP1") != 0) return false;
    auto hex = [&](size_t o) { std::string s; for (size_t i = o; i < o + 32; i++) { s += "0123456789abcdef"[(unsigned char)p[i] >> 4]; s += "0123456789abcdef"[p[i] & 15]; } return s; };
    h->from = hex(8); h->to = hex(40); h->size = 0;
    for (int i = 0; i < 4; i++) h->size |= (uint32_t)(unsigned char)p[72 + i] << (8 * i);
    return h->size > 0 && h->size <= (64u << 20);
}
// "" = *out is the new program; otherwise what is wrong with the patch.
inline std::string elf_patch_apply(const std::string& from, const std::string& p, std::string* out)
{
    ElfPatch h;
    out->clear();
    if (!elf_patch_head(p, &h)) return "it is not a program patch";
    size_t q = 76;
    bool ok = true;
    auto num = [&]() -> uint64_t {
        uint64_t v = 0;
        for (int k = 0; k < 35; k += 7) {
            if (q >= p.size()) break;
            const unsigned char c = (unsigned char)p[q++];
            v |= (uint64_t)(c & 127) << k;
            if (c < 128) return v;
        }
        ok = false;
        return 0;
    };
    out->reserve(h.size);
    int64_t shift = 0;
    while (out->size() < h.size) {
        const uint64_t n = num(), z = num(), m = num();
        shift += (z & 1) ? -(int64_t)((z + 1) >> 1) : (int64_t)(z >> 1);
        const int64_t at = (int64_t)out->size() + shift;
        if (!ok || !(n + m) || n + m > h.size - out->size() || m > p.size() - q ||
            (n && (at < 0 || (uint64_t)at > from.size() || n > from.size() - (uint64_t)at))) { out->clear(); return "it is damaged"; }
        if (n) out->append(from, (size_t)at, (size_t)n);
        for (uint64_t k = 0; k < m; k++, q++) {
            const int64_t f = at + (int64_t)(n + k);
            out->push_back((char)(unsigned char)((unsigned char)p[q] + (f >= 0 && (uint64_t)f < from.size() ? (unsigned char)from[(size_t)f] : 0)));
        }
    }
    if (q != p.size()) { out->clear(); return "it is damaged"; }
    return {};
}
