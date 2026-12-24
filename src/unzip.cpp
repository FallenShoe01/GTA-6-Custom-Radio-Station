// A small zip reader (see unzip.hpp). The inflate part follows the structure of zlib's puff.c (Mark Adler):
// slow but short and exact, which is enough for unpacking a few tools once.
#include "unzip.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fm {
namespace {

constexpr int kMaxBits = 15;

struct Reader {
    const uint8_t* in;
    size_t len;
    size_t pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool over = false;   // read past the end

    int bits(int need)
    {
        uint32_t v = buf;
        while (cnt < need) {
            if (pos >= len) { over = true; return 0; }
            v |= uint32_t(in[pos++]) << cnt;
            cnt += 8;
        }
        buf = need >= 32 ? 0 : v >> need;
        cnt -= need;
        return int(v & ((1u << need) - 1));
    }
};

struct Huffman {
    short count[kMaxBits + 1];
    short symbol[288];
};

// Huffman codes from code lengths. 0: complete, >0: incomplete, <0: over-subscribed.
int construct(Huffman& h, const short* length, int n)
{
    for (int len = 0; len <= kMaxBits; ++len) h.count[len] = 0;
    for (int s = 0; s < n; ++s) h.count[length[s]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= kMaxBits; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[kMaxBits + 1];
    offs[1] = 0;
    for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = short(offs[len] + h.count[len]);
    for (int s = 0; s < n; ++s)
        if (length[s] != 0) h.symbol[offs[length[s]]++] = short(s);
    return left;
}

int decode(Reader& r, const Huffman& h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= kMaxBits; ++len) {
        code |= r.bits(1);
        if (r.over) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -2;
}

bool codes(Reader& r, std::vector<uint8_t>& out, const Huffman& lencode, const Huffman& distcode)
{
    static const short kLens[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short kLext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short kDists[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                     193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short kDext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int symbol = decode(r, lencode);
        if (symbol < 0) return false;
        if (symbol < 256) {
            out.push_back(uint8_t(symbol));
        } else if (symbol == 256) {
            return true;
        } else {
            symbol -= 257;
            if (symbol >= 29) return false;
            const size_t len = size_t(kLens[symbol]) + size_t(r.bits(kLext[symbol]));
            symbol = decode(r, distcode);
            if (symbol < 0 || symbol >= 30) return false;
            const size_t dist = size_t(kDists[symbol]) + size_t(r.bits(kDext[symbol]));
            if (r.over || dist > out.size()) return false;
            const size_t from = out.size() - dist;
            for (size_t i = 0; i < len; ++i) out.push_back(out[from + i]);
        }
    }
}

bool stored(Reader& r, std::vector<uint8_t>& out)
{
    r.buf = 0;
    r.cnt = 0;
    if (r.pos + 4 > r.len) return false;
    const unsigned len = r.in[r.pos] | (unsigned(r.in[r.pos + 1]) << 8);
    const unsigned nlen = r.in[r.pos + 2] | (unsigned(r.in[r.pos + 3]) << 8);
    r.pos += 4;
    if (len != (~nlen & 0xFFFFu) || r.pos + len > r.len) return false;
    out.insert(out.end(), r.in + r.pos, r.in + r.pos + len);
    r.pos += len;
    return true;
}

bool fixed(Reader& r, std::vector<uint8_t>& out)
{
    static Huffman lencode, distcode;
    static bool built = false;
    if (!built) {
        short lengths[288];
        int s = 0;
        for (; s < 144; ++s) lengths[s] = 8;
        for (; s < 256; ++s) lengths[s] = 9;
        for (; s < 280; ++s) lengths[s] = 7;
        for (; s < 288; ++s) lengths[s] = 8;
        construct(lencode, lengths, 288);
        for (s = 0; s < 30; ++s) lengths[s] = 5;
        construct(distcode, lengths, 30);
        built = true;
    }
    return codes(r, out, lencode, distcode);
}

bool dynamic(Reader& r, std::vector<uint8_t>& out)
{
    static const short kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int nlen = r.bits(5) + 257;
    const int ndist = r.bits(5) + 1;
    const int ncode = r.bits(4) + 4;
    if (r.over || nlen > 286 || ndist > 30) return false;
    short lengths[286 + 30];
    int index = 0;
    for (; index < ncode; ++index) lengths[kOrder[index]] = short(r.bits(3));
    for (; index < 19; ++index) lengths[kOrder[index]] = 0;
    Huffman lencode, distcode;
    if (r.over || construct(lencode, lengths, 19) != 0) return false;
    index = 0;
    while (index < nlen + ndist) {
        int symbol = decode(r, lencode);
        if (symbol < 0) return false;
        if (symbol < 16) {
            lengths[index++] = short(symbol);
        } else {
            short len = 0;
            if (symbol == 16) {
                if (index == 0) return false;
                len = lengths[index - 1];
                symbol = 3 + r.bits(2);
            } else if (symbol == 17) {
                symbol = 3 + r.bits(3);
            } else {
                symbol = 11 + r.bits(7);
            }
            if (r.over || index + symbol > nlen + ndist) return false;
            while (symbol--) lengths[index++] = len;
        }
    }
    if (lengths[256] == 0) return false;
    int err = construct(lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) return false;
    err = construct(distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) return false;
    return codes(r, out, lencode, distcode);
}

uint32_t crc32(const uint8_t* p, size_t n)
{
    static uint32_t table[256];
    static bool built = false;
    if (!built) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        built = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint16_t u16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t u32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
uint64_t u64(const uint8_t* p) { return uint64_t(u32(p)) | (uint64_t(u32(p + 4)) << 32); }

bool name_matches(const std::string& entry, const std::string& want)
{
    if (entry.size() < want.size()) return false;
    const size_t at = entry.size() - want.size();
    if (at > 0 && entry[at - 1] != '/' && entry[at - 1] != '\\') return false;
    for (size_t i = 0; i < want.size(); ++i)
        if (std::tolower((unsigned char)entry[at + i]) != std::tolower((unsigned char)want[i])) return false;
    return true;
}

} // namespace

bool inflate_raw(const uint8_t* in, size_t len, std::vector<uint8_t>& out)
{
    Reader r{in, len};
    int last = 0;
    do {
        last = r.bits(1);
        const int type = r.bits(2);
        if (r.over) return false;
        bool ok = false;
        if (type == 0) ok = stored(r, out);
        else if (type == 1) ok = fixed(r, out);
        else if (type == 2) ok = dynamic(r, out);
        if (!ok || r.over) return false;
    } while (!last);
    return true;
}

namespace {
struct Entry {
    std::string name;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t csize = 0, usize = 0, start = 0;
};

// The zip's files, from its central directory.
bool zip_entries(const uint8_t* data, size_t size, std::vector<Entry>& list, std::string& err)
{
    list.clear();
    if (size < 22) { err = "not a zip"; return false; }
    // The end of central directory record, in the last 64 KiB.
    size_t eocd = SIZE_MAX;
    for (size_t i = size - 22 + 1; i-- > 0 && size - i <= 22 + 65535;)
        if (u32(data + i) == 0x06054b50u) { eocd = i; break; }
    if (eocd == SIZE_MAX) { err = "no zip directory"; return false; }
    uint64_t entries = u16(data + eocd + 10);
    uint64_t cd = u32(data + eocd + 16);
    if ((cd == 0xFFFFFFFFu || entries == 0xFFFF) && eocd >= 20 && u32(data + eocd - 20) == 0x07064b50u) {
        const uint64_t at = u64(data + eocd - 20 + 8);   // zip64 end of central directory
        if (at + 56 <= size && u32(data + at) == 0x06064b50u) {
            entries = u64(data + at + 32);
            cd = u64(data + at + 48);
        }
    }
    if (entries > 1000000) { err = "broken zip directory"; return false; }
    size_t p = size_t(cd);
    for (uint64_t e = 0; e < entries; ++e) {
        if (p + 46 > size || u32(data + p) != 0x02014b50u) { err = "broken zip directory"; return false; }
        Entry en;
        en.method = u16(data + p + 10);
        en.crc = u32(data + p + 16);
        en.csize = u32(data + p + 20);
        en.usize = u32(data + p + 24);
        const uint16_t nlen = u16(data + p + 28), xlen = u16(data + p + 30), clen = u16(data + p + 32);
        uint64_t local = u32(data + p + 42);
        if (p + 46 + nlen + xlen + clen > size) { err = "broken zip directory"; return false; }
        en.name.assign(reinterpret_cast<const char*>(data + p + 46), nlen);
        // zip64 sizes and offset, in the extra field, in this order, for those that are 0xFFFFFFFF.
        for (size_t x = p + 46 + nlen; x + 4 <= p + 46 + nlen + xlen;) {
            const uint16_t id = u16(data + x), n = u16(data + x + 2);
            if (x + 4 + n > p + 46 + nlen + xlen) break;
            if (id == 0x0001) {
                size_t f = x + 4;
                if (en.usize == 0xFFFFFFFFu && f + 8 <= x + 4 + n) { en.usize = u64(data + f); f += 8; }
                if (en.csize == 0xFFFFFFFFu && f + 8 <= x + 4 + n) { en.csize = u64(data + f); f += 8; }
                if (local == 0xFFFFFFFFu && f + 8 <= x + 4 + n) { local = u64(data + f); f += 8; }
            }
            x += 4 + n;
        }
        p += 46 + size_t(nlen) + xlen + clen;
        if (local + 30 > size || u32(data + local) != 0x04034b50u) { err = "broken zip entry"; return false; }
        en.start = local + 30 + u16(data + local + 26) + u16(data + local + 28);
        if (en.start + en.csize > size || en.usize > (uint64_t(1) << 32)) { err = "broken zip entry"; return false; }
        list.push_back(std::move(en));
    }
    return true;
}

bool read_entry(const uint8_t* data, const Entry& en, std::vector<uint8_t>& out, std::string& err)
{
    out.clear();
    out.reserve(size_t(en.usize));
    if (en.method == 0) {
        out.assign(data + en.start, data + en.start + en.csize);
    } else if (en.method == 8) {
        if (!inflate_raw(data + en.start, size_t(en.csize), out)) { err = "broken compressed data in " + en.name; return false; }
    } else {
        err = "unsupported compression (method " + std::to_string(en.method) + ") in " + en.name;
        return false;
    }
    if (out.size() != en.usize || crc32(out.data(), out.size()) != en.crc) {
        err = en.name + " in the zip doesn't check out";
        return false;
    }
    return true;
}

// A name that stays inside the folder it is unpacked into.
bool safe_name(const std::string& n)
{
    if (n.empty() || n[0] == '/' || n[0] == '\\' || n.find(':') != std::string::npos) return false;
    size_t at = 0;
    while (at <= n.size()) {
        size_t end = n.find_first_of("/\\", at);
        if (end == std::string::npos) end = n.size();
        if (n.compare(at, end - at, "..") == 0 && end - at == 2) return false;
        at = end + 1;
    }
    return true;
}
} // namespace

bool zip_extract(const uint8_t* data, size_t size, const std::string& name, std::vector<uint8_t>& out, std::string& err)
{
    out.clear();
    std::vector<Entry> list;
    if (!zip_entries(data, size, list, err)) return false;
    for (const Entry& en : list)
        if (name_matches(en.name, name)) return read_entry(data, en, out, err);
    err = name + " isn't in the zip";
    return false;
}

bool zip_extract_all(const uint8_t* data, size_t size,
                     const std::function<bool(const std::string& name, const std::vector<uint8_t>& bytes)>& sink,
                     std::string& err)
{
    std::vector<Entry> list;
    if (!zip_entries(data, size, list, err)) return false;
    for (const Entry& en : list)   // all names first: nothing is written from a zip with a bad one
        if (!safe_name(en.name)) { err = "unsafe name in the zip: " + en.name; return false; }
    std::vector<uint8_t> out;
    for (const Entry& en : list) {
        if (en.name.back() == '/' || en.name.back() == '\\') continue;   // a folder: made with its files
        if (!read_entry(data, en, out, err)) return false;
        if (!sink(en.name, out)) { if (err.empty()) err = "can't write " + en.name; return false; }
    }
    return true;
}

#ifdef _WIN32
bool unzip_file(const std::wstring& zip, const std::string& name, const std::wstring& dest, std::string& err)
{
    const HANDLE f = CreateFileW(zip.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = "can't open the zip"; return false; }
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    const HANDLE map = sz.QuadPart > 0 ? CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    const void* view = map ? MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : nullptr;
    bool ok = false;
    if (view) {
        std::vector<uint8_t> out;
        if (zip_extract(static_cast<const uint8_t*>(view), size_t(sz.QuadPart), name, out, err)) {
            const std::wstring tmp = dest + L".part";
            const HANDLE o = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (o != INVALID_HANDLE_VALUE) {
                size_t done = 0;
                ok = true;
                while (ok && done < out.size()) {
                    DWORD wrote = 0;
                    const DWORD chunk = DWORD(std::min<size_t>(out.size() - done, 1u << 24));
                    ok = WriteFile(o, out.data() + done, chunk, &wrote, nullptr) && wrote == chunk;
                    done += wrote;
                }
                CloseHandle(o);
                ok = ok && MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING);
                if (!ok) {
                    DeleteFileW(tmp.c_str());
                    err = "can't write the file";
                }
            } else {
                err = "can't write the file";
            }
        }
        UnmapViewOfFile(view);
    } else {
        err = "can't read the zip";
    }
    if (map) CloseHandle(map);
    CloseHandle(f);
    return ok;
}
namespace {
bool write_whole(const std::wstring& file, const std::vector<uint8_t>& bytes)
{
    const HANDLE o = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (o == INVALID_HANDLE_VALUE) return false;
    size_t done = 0;
    bool ok = true;
    while (ok && done < bytes.size()) {
        DWORD wrote = 0;
        const DWORD chunk = DWORD(std::min<size_t>(bytes.size() - done, 1u << 24));
        ok = WriteFile(o, bytes.data() + done, chunk, &wrote, nullptr) && wrote == chunk;
        done += wrote;
    }
    CloseHandle(o);
    return ok;
}

std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
} // namespace

bool unzip_all(const std::wstring& zip, const std::wstring& dir, std::string& err)
{
    const HANDLE f = CreateFileW(zip.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = "can't open the zip"; return false; }
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    const HANDLE map = sz.QuadPart > 0 ? CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    const void* view = map ? MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : nullptr;
    bool ok = false;
    if (view) {
        CreateDirectoryW(dir.c_str(), nullptr);
        ok = zip_extract_all(static_cast<const uint8_t*>(view), size_t(sz.QuadPart),
            [&](const std::string& name, const std::vector<uint8_t>& bytes) {
                std::wstring rel = widen(name);
                std::replace(rel.begin(), rel.end(), L'/', L'\\');
                for (size_t at = rel.find(L'\\'); at != std::wstring::npos; at = rel.find(L'\\', at + 1))
                    CreateDirectoryW((dir + L"\\" + rel.substr(0, at)).c_str(), nullptr);
                return write_whole(dir + L"\\" + rel, bytes);
            }, err);
        UnmapViewOfFile(view);
    } else {
        err = "can't read the zip";
    }
    if (map) CloseHandle(map);
    CloseHandle(f);
    return ok;
}
#endif

} // namespace fm
