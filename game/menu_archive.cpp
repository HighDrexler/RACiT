/* Select the separately prepared menu archive for read-only game opens.
 *
 * RACACIT_MENU_ARCHIVE=<file> names an archive made by scripts/prepare_menu_keycaps.py.
 * Otherwise the game makes the same archive itself, the first time it opens
 * global_cached.psarc: the same steps as the script, with the compiled actions built
 * into the game. It's kept in a menu-keycaps folder next to the settings file and reused
 * while the original's size and time match. On by default on desktops (issue #22: the
 * menus showed controller buttons with a keyboard); RACACIT_MENU_KEYCAPS=0 turns it off.
 * Android needs RACACIT_MENU_KEYCAPS=1. */
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>
#include <zlib.h>
#ifdef _WIN32
#include <process.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define racit_getpid _getpid
#else
#include <csignal>
#include <cerrno>
#include <unistd.h>
#define racit_getpid getpid
#endif

static std::string s_menu_archive;
static std::atomic<bool> s_menu_active{false};
static bool s_menu_auto = false;
static std::filesystem::path s_menu_cache;

static const unsigned char k_menu_actions[] = {
#include "menu_keycaps_actions.inc"
};

namespace {

using Bytes = std::vector<unsigned char>;
constexpr uint64_t kMemberLimit = 8 * 1024 * 1024;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

uint64_t number(const unsigned char* p, int width)
{
    uint64_t value = 0;
    for (int i = 0; i < width; ++i) value = (value << 8) | p[i];
    return value;
}

void put(unsigned char* p, int width, uint64_t value)
{
    for (int i = width - 1; i >= 0; --i, value >>= 8) p[i] = (unsigned char)value;
}

uint32_t le32(const Bytes& data, size_t at)
{
    return data[at] | data[at + 1] << 8 | data[at + 2] << 16 | (uint32_t)data[at + 3] << 24;
}

void put_le32(Bytes& data, size_t at, uint32_t value)
{
    for (int i = 0; i < 4; ++i) data[at + i] = (unsigned char)(value >> (8 * i));
}

/* Inflates one zlib stream that must produce exactly `wanted` bytes and end there. */
Bytes inflate_exact(const unsigned char* src, size_t size, size_t wanted)
{
    Bytes out(wanted + 1);
    z_stream z{};
    require(inflateInit(&z) == Z_OK, "zlib init failed");
    z.next_in = const_cast<unsigned char*>(src);
    z.avail_in = (uInt)size;
    z.next_out = out.data();
    z.avail_out = (uInt)out.size();
    const int status = inflate(&z, Z_FINISH);
    const size_t produced = z.total_out;
    const bool all_in = z.avail_in == 0;
    inflateEnd(&z);
    require(status == Z_STREAM_END && all_in && produced == wanted, "invalid compressed data");
    out.resize(wanted);
    return out;
}

Bytes deflate9(const unsigned char* src, size_t size)
{
    uLongf length = compressBound((uLong)size);
    Bytes out(length);
    require(compress2(out.data(), &length, src, (uLong)size, 9) == Z_OK, "zlib compress failed");
    out.resize(length);
    return out;
}

struct Member { uint64_t first, length, offset; std::vector<uint32_t> sizes; uint64_t span; };

struct Archive {
    std::FILE* file = nullptr;
    std::array<unsigned char, 32> header{};
    uint32_t toc_size = 0, entry_size = 0, count = 0, block = 0;
    int width = 2;
    Bytes toc;
    uint64_t length = 0;
    std::vector<Member> members;

    explicit Archive(std::FILE* f) : file(f)
    {
        require(std::fread(header.data(), 1, 32, file) == 32 && !std::memcmp(header.data(), "PSAR", 4) &&
                !std::memcmp(header.data() + 8, "zlib", 4), "expected a zlib PSARC archive");
        toc_size = (uint32_t)number(&header[12], 4);
        entry_size = (uint32_t)number(&header[16], 4);
        count = (uint32_t)number(&header[20], 4);
        block = (uint32_t)number(&header[24], 4);
        require(toc_size >= 32 && toc_size <= 64u * 1024 * 1024 && entry_size >= 30 && count > 0 &&
                uint64_t(count) * entry_size <= toc_size - 32 && block > 0 && block <= 1024 * 1024,
                "invalid archive table");
        width = block <= 65536 ? 2 : 3;
        toc.resize(toc_size - 32);
        require(std::fread(toc.data(), 1, toc.size(), file) == toc.size(), "truncated archive table");
        std::fseek(file, 0, SEEK_END);
        length = (uint64_t)std::ftell(file);
        for (uint32_t index = 0; index < count; ++index) {
            const unsigned char* entry = &toc[size_t(index) * entry_size];
            Member m{number(entry + 16, 4), number(entry + 20, 5), number(entry + 25, 5), {}, 0};
            const uint64_t blocks = (m.length + block - 1) / block;
            const uint64_t table = uint64_t(count) * entry_size + m.first * width;
            require(table + blocks * width <= toc.size(), "member exceeds block table");
            for (uint64_t p = table; p < table + blocks * width; p += width) {
                uint32_t size = (uint32_t)number(&toc[p], width);
                if (!size) size = block;
                require(size <= block, "invalid member block size");
                m.sizes.push_back(size);
                m.span += size;
            }
            require(m.offset + m.span <= length && (!m.length || m.offset >= toc_size), "invalid member extent");
            members.push_back(std::move(m));
        }
    }

