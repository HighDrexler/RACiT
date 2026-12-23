/*
 * luna_prx.cpp -- the module loader for LunaSDK mods (luna_prx.h).
 *
 * The format is LunaSDK's docs/prx-format.md: a debug-signed SELF (nothing in
 * it is encrypted) around an ELF of type 0xFFA4, with the module's segments
 * and one segment of relocations. The segments keep their distance to each
 * other, at a new base; module_start comes from the management export.
 */
#include <cstdio>
#include <cstring>
#include <vector>

#include "luna_prx.h"

namespace {

constexpr uint32_t PT_LOAD = 1, PT_RELOC = 0x700000A4u, PF_X = 1;
constexpr uint32_t kMaxModule = 16u << 20;
constexpr uint32_t NID_START = 0xBC9A0086u;

struct Bytes {
    const uint8_t* p; size_t n;
    bool has(uint64_t at, uint64_t len) const { return at <= n && len <= n - at; }
    uint64_t get(uint64_t at, unsigned len) const { uint64_t v = 0; for (unsigned i = 0; i < len; i++) v = v << 8 | p[at + i]; return v; }
};

struct Seg { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz; const uint8_t* data; };

} // namespace

bool luna_prx_load(const uint8_t* file, size_t size, uint8_t* guest_base, uint32_t (*alloc)(uint32_t),
                   LunaPrx* out, std::string* error)
{
    auto fail = [&](const char* why) { *error = why; return false; };
    const Bytes f{ file, size };
    uint64_t ehdr = 0, phdr = 0, hsize = 0, ext = 0;

    /* ---- SELF ---- */
    if (f.has(0, 0x70) && f.get(0, 4) == 0x53434500u) {
        if (!(f.get(8, 2) & 0x8000)) return fail("the module is encrypted (retail signed)");
        hsize = f.get(0x10, 8);
        ehdr = f.get(0x30, 8);
        phdr = f.get(0x38, 8);
        ext = f.get(0x48, 8);
    }
    if (!f.has(ehdr, 0x40) || f.get(ehdr, 4) != 0x7F454C46u || file[ehdr + 4] != 2 || file[ehdr + 5] != 2)
        return fail("not a PS3 module");
    if (f.get(ehdr + 0x10, 2) != 0xFFA4 || f.get(ehdr + 0x12, 2) != 21) return fail("not a PS3 module (another kind of program)");
    if (!hsize) phdr = f.get(ehdr + 0x20, 8);

    /* ---- segments ---- */
    const unsigned phnum = (unsigned)f.get(ehdr + 0x38, 2);
    if (!phnum || phnum > 16 || !f.has(phdr, phnum * 0x38ull) || (hsize && !f.has(ext, phnum * 0x20ull))) return fail("damaged module (headers)");
    std::vector<Seg> load, reloc;
    uint64_t total = 0, info_at = 0;
    for (unsigned i = 0; i < phnum; i++) {
        const uint64_t h = phdr + i * 0x38ull;
        Seg s{ (uint32_t)f.get(h, 4), (uint32_t)f.get(h + 4, 4), f.get(h + 8, 8), f.get(h + 0x10, 8), f.get(h + 0x18, 8),
               f.get(h + 0x20, 8), f.get(h + 0x28, 8), nullptr };
        if (i == 0) info_at = s.paddr;
        if (s.type != PT_LOAD && s.type != PT_RELOC) continue;
        /* In a SELF each segment has its own place; where it names none, the
         * ELF is there whole, after the SELF's header. */
        uint64_t at = s.offset;
        if (hsize) {
            const uint64_t e = ext + i * 0x20ull, off = f.get(e, 8), len = f.get(e + 8, 8);
            if (len && off >= hsize) {
                if (f.get(e + 0x10, 4) == 2) return fail("the module is compressed");
                if (len < s.filesz) return fail("damaged module (segment size)");
                at = off;
            } else if (at > size) return fail("damaged module (segment)");
            else at += hsize;
        }
        if (!f.has(at, s.filesz)) return fail("damaged module (it ends too early)");
        s.data = file + at;
        if (s.type == PT_RELOC) { reloc.push_back(s); continue; }
        if (s.memsz < s.filesz || s.vaddr > kMaxModule || s.memsz > kMaxModule - s.vaddr) return fail("damaged module (segment size)");
        for (const Seg& o : load)
            if (s.vaddr < o.vaddr + o.memsz && o.vaddr < s.vaddr + s.memsz) return fail("damaged module (segments overlap)");
        if (s.vaddr + s.memsz > total) total = s.vaddr + s.memsz;
        load.push_back(s);
    }
    if (load.empty() || !total) return fail("damaged module (no code)");

    /* ---- into guest memory ---- */
    const uint32_t base = alloc((uint32_t)total);
    if (!base) return fail("no memory left for mods");
    uint8_t* const g = guest_base + base;
    const Bytes m{ g, (size_t)total };
    for (const Seg& s : load) memcpy(g + s.vaddr, s.data, (size_t)s.filesz);

    /* ---- relocations: {u64 offset, u16, u8 value segment, u8 patched segment, u32 type, u64 value} ---- */
    for (const Seg& r : reloc) {
        const Bytes b{ r.data, (size_t)r.filesz };
        for (uint64_t at = 0; at + 0x18 <= b.n; at += 0x18) {
            const uint64_t off = b.get(at, 8), value = b.get(at + 0x10, 8);
            const unsigned vs = r.data[at + 10], as = r.data[at + 11];
            const uint32_t type = (uint32_t)b.get(at + 12, 4);
            if (as >= load.size() || (vs != 0xFF && vs >= load.size())) return fail("damaged module (relocation segment)");
            const unsigned len = type == 38 || type == 44 ? 8 : type == 4 || type == 5 || type == 6 || type == 57 ? 2 : 4;
            if (off > load[as].memsz || len > load[as].memsz - off) return fail("damaged module (relocation outside its segment)");
            const uint64_t where = load[as].vaddr + off, addr = base + where;
            const uint64_t v = (vs == 0xFF ? 0 : base + load[vs].vaddr) + value, rel = v - addr;
            const uint64_t old = m.get(where, len);
            uint64_t n;
            switch (type) {
            case 1: case 38: n = v; break;
            case 4: n = v; break;
            case 5: n = v >> 16; break;
            case 6: n = (v + 0x8000) >> 16; break;
            case 57: n = (old & 3) | (v & 0xFFFC); break;
            case 10:
                if (rel + 0x2000000 >= 0x4000000) return fail("damaged module (branch out of range)");
                n = (old & ~0x03FFFFFCull) | (rel & 0x03FFFFFC); break;
            case 11:
                if (rel + 0x8000 >= 0x10000) return fail("damaged module (branch out of range)");
                n = (old & ~0xFFFCull) | (rel & 0xFFFC); break;
            case 44: n = rel; break;
            default: {
                char t[64]; snprintf(t, sizeof t, "unknown relocation type %u in the module", type);
                *error = t; return false;
            }
            }
            for (unsigned i = 0; i < len; i++) g[where + i] = (uint8_t)(n >> (8 * (len - 1 - i)));
        }
    }

    /* ---- module info: its place is a file offset inside the first segment ---- */
    if (info_at < load[0].offset || info_at - load[0].offset > load[0].filesz || load[0].filesz - (info_at - load[0].offset) < 0x34)
        return fail("damaged module (module info)");
    const uint64_t info = load[0].vaddr + (info_at - load[0].offset);
    char name[29] = {};
    memcpy(name, g + info + 4, 28);
    out->name = name;
    /* Addresses in the info and the export tables are relocated, so absolute. */
    auto local = [&](uint64_t a, uint64_t len, uint64_t& at) { at = a - base; return a >= base && m.has(at, len); };
    uint64_t es = m.get(info + 0x24, 4), ee = m.get(info + 0x28, 4), is = m.get(info + 0x2C, 4), ie = m.get(info + 0x30, 4), at;
    if (ie > is) return fail("the module uses PS3 system libraries, which mods cannot do here");
    if (ee < es || !local(es, ee - es, at)) return fail("damaged module (exports)");
    for (const uint64_t end = at + (ee - es); at + 0x1C <= end; ) {
        const unsigned len = g[at] ? g[at] : 0x2C;
        if (len < 0x1C || len > end - at) return fail("damaged module (exports)");
        if (m.get(at + 4, 2) & 0x8000) {
            const unsigned num = (unsigned)m.get(at + 6, 2);
            uint64_t nids, addrs, opd;
            if (!local(m.get(at + 0x14, 4), num * 4ull, nids) || !local(m.get(at + 0x18, 4), num * 4ull, addrs)) return fail("damaged module (exports)");
            for (unsigned i = 0; i < num; i++)
                if (m.get(nids + 4 * i, 4) == NID_START) {
                    if (!local(m.get(addrs + 4 * i, 4), 8, opd)) return fail("damaged module (module_start)");
                    out->start_code = (uint32_t)m.get(opd, 4);
                    out->start_toc = (uint32_t)m.get(opd + 4, 4);
                }
        }
        at += len;
    }
    out->base = base;
    out->size = (uint32_t)total;
    for (const Seg& s : load) if (s.flags & PF_X) { out->code_lo = base + (uint32_t)s.vaddr; out->code_hi = out->code_lo + (uint32_t)s.memsz; break; }
    if (out->start_code < out->code_lo || out->start_code >= out->code_hi || (out->start_code & 3)) return fail("the module has no module_start");
    return true;
}