    Bytes read(uint32_t index)
    {
        const Member& m = members[index];
        require(m.length <= kMemberLimit, "menu or manifest exceeds 8 MiB");
        std::fseek(file, (long)m.offset, SEEK_SET);
        Bytes result;
        Bytes raw;
        for (uint32_t size : m.sizes) {
            raw.resize(size);
            require(std::fread(raw.data(), 1, size, file) == size, "truncated member");
            const size_t wanted = (size_t)std::min<uint64_t>(block, m.length - result.size());
            if (size != wanted) {
                Bytes plain = inflate_exact(raw.data(), size, wanted);
                result.insert(result.end(), plain.begin(), plain.end());
            } else {
                result.insert(result.end(), raw.begin(), raw.end());
            }
        }
        return result;
    }

    void copy(std::FILE* out, uint64_t start, uint64_t end)
    {
        require(end >= start, "replacement physical extents overlap");
        std::fseek(file, (long)start, SEEK_SET);
        std::vector<char> chunk(1024 * 1024);
        while (start < end) {
            const size_t n = std::fread(chunk.data(), 1, (size_t)std::min<uint64_t>(end - start, chunk.size()), file);
            require(n > 0, "truncated archive while copying");
            require(std::fwrite(chunk.data(), 1, n, out) == n, "write failed");
            start += n;
        }
    }

    /* Same layout rules as prepare_menu_keycaps.py's Archive.write. */
    void write(std::FILE* out, const std::map<uint32_t, Bytes>& replacements)
    {
        struct Encoded { Bytes data; std::vector<uint32_t> sizes; };
        std::map<uint32_t, Encoded> encoded;
        for (const auto& [index, data] : replacements) {
            Encoded e;
            for (size_t start = 0; start < data.size(); start += block) {
                const size_t n = std::min<size_t>(block, data.size() - start);
                Bytes z = deflate9(&data[start], n);
                const bool use_z = z.size() < n;
                const unsigned char* chunk = use_z ? z.data() : &data[start];
                const size_t chunk_size = use_z ? z.size() : n;
                e.data.insert(e.data.end(), chunk, chunk + chunk_size);
                e.sizes.push_back(uint32_t(chunk_size % block));
            }
            encoded[index] = std::move(e);
        }
        std::vector<uint32_t> by_first, by_offset;
        for (const auto& kv : encoded) { by_first.push_back(kv.first); by_offset.push_back(kv.first); }
        std::sort(by_first.begin(), by_first.end(), [&](uint32_t a, uint32_t b) { return members[a].first < members[b].first; });
        std::sort(by_offset.begin(), by_offset.end(), [&](uint32_t a, uint32_t b) { return members[a].offset < members[b].offset; });

        const size_t table = size_t(count) * entry_size;
        Bytes out_toc(toc.begin(), toc.begin() + table);
        size_t cursor = table;
        for (uint32_t index : by_first) {
            const Member& m = members[index];
            const size_t start = table + m.first * width;
            require(start >= cursor, "replacement block tables overlap");
            out_toc.insert(out_toc.end(), toc.begin() + cursor, toc.begin() + start);
            for (uint32_t size : encoded[index].sizes) {
                unsigned char w[3];
                put(w, width, size);
                out_toc.insert(out_toc.end(), w, w + width);
            }
            cursor = start + m.sizes.size() * width;
        }
        out_toc.insert(out_toc.end(), toc.begin() + cursor, toc.end());
        const int64_t toc_delta = int64_t(out_toc.size()) - int64_t(toc.size());

        for (uint32_t member = 0; member < count; ++member) {
            const Member& m = members[member];
            int64_t new_first = (int64_t)m.first;
            int64_t new_offset = (m.length || m.offset) ? int64_t(m.offset) + toc_delta : 0;
            for (uint32_t index : by_first) {
                const Member& old = members[index];
                const uint64_t old_end = old.offset + old.span;
                if (member != index && m.length) {
                    require(m.first + m.sizes.size() <= old.first || m.first >= old.first + old.sizes.size(),
                            "replacement shares another member block table");
                    require(m.offset + m.span <= old.offset || m.offset >= old_end,
                            "replacement overlaps another member");
                }
                if (m.first >= old.first + old.sizes.size())
                    new_first += int64_t(encoded[index].sizes.size()) - int64_t(old.sizes.size());
                if (m.offset >= old_end)
                    new_offset += int64_t(encoded[index].data.size()) - int64_t(old.span);
            }
            unsigned char* entry = &out_toc[size_t(member) * entry_size];
            put(entry + 16, 4, (uint64_t)new_first);
            put(entry + 25, 5, (uint64_t)new_offset);
            if (auto r = replacements.find(member); r != replacements.end()) put(entry + 20, 5, r->second.size());
        }
        std::array<unsigned char, 32> out_header = header;
        put(&out_header[12], 4, 32 + out_toc.size());
        require(std::fwrite(out_header.data(), 1, 32, out) == 32 &&
                std::fwrite(out_toc.data(), 1, out_toc.size(), out) == out_toc.size(), "write failed");
        uint64_t pos = toc_size;
        for (uint32_t index : by_offset) {
            const Member& m = members[index];
            copy(out, pos, m.offset);
            const Bytes& data = encoded[index].data;
            require(std::fwrite(data.data(), 1, data.size(), out) == data.size(), "write failed");
            pos = m.offset + m.span;
        }
        copy(out, pos, length);
    }
};

/* Same as prepare_menu_keycaps.py's movie_actions: the actions go in as a DoAction tag
 * before the first ShowFrame. Empty when the movie has no ButtonPrompt. */
Bytes movie_actions(const Bytes& original)
{
    require(original.size() >= 14, "unsupported menu movie format");
    const bool known = !std::memcmp(original.data(), "FWS", 3) || !std::memcmp(original.data(), "CWS", 3) ||
                       !std::memcmp(original.data(), "GFX", 3) || !std::memcmp(original.data(), "CFX", 3);
    require(known, "unsupported menu movie format");
    const uint32_t length = le32(original, 4);
    require(length >= 14 && length <= kMemberLimit, "movie exceeds 8 MiB");
    Bytes movie;
    const bool compressed = original[0] == 'C';
    if (compressed) {
        Bytes body = inflate_exact(original.data() + 8, original.size() - 8, length - 8);
        movie.assign(original.begin(), original.begin() + 8);
        movie[0] = original[1] == 'W' ? 'F' : 'G';
        movie.insert(movie.end(), body.begin(), body.end());
    } else {
        movie = original;
    }
    require(movie.size() == length, "movie length mismatch");
    auto contains = [&movie](const char* text) {
        const size_t n = std::strlen(text);
        return std::search(movie.begin(), movie.end(), text, text + n) != movie.end();
    };
    if (!contains("ButtonPrompt")) return {};
    require(!contains("__rccitPromptDriver"), "input movie already contains keyboard actions");
    size_t position = 8 + (5 + 4 * (movie[8] >> 3) + 7) / 8 + 4;
    size_t insertion = SIZE_MAX;
    unsigned code = ~0u;
    while (position < movie.size()) {
        const size_t start = position;
        require(position + 2 <= movie.size(), "truncated movie tag");
        const unsigned tag = movie[position] | movie[position + 1] << 8;
        code = tag >> 6;
        size_t size = tag & 63;
        position += 2;
        if (size == 63) {
            require(position + 4 <= movie.size(), "truncated long movie tag");
            size = le32(movie, position);
            position += 4;
        }
        position += size;
        require(position <= movie.size(), "movie tag exceeds member");
        if (code == 1 && insertion == SIZE_MAX) insertion = start;
        if (code == 0) {
            require(position == movie.size(), "bytes follow movie End tag");
            break;
        }
    }
    require(insertion != SIZE_MAX && code == 0, "movie needs ShowFrame and End tags");
    Bytes tag(6);
    tag[0] = (unsigned char)((12 << 6) | 63);
    tag[1] = (unsigned char)(((12 << 6) | 63) >> 8);
    put_le32(tag, 2, sizeof k_menu_actions);
    tag.insert(tag.end(), k_menu_actions, k_menu_actions + sizeof k_menu_actions);
    Bytes patched(movie.begin(), movie.begin() + insertion);
    patched.insert(patched.end(), tag.begin(), tag.end());
    patched.insert(patched.end(), movie.begin() + insertion, movie.end());
    put_le32(patched, 4, (uint32_t)patched.size());
    if (!compressed) return patched;
    Bytes out(original.begin(), original.begin() + 4);
    out.insert(out.end(), patched.begin() + 4, patched.begin() + 8);
    Bytes z = deflate9(patched.data() + 8, patched.size() - 8);
    out.insert(out.end(), z.begin(), z.end());
    return out;
}

// A readable PSARC whose header and table are sane. original_size > 0 also asks for a
// size near the original's: the prepared archive only swaps a few menu movies.
bool usable_archive(const std::filesystem::path& path, uint64_t original_size = 0)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) return false;
    const uint64_t length = std::filesystem::file_size(path, error);
    if (error) return false;
    std::ifstream input(path, std::ios::binary);
    std::array<unsigned char, 32> header{};
    input.read(reinterpret_cast<char*>(header.data()), header.size());
    const auto word = [&header](size_t offset) {
        unsigned value = 0;
        for (size_t i = offset; i < offset + 4; ++i) value = (value << 8) | header[i];
        return value;
    };
    const unsigned toc = word(12), entry = word(16), count = word(20), block = word(24);
    if (!input || std::memcmp(header.data(), "PSAR", 4) || std::memcmp(header.data() + 8, "zlib", 4) ||
        toc < 32 || toc >= length || entry < 30 || !count || uint64_t(entry) * count > toc - 32 ||
        !block || block > 1024 * 1024)
        return false;
    return !original_size || (length >= original_size / 2 && length <= original_size * 2);
}

// <archive>.ok, written after an archive this game made was checked and published: its
// size and modification time. Only an archive whose marker still matches is reused, so a
// file someone else put there (or one that changed since) is made again.
std::string marker_text(const std::filesystem::path& archive)
{
    std::error_code error;
    const uint64_t length = std::filesystem::file_size(archive, error);
    if (error) return std::string();
    const auto time = std::filesystem::last_write_time(archive, error).time_since_epoch().count();
    if (error) return std::string();
    char text[64];
    std::snprintf(text, sizeof text, "%llu %lld\n", (unsigned long long)length, (long long)time);
    return text;
}

std::filesystem::path marker_of(const std::filesystem::path& archive)
{
    std::filesystem::path marker = archive;
    marker += ".ok";
    return marker;
}

bool trusted_archive(const std::filesystem::path& archive, uint64_t original_size)
{
    if (!usable_archive(archive, original_size)) return false;
    const std::string want = marker_text(archive);
    std::ifstream in(marker_of(archive), std::ios::binary);
    std::string have((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return !want.empty() && have == want;
}

void write_marker(const std::filesystem::path& archive, const std::filesystem::path& temporary)
{
    std::error_code error;
    const std::string text = marker_text(archive);
    if (text.empty()) return;
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) { std::filesystem::remove(temporary, error); return; }
    }
    std::filesystem::rename(temporary, marker_of(archive), error);
    if (error) std::filesystem::remove(temporary, error);
}

// Whether process `pid` is still running (a game whose temporary may be in use).
bool process_alive(long pid)
{
    if (pid <= 0) return false;
    if (pid == (long)racit_getpid()) return true;
#ifdef _WIN32
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    const bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return running;
#else
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
#endif
}

// Temporaries ".<archive>.<pid>-<n>.tmp" (and their .ok) left by games that have exited: one
// that couldn't publish its archive used it for its session.
void remove_old_temporaries(const std::filesystem::path& folder)
{
    static const std::regex name_pattern(
        R"(^\.global_cached-[0-9]+-[0-9a-f]{1,16}-[0-9a-f]{8}\.psarc\.([0-9]+)-[0-9]+\.tmp(\.ok)?$)");
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const std::string n = it->path().filename().string();
        std::smatch match;
        if (!std::regex_match(n, match, name_pattern)) continue;
        const char* first = n.data() + match.position(1);
        int pid = 0;
        const auto parsed = std::from_chars(first, first + match.length(1), pid);
        if (parsed.ec == std::errc() && pid > 0 && !process_alive(pid)) {
            std::error_code ignored;
            std::filesystem::remove(it->path(), ignored);
        }
    }
}

std::string prepare(const std::filesystem::path& original)
{
    namespace fs = std::filesystem;
    std::error_code error;
    const uint64_t size = fs::file_size(original, error);
    require(!error, "can't read the original archive");
    const auto stamp = fs::last_write_time(original, error).time_since_epoch().count();
    require(!error, "can't read the original archive");
    const uLong actions_crc = crc32(0, k_menu_actions, sizeof k_menu_actions);
    char name[128];
    std::snprintf(name, sizeof name, "global_cached-%llu-%llx-%08lx.psarc", (unsigned long long)size,
                  (unsigned long long)stamp, (unsigned long)actions_crc);
    const fs::path destination = s_menu_cache / name;
    if (trusted_archive(destination, size)) {
        remove_old_temporaries(s_menu_cache);
        return destination.string();
    }
    if (fs::exists(destination, error))   // torn, changed or not ours: made again, then renamed over it
        std::printf("[menu-keycaps] %s isn't one this game checked; preparing it again\n", destination.string().c_str());

    fs::create_directories(s_menu_cache, error);
    require(!error, "can't create the menu-keycaps folder");
    remove_old_temporaries(s_menu_cache);
    // One temporary per process and call, so two games starting at once never share it.
    static std::atomic<unsigned> s_temporaries{0};
    char unique[64];
    std::snprintf(unique, sizeof unique, ".%ld-%u.tmp", (long)racit_getpid(), s_temporaries.fetch_add(1));
    const fs::path temporary = s_menu_cache / (std::string(".") + name + unique);
    std::FILE* source = std::fopen(original.string().c_str(), "rb");
    require(source, "can't open the original archive");
    std::FILE* out = nullptr;
    try {
        Archive archive(source);
        const Bytes manifest = archive.read(0);
        std::vector<std::string> names;
        std::string line;
        for (unsigned char c : manifest) {
            if (c == '\n') { names.push_back(line); line.clear(); }
            else if (c != '\r') line += (char)c;
        }
        if (!line.empty()) names.push_back(line);
        require(names.size() + 1 == archive.count, "manifest/member count mismatch");
        std::map<uint32_t, Bytes> replacements;
        for (uint32_t index = 1; index <= names.size(); ++index) {
            const std::string& n = names[index - 1];
            if (n.rfind("/scaleform/", 0) != 0 || n.size() < 4 || n.compare(n.size() - 4, 4, ".swf")) continue;
            Bytes replacement = movie_actions(archive.read(index));
            if (!replacement.empty()) replacements[index] = std::move(replacement);
        }
        require(!replacements.empty(), "no ButtonPrompt menu movies found");
        out = std::fopen(temporary.string().c_str(), "wb");
        require(out, "can't write the menu-keycaps folder");
        archive.write(out, replacements);
        const int closed = std::fclose(out);
        out = nullptr;   // closed even when fclose fails: never close it again
        require(closed == 0, "write failed");
        std::FILE* check = std::fopen(temporary.string().c_str(), "rb");
        require(check, "can't reopen the prepared archive");
        try {
            Archive prepared(check);
            require(prepared.read(0) == manifest, "manifest changed");
            for (const auto& [index, expected] : replacements)
                require(prepared.read(index) == expected, "patched movie readback mismatch");
        } catch (...) { std::fclose(check); throw; }
        std::fclose(check);
        std::fclose(source);
        source = nullptr;
        // Renamed over whatever is at the destination, in one step.
        fs::rename(temporary, destination, error);
        if (error) {
            if (trusted_archive(destination, size)) {   // another game published and checked it first
                fs::remove(temporary, error);
                return destination.string();
            }
            // The checked temporary serves this session; the next start removes it.
            std::printf("[menu-keycaps] can't publish %s (%s); this session uses %s\n", destination.string().c_str(),
                        error.message().c_str(), temporary.string().c_str());
            return temporary.string();
        }
        fs::path marker_temporary = temporary;
        marker_temporary += ".ok";
        write_marker(destination, marker_temporary);
        std::printf("[menu-keycaps] prepared %zu menu movies in %s\n", replacements.size(), destination.string().c_str());
        return destination.string();
    } catch (...) {
        if (out) std::fclose(out);
        if (source) std::fclose(source);
        fs::remove(temporary, error);
        throw;
    }
}

// The menu-keycaps folder beside the settings file (or the HDD folder); empty when there's neither.
std::filesystem::path menu_cache_folder()
{
    const char* settings = std::getenv("RACACIT_SETTINGS_FILE");
    const char* location = settings && *settings ? settings : std::getenv("PS3_HDD0_ROOT");
    if (!location || !*location) return {};
    std::error_code error;
    const std::filesystem::path base = std::filesystem::absolute(location, error).parent_path();
    if (error || base.empty()) return {};
    return base / "menu-keycaps";
}

// Whether two files hold the same bytes.
bool same_bytes(const std::filesystem::path& a, const std::filesystem::path& b)
{
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    if (!x || !y) return false;
    std::vector<char> p(1 << 20), q(1 << 20);
    for (;;) {
        x.read(p.data(), (std::streamsize)p.size());
        y.read(q.data(), (std::streamsize)q.size());
        const std::streamsize n = x.gcount();
        if (n != y.gcount() || std::memcmp(p.data(), q.data(), (size_t)n) != 0) return false;
        if (!x || !y) return x.eof() && y.eof();
    }
}

// The prepared archives (any build's) made from an original of `size` bytes, plus a
// RACACIT_MENU_ARCHIVE file: what the HDD install may have copied in place of the original.
std::vector<std::filesystem::path> prepared_archives(uint64_t size)
{
    std::vector<std::filesystem::path> found;
    const char* configured = std::getenv("RACACIT_MENU_ARCHIVE");
    if (configured && *configured) found.emplace_back(configured);
    const std::filesystem::path folder = menu_cache_folder();
    if (folder.empty()) return found;
    const std::string prefix = "global_cached-" + std::to_string(size) + "-";
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const std::string n = it->path().filename().string();
        if (n.size() > prefix.size() + 6 && n.compare(0, prefix.size(), prefix) == 0 &&
            n.compare(n.size() - 6, 6, ".psarc") == 0)
            found.push_back(it->path());
    }
    return found;
}

// Whether a menu movie (a member's bytes) holds the keyboard actions movie_actions puts in,
// in any build's form: they all carry the __rccitPromptDriver name.
bool has_keyboard_actions(const Bytes& member)
{
    try {
        if (member.size() < 14) return false;
        Bytes movie;
        if (member[0] == 'C' && (member[1] == 'W' || member[1] == 'F') && member[2] == 'S') {
            const uint32_t length = le32(member, 4);
            if (length < 8 || length > kMemberLimit) return false;
            movie = inflate_exact(member.data() + 8, member.size() - 8, length - 8);
        } else {
            movie = member;
        }
        static const char marker[] = "__rccitPromptDriver";
        return std::search(movie.begin(), movie.end(), marker, marker + sizeof marker - 1) != movie.end();
    } catch (const std::exception&) {
        return false;
    }
}

// Whether `copy` is the disc's archive with menu movies swapped for keyboard-menus ones and
// nothing else changed: what the game data install copies once the game has cached the
// prepared archive. Needs no prepared archive, so it still works after the menu-keycaps
// folder was deleted, with keyboard menus off, and for an archive another build prepared.
// Anything else (an update's archive, a damaged file) is not one. Stops at the first member
// that rules it out.
bool keyboard_menus_copy(const std::filesystem::path& disc, const std::filesystem::path& copy)
{
    std::FILE* a = std::fopen(disc.string().c_str(), "rb");
    if (!a) return false;
    std::FILE* b = std::fopen(copy.string().c_str(), "rb");
    if (!b) { std::fclose(a); return false; }
    bool derived = false;
    try {
        Archive x(a), y(b);
        require(x.count == y.count && x.block == y.block && x.entry_size == y.entry_size && x.width == y.width,
                "another archive layout");
        const Bytes manifest = x.read(0);
        require(y.read(0) == manifest, "another manifest");
        std::vector<std::string> names;
        std::string line;
        for (unsigned char c : manifest) {
            if (c == '\n') { names.push_back(line); line.clear(); }
            else if (c != '\r') line += (char)c;
        }
        if (!line.empty()) names.push_back(line);
        require(names.size() + 1 == x.count, "manifest/member count mismatch");
        std::vector<char> p(1 << 20), q(1 << 20);
        auto same_raw = [&](const Member& m, const Member& n) {
            if (m.length != n.length || m.sizes != n.sizes) return false;
            for (uint64_t done = 0; done < m.span; ) {
                const size_t k = (size_t)std::min<uint64_t>(p.size(), m.span - done);
                if (std::fseek(a, (long)(m.offset + done), SEEK_SET) || std::fseek(b, (long)(n.offset + done), SEEK_SET) ||
                    std::fread(p.data(), 1, k, a) != k || std::fread(q.data(), 1, k, b) != k ||
                    std::memcmp(p.data(), q.data(), k) != 0) return false;
                done += k;
            }
            return true;
        };
        int swapped = 0;
        for (uint32_t i = 1; i < x.count; ++i) {
            if (same_raw(x.members[i], y.members[i])) continue;
            const std::string& n = names[i - 1];
            require(n.rfind("/scaleform/", 0) == 0 && n.size() >= 4 && !n.compare(n.size() - 4, 4, ".swf"),
                    "a member other than a menu movie differs");
            require(has_keyboard_actions(y.read(i)) && !has_keyboard_actions(x.read(i)),
                    "a menu movie without keyboard actions differs");
            ++swapped;
        }
        derived = swapped > 0;
    } catch (const std::exception&) {
        derived = false;
    }
    std::fclose(a);
    std::fclose(b);
    return derived;
}

// The file the game sees as the disc's global_cached.psarc, by the runtime's path rules
// (ppu_fs.cpp host_path): the disc folder's, or USRDIR/... in a dump without a PS3_GAME
// folder; an enabled mod's copy of it (RACACIT_MODS, first = highest priority) instead.
std::filesystem::path effective_original(const std::filesystem::path& vfs_root)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path rel = fs::path("PS3_GAME") / "USRDIR" / "packed" / "game" / "global_cached.psarc";
    if (!fs::exists(vfs_root / rel, ec)) {
        const fs::path bare = fs::path("USRDIR") / "packed" / "game" / "global_cached.psarc";
        if (fs::exists(vfs_root / bare, ec)) rel = bare;
    }
    const char* mods = std::getenv("RACACIT_MODS");
    for (int used = 0; mods && *mods && used < 16; ) {
        const char* sep = std::strchr(mods, ';');
        const std::string dir(mods, sep ? (size_t)(sep - mods) : std::strlen(mods));
        if (!dir.empty() && dir.size() < 512) {
            ++used;
            const fs::path candidate = fs::path(dir) / rel;
            if (fs::exists(candidate, ec)) return candidate;
        }
        if (!sep) break;
        mods = sep + 1;
    }
    return vfs_root / rel;
}

// The disc's global_cached.psarc in place of a game-data copy made from a keyboard-menus
// archive (one of our prepared archives, or keyboard_menus_copy). With `any_size` (the disc's
// own title, not the 1.20 update) a copy of any other size too: the game compares the two
// sizes at each start and stops at "Game data has become corrupted" when they differ (traced
// 2026-12-05), a dialog with no buttons that RACiT doesn't draw, so a grey screen; a cut copy
// from an install that was interrupted is one. Anything else is left alone.
void restore_copy(const std::filesystem::path& original, uint64_t original_size,
                  const std::filesystem::path& copy, const std::string& title, const char* when, bool any_size)
{
    namespace fs = std::filesystem;
    std::error_code e;
    const uint64_t copy_size = fs::file_size(copy, e);
    if (e || copy_size == original_size) return;
    std::string what;
    for (const fs::path& prepared : prepared_archives(original_size)) {
        std::error_code pe;
        if (fs::file_size(prepared, pe) == copy_size && !pe && same_bytes(prepared, copy)) {
            what = "the prepared archive " + prepared.filename().string();
            break;
        }
    }
    if (what.empty() && keyboard_menus_copy(original, copy)) what = "the disc's archive with keyboard-menus movies";
    if (what.empty() && any_size)
        what = std::to_string(copy_size) + " bytes, the disc's " + std::to_string(original_size) +
               " (the game would call its data corrupted)";
    if (what.empty()) {
        std::printf("[menu-keycaps] %s game data: global_cached.psarc is %llu bytes, the disc's %llu; "
                    "not a keyboard-menus copy, left alone\n", title.c_str(), (unsigned long long)copy_size,
                    (unsigned long long)original_size);
        return;
    }
    // Copied beside it, then renamed over it in one step: a cut copy never replaces it.
    fs::path temporary = copy;
    temporary += ".restore.tmp";
    fs::copy_file(original, temporary, fs::copy_options::overwrite_existing, e);
    if (!e && fs::file_size(temporary, e) != original_size && !e) e = std::make_error_code(std::errc::io_error);
    if (!e) {
        // The disc file's time too: prepare() names its archive by the original's size and
        // time, so the game data's copy then finds the one made from the disc's instead of
        // making a second one (222 MB). Not fatal when it can't be set.
        std::error_code te;
        const auto stamp = fs::last_write_time(original, te);
        if (!te) fs::last_write_time(temporary, stamp, te);
        fs::rename(temporary, copy, e);
    }
    if (e) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        std::printf("[menu-keycaps] %s game data: global_cached.psarc is %s, but the disc's couldn't be put "
                    "back (%s); the game may call its data corrupted\n", title.c_str(), what.c_str(), e.message().c_str());
        return;
    }
    std::printf("[menu-keycaps] %s game data: global_cached.psarc was %s (%s); put the disc's back\n",
                title.c_str(), what.c_str(), when);
}

} // namespace

/* This start's disc folder, title and mode (for the repair right after an install). */
static std::filesystem::path s_vfs_root;
static std::string s_title;
static bool s_update_mode;

static bool any_size_for(const std::string& title)
{
    return !s_update_mode && !s_title.empty() && title == s_title;
}

/* Put the disc's global_cached.psarc back where the game data install copied a keyboard-menus one.
 *
 * The game's first start installs some disc files into its game data
 * (/dev_hdd0/game/<title>/USRDIR), global_cached.psarc among them. It copies that one out of
 * its HDD cache (/dev_hdd1/cache/<title>/cache.dat, in the disc folder), which it filled from
 * its first reads of the archive, and those got the prepared archive. So the game data ends
 * up with the keyboard-menus version (17 KB longer), and the cache keeps it for every later
 * install, with keyboard menus off too. From the next start the game takes its game data for
 * broken: "Game data has become corrupted. Please quit the game and delete the game data." in
 * a dialog with no buttons, on a grey screen (GitHub #169: release 1.2 on a new install, disc
 * 1.00 BCUS98124). Installs made before keyboard menus were on by default hold the disc's
 * copy and never saw it.
 *
 * So at each start, before the game runs, and right after an install (racit_menu_archive_path):
 * a game-data global_cached.psarc that is byte-for-byte one of our prepared archives, or the
 * disc's archive with only menu movies swapped for keyboard-menus ones (keyboard_menus_copy:
 * no prepared archive needed), is replaced by the disc's. In the disc title's own game data
 * (not with the 1.20 update) so is one of any other size: the game would refuse it the same
 * way (restore_copy). Anything else (the disc's own copy, the update's game data, another
 * title's) is left alone. Runs with keyboard menus off too. */
void racit_menu_archive_restore_game_data(const char* vfs_root, const char* title_id)
{
    namespace fs = std::filesystem;
    const char* hdd0 = std::getenv("PS3_HDD0_ROOT");
    if (!vfs_root || !*vfs_root || !hdd0 || !*hdd0) return;
    const char* update = std::getenv("PS3_UPDATE_PARAM_SFO");
    s_update_mode = update && *update;
    s_title = title_id ? title_id : "";
    s_vfs_root = vfs_root;
    const fs::path original = effective_original(s_vfs_root);
    std::error_code error;
    const uint64_t original_size = fs::file_size(original, error);
    if (error) return;   // no disc folder on this host (an image): nothing to compare with
    for (fs::directory_iterator it(fs::path(hdd0) / "game", error), end; !error && it != end; it.increment(error)) {
        const std::string title = it->path().filename().string();
        restore_copy(original, original_size, it->path() / "USRDIR" / "packed" / "game" / "global_cached.psarc",
                     title, "copied by an earlier game data install", any_size_for(title));
    }
}

bool racit_menu_archive_init()
{
    const char* configured = std::getenv("RACACIT_MENU_ARCHIVE");
    if (!configured || !*configured) {
        const char* keycaps = std::getenv("RACACIT_MENU_KEYCAPS");
#ifdef __ANDROID__
        const bool wanted = keycaps && !std::strcmp(keycaps, "1");
#else
        const bool wanted = !keycaps || std::strcmp(keycaps, "0");
#endif
        if (!wanted) return true;
        const std::filesystem::path folder = menu_cache_folder();
        if (folder.empty()) {
            std::printf("[menu-keycaps] no settings file or HDD folder to keep the prepared archive in; off\n");
            return true;
        }
        s_menu_cache = folder;
        s_menu_auto = true;
        std::printf("[menu-keycaps] keyboard menus on; the prepared archive lives in %s\n", s_menu_cache.string().c_str());
        return true;
    }
    std::error_code error;
    const auto path = std::filesystem::canonical(configured, error);
    if (error || !std::filesystem::is_regular_file(path, error) || error) {
        std::fprintf(stderr, "Menu archive must be a readable prepared file\n");
        return false;
    }
    if (!usable_archive(path)) {
        std::fprintf(stderr, "Menu archive has an invalid PSARC header\n");
        return false;
    }
    s_menu_archive = path.string();
    s_menu_active = true;
    std::printf("[menu-keycaps] prepared archive %s\n", s_menu_archive.c_str());
    return true;
}

extern "C" int racit_menu_archive_active(void) { return s_menu_active.load(); }

/* Whether reads of global_cached.psarc get s_menu_archive. The first call prepares (or
 * finds) the archive from `path`; later calls reuse the answer. */
static bool menu_archive_ready(const char* path)
{
    if (s_menu_auto) {
        static std::once_flag once;
        std::call_once(once, [path] {
            try {
                s_menu_archive = prepare(path);
                s_menu_active = true;
            } catch (const std::exception& e) {
                std::printf("[menu-keycaps] can't prepare the menu archive (%s); menus keep the controller buttons\n", e.what());
            }
        });
    }
    return s_menu_active.load();
}

/* Remove the game's HDD cache when it holds pieces of another global_cached.psarc than the
 * one this start serves.
 *
 * The game keeps 1 MB pieces of the disc's archives in /dev_hdd1/cache/<title>/ (in the disc
 * folder, so shared by every RACiT folder) and finds them by path and offset alone: it doesn't
 * look at the file's time (tried 2026-12-22). Another build's keyboard menus, or turning them
 * on or off, so mixed pieces of two archives: the table of one with the data of the other =
 * menu movies that don't unpack = a grey screen after the loading moon. It shows while there's
 * no game data, as the game reads the disc's archive then; with its own copy in the game data
 * it reads that one directly, so nothing is checked (and the prepared archive still comes from
 * that copy, which can be update 1.20's).
 *
 * cache.idx: a 512-byte header ("fioscach", piece count at 24, piece size at 28), then 512 bytes
 * per piece: offset in the file at 24, length at 32 (big-endian; 0 = unused), at 40 the MD5 of
 * the file's path below USRDIR. cache.dat: 512 bytes, then the pieces. A sample of each piece's
 * bytes is compared (4 KB in every 64 KB, and the end). The game makes a new cache when there's
 * none. Anything unexpected in the files: left alone. */
void racit_menu_archive_check_cache(const char* vfs_root, const char* title_id)
{
    namespace fs = std::filesystem;
    if (!vfs_root || !*vfs_root || !title_id || !*title_id) return;
    const char* hdd1 = std::getenv("PS3_HDD1_ROOT");
    const fs::path folder = fs::path(hdd1 && *hdd1 ? hdd1 : vfs_root) / "cache" / title_id;
    const fs::path index = folder / "cache.idx", data = folder / "cache.dat";
    std::error_code error;
    const char* hdd0 = std::getenv("PS3_HDD0_ROOT");
    if (hdd0 && *hdd0 && fs::exists(fs::path(hdd0) / "game" / title_id / "USRDIR" / "packed" / "game" /
                                    "global_cached.psarc", error))
        return;
    const std::string original = effective_original(vfs_root).string();

    std::ifstream in(index, std::ios::binary);
    if (!in) return;
    const Bytes idx((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const auto be = [&idx](size_t at, int bytes) {
        uint64_t v = 0;
        for (int i = 0; i < bytes; ++i) v = v << 8 | idx[at + i];
        return v;
    };
    constexpr size_t kHead = 512, kPiece = 1 << 20, kSample = 4096;
    static const unsigned char kName[16] = {   // MD5 of "/packed/game/global_cached.psarc"
        0x9d, 0x9b, 0x90, 0xf0, 0x14, 0x73, 0x0f, 0xbd, 0xde, 0xe1, 0x1b, 0x51, 0xa3, 0x67, 0x14, 0x73};
    if (idx.size() < kHead || std::memcmp(idx.data(), "fioscach", 8) || be(28, 4) != kPiece ||
        idx.size() != kHead + be(24, 4) * kHead)
        return;
    std::vector<size_t> pieces;
    for (size_t at = kHead; at < idx.size(); at += kHead)
        if (be(at + 32, 4) && be(at + 32, 4) <= kPiece && !std::memcmp(&idx[at + 40], kName, sizeof kName)) pieces.push_back(at);
    if (pieces.empty()) return;

    const std::string served = menu_archive_ready(original.c_str()) ? s_menu_archive : original;
    size_t stale = 0;
    {
        std::ifstream cached(data, std::ios::binary), archive(served, std::ios::binary);
        if (!cached || !archive) return;
        archive.seekg(0, std::ios::end);
        const uint64_t length = (uint64_t)archive.tellg();
        std::array<char, kSample> a, b;
        for (const size_t at : pieces) {
            const uint64_t offset = be(at + 24, 8), size = be(at + 32, 4);
            const uint64_t slot = kHead + (at / kHead - 1) * (uint64_t)kPiece;
            // The archive's last piece is short; any other archive's ends elsewhere.
            bool same = offset < length && size == std::min<uint64_t>(kPiece, length - offset);
            for (uint64_t p = 0; same && p < size; p += 65536) {
                const uint64_t from = p + 65536 < size ? p : size - std::min<uint64_t>(size, kSample);
                for (const uint64_t s : {p, from}) {   // the last round also samples the end
                    const std::streamsize n = (std::streamsize)std::min<uint64_t>(kSample, size - s);
                    cached.seekg((std::streamoff)(slot + s));
                    archive.seekg((std::streamoff)(offset + s));
                    if (!archive.read(b.data(), n)) {
                        std::printf("[menu-keycaps] can't check the game's cache in %s\n", folder.string().c_str());
                        return;
                    }
                    // A piece cache.dat doesn't hold (cut short) is as bad as a wrong one.
                    if (!cached.read(a.data(), n) || std::memcmp(a.data(), b.data(), (size_t)n) != 0) {
                        cached.clear();
                        same = false;
                        break;
                    }
                    if (from == p) break;
                }
            }
            if (!same) ++stale;
        }
    }
    if (!stale) return;
    // The index first: without it the game doesn't use the data.
    fs::remove(index, error);
    if (!error) fs::remove(data, error);
    if (error)
        std::printf("[menu-keycaps] the game's cache in %s holds %zu of %zu pieces from another menu archive and can't be "
                    "removed (%s); delete that folder if the screen stays grey\n",
                    folder.string().c_str(), stale, pieces.size(), error.message().c_str());
    else
        std::printf("[menu-keycaps] the game's cache in %s held %zu of %zu pieces from another menu archive; removed, "
                    "the game makes a new one\n", folder.string().c_str(), stale, pieces.size());
}

/* The game data install's target: a global_cached.psarc the game opened for writing (only
 * the install does), mended at its next read-only open, when the install is done with it. */
static std::mutex s_install_mutex;
static std::string s_install_target;

static void mend_installed_copy(const char* path)
{
    std::string target;
    {
        std::lock_guard<std::mutex> lock(s_install_mutex);
        if (s_install_target.empty() || s_install_target != path) return;
        target.swap(s_install_target);
    }
    namespace fs = std::filesystem;
    if (s_vfs_root.empty()) return;
    const fs::path original = effective_original(s_vfs_root);
    std::error_code error;
    const uint64_t original_size = fs::file_size(original, error);
    if (error) return;
    const fs::path copy(target);   // <hdd0>/game/<title>/USRDIR/packed/game/global_cached.psarc
    const std::string title = copy.parent_path().parent_path().parent_path().parent_path().filename().string();
    restore_copy(original, original_size, copy, title, "copied by the game data install just now", any_size_for(title));
}

extern "C" void racit_menu_archive_path(char* path, size_t capacity, int read_only)
{
    static const char suffix[] = "/packed/game/global_cached.psarc";
    if (!path) return;
    const size_t length = std::strlen(path), tail = sizeof suffix - 1;
    if (length < tail) return;
    for (size_t i = 0; i < tail; ++i) {
        char ch = path[length - tail + i];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch == '\\') ch = '/';
        if (ch != suffix[i]) return;
    }
    if (!read_only) {   // the game data install's target, whether keyboard menus are on or off
        std::lock_guard<std::mutex> lock(s_install_mutex);
        s_install_target = path;
        return;
    }
    mend_installed_copy(path);
    if (!menu_archive_ready(path)) return;
    if (s_menu_archive.size() >= capacity) {
        // Make the open fail instead of silently using a truncated filename.
        if (capacity) path[0] = 0;
        return;
    }
    std::memcpy(path, s_menu_archive.c_str(), s_menu_archive.size() + 1);
}
