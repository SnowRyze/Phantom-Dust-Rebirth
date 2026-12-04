#pragma once
// zipread: lists and reads .zip archives inside pdlaunch, without starting tar.exe.
//
// Startup used to run Windows' tar.exe twice for every file read out of a mod (list the archive, then extract the
// entry), each run reading the whole zip again: every map's .alr / .dat and every mod's preview, at every start
// (2026-12-04, the user: 30-odd mods took seconds). This reads the zip's central directory once and inflates only the
// entry asked for. Plain zip only: entries stored (0) or deflated (8), no encryption, no zip64; anything else returns
// false and the caller falls back to tar / 7-Zip. Every entry read is checked against its CRC-32 and size.

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace zipread
{
    struct Entry { std::string name; uint32_t crc = 0, packed = 0, size = 0, local = 0; uint16_t method = 0, flags = 0; };

    namespace detail
    {
        inline uint16_t U16(const unsigned char* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
        inline uint32_t U32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

        inline uint32_t Crc32(const std::string& s)
        {
            static uint32_t table[256] = {};
            if (!table[1])
                for (uint32_t i = 0; i < 256; ++i)
                {
                    uint32_t c = i;
                    for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                    table[i] = c;
                }
            uint32_t c = 0xFFFFFFFFu;
            for (unsigned char b : s) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
            return c ^ 0xFFFFFFFFu;
        }

        // ---- inflate (RFC 1951) ----
        struct Huffman { uint16_t counts[16] = {}, symbols[288] = {}; };

        struct Inflater
        {
            const unsigned char* in;
            size_t size, pos = 0;
            uint32_t bits = 0;
            int count = 0;
            std::string& out;
            bool bad = false;

            Inflater(const unsigned char* data, size_t n, std::string& o) : in(data), size(n), out(o) {}

            int Bit()
            {
                if (!count)
                {
                    if (pos >= size) { bad = true; return 0; }
                    bits = in[pos++];
                    count = 8;
                }
                int b = bits & 1;
                bits >>= 1;
                --count;
                return b;
            }

            uint32_t Bits(int n)
            {
                uint32_t v = 0;
                for (int i = 0; i < n; ++i) v |= static_cast<uint32_t>(Bit()) << i;
                return v;
            }

            static bool Build(Huffman& h, const uint8_t* lengths, int n)
            {
                std::memset(h.counts, 0, sizeof h.counts);
                for (int i = 0; i < n; ++i) ++h.counts[lengths[i]];
                h.counts[0] = 0;
                int left = 1;
                for (int len = 1; len < 16; ++len)
                {
                    left <<= 1;
                    left -= h.counts[len];
                    if (left < 0) return false; // over-subscribed
                }
                uint16_t offs[16] = {};
                for (int len = 1; len < 15; ++len) offs[len + 1] = offs[len] + h.counts[len];
                for (int i = 0; i < n; ++i)
                    if (lengths[i]) h.symbols[offs[lengths[i]]++] = static_cast<uint16_t>(i);
                return true;
            }

            int Decode(const Huffman& h)
            {
                int code = 0, first = 0, index = 0;
                for (int len = 1; len < 16; ++len)
                {
                    code |= Bit();
                    int c = h.counts[len];
                    if (code - c < first) return h.symbols[index + (code - first)];
                    index += c;
                    first += c;
                    first <<= 1;
                    code <<= 1;
                    if (bad) return -1;
                }
                bad = true;
                return -1;
            }

            bool Codes(const Huffman& lit, const Huffman& dist)
            {
                static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
                static const uint8_t lextra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
                static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
                static const uint8_t dextra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
                for (;;)
                {
                    int sym = Decode(lit);
                    if (sym < 0 || bad) return false;
                    if (sym < 256) { out.push_back(static_cast<char>(sym)); continue; }
                    if (sym == 256) return true;
                    sym -= 257;
                    if (sym >= 29) return false;
                    size_t len = lbase[sym] + Bits(lextra[sym]);
                    int d = Decode(dist);
                    if (d < 0 || d >= 30 || bad) return false;
                    size_t back = dbase[d] + Bits(dextra[d]);
                    if (back > out.size()) return false;
                    size_t from = out.size() - back;
                    for (size_t i = 0; i < len; ++i) out.push_back(out[from + i]);
                }
            }

            bool Stored()
            {
                bits = 0;
                count = 0; // to the byte boundary
                if (pos + 4 > size) return false;
                uint16_t len = U16(in + pos), nlen = U16(in + pos + 2);
                pos += 4;
                if (static_cast<uint16_t>(~nlen) != len || pos + len > size) return false;
                out.append(reinterpret_cast<const char*>(in + pos), len);
                pos += len;
                return true;
            }

            bool Fixed()
            {
                static Huffman lit, dist;
                static bool built = false;
                if (!built)
                {
                    uint8_t l[288];
                    for (int i = 0; i < 144; ++i) l[i] = 8;
                    for (int i = 144; i < 256; ++i) l[i] = 9;
                    for (int i = 256; i < 280; ++i) l[i] = 7;
                    for (int i = 280; i < 288; ++i) l[i] = 8;
                    Build(lit, l, 288);
                    uint8_t d[30];
                    for (auto& x : d) x = 5;
                    Build(dist, d, 30);
                    built = true;
                }
                return Codes(lit, dist);
            }

            bool Dynamic()
            {
                static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
                if (nlen > 286 || ndist > 30) return false;
                uint8_t lengths[320] = {};
                for (int i = 0; i < ncode; ++i) lengths[order[i]] = static_cast<uint8_t>(Bits(3));
                Huffman code;
                if (!Build(code, lengths, 19)) return false;
                int i = 0;
                while (i < nlen + ndist)
                {
                    int sym = Decode(code);
                    if (sym < 0 || bad) return false;
                    if (sym < 16) { lengths[i++] = static_cast<uint8_t>(sym); continue; }
                    int len = 0, rep;
                    if (sym == 16)
                    {
                        if (!i) return false;
                        len = lengths[i - 1];
                        rep = 3 + Bits(2);
                    }
                    else if (sym == 17) rep = 3 + Bits(3);
                    else rep = 11 + Bits(7);
                    if (i + rep > nlen + ndist) return false;
                    while (rep--) lengths[i++] = static_cast<uint8_t>(len);
                }
                if (!lengths[256]) return false;
                Huffman lit, dist;
                if (!Build(lit, lengths, nlen) || !Build(dist, lengths + nlen, ndist)) return false;
                return Codes(lit, dist);
            }

            bool Run()
            {
                for (;;)
                {
                    int last = Bit();
                    int type = static_cast<int>(Bits(2));
                    if (bad) return false;
                    bool ok = type == 0 ? Stored() : type == 1 ? Fixed() : type == 2 ? Dynamic() : false;
                    if (!ok || bad) return false;
                    if (last) return true;
                }
            }
        };

        // Where the archive's bytes come from: a file (read in pieces) or a whole archive already in memory.
        struct Source
        {
            std::ifstream* file = nullptr;
            const std::string* memory = nullptr;
            uint64_t size = 0;

            bool ReadAt(uint64_t at, size_t n, std::string& out) const
            {
                if (at + n > size) return false;
                if (memory) { out.assign(*memory, static_cast<size_t>(at), n); return true; }
                out.resize(n);
                file->clear();
                file->seekg(static_cast<std::streamoff>(at));
                if (!*file) return false;
                file->read(out.data(), static_cast<std::streamsize>(n));
                return static_cast<size_t>(file->gcount()) == n;
            }
        };

        inline std::string Folded(std::string s)
        {
            for (auto& c : s)
            {
                if (c == '\\') c = '/';
                else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            return s;
        }

        inline bool DirectoryOf(const Source& src, std::vector<Entry>& entries)
        {
            uint64_t fileSize = src.size;
            if (fileSize < 22) return false;
            size_t tail = static_cast<size_t>((std::min<uint64_t>)(fileSize, 22 + 65535));
            std::string t;
            if (!src.ReadAt(fileSize - tail, tail, t)) return false;
            const unsigned char* p = reinterpret_cast<const unsigned char*>(t.data());
            size_t eocd = std::string::npos;
            for (size_t i = tail - 22 + 1; i-- > 0;)
                if (U32(p + i) == 0x06054b50u) { eocd = i; break; }
            if (eocd == std::string::npos) return false;
            uint16_t count = U16(p + eocd + 10);
            uint32_t dirSize = U32(p + eocd + 12), dirAt = U32(p + eocd + 16);
            if (count == 0xFFFF || dirAt == 0xFFFFFFFFu || static_cast<uint64_t>(dirAt) + dirSize > fileSize) return false; // zip64
            std::string dir;
            if (!src.ReadAt(dirAt, dirSize, dir)) return false;
            const unsigned char* d = reinterpret_cast<const unsigned char*>(dir.data());
            size_t at = 0;
            for (uint16_t i = 0; i < count; ++i)
            {
                if (at + 46 > dir.size() || U32(d + at) != 0x02014b50u) return false;
                Entry e;
                e.flags = U16(d + at + 8);
                e.method = U16(d + at + 10);
                e.crc = U32(d + at + 16);
                e.packed = U32(d + at + 20);
                e.size = U32(d + at + 24);
                uint16_t nameLen = U16(d + at + 28), extraLen = U16(d + at + 30), commentLen = U16(d + at + 32);
                e.local = U32(d + at + 42);
                if (at + 46 + nameLen > dir.size()) return false;
                e.name.assign(dir, at + 46, nameLen);
                for (auto& c : e.name) if (c == '\\') c = '/';
                if (e.packed == 0xFFFFFFFFu || e.size == 0xFFFFFFFFu || e.local == 0xFFFFFFFFu) return false; // zip64
                entries.push_back(std::move(e));
                at += 46 + nameLen + extraLen + commentLen;
            }
            return true;
        }

        // One entry (by name, case and slashes ignored), checked against its CRC-32 and size.
        inline bool ReadOf(const Source& src, const std::string& name, std::string& out)
        {
            std::vector<Entry> entries;
            if (!DirectoryOf(src, entries)) return false;
            std::string want = Folded(name);
            for (const auto& e : entries)
            {
                if (Folded(e.name) != want) continue;
                if ((e.flags & 1) || (e.method != 0 && e.method != 8)) return false; // encrypted / other method
                std::string head, packed;
                if (!src.ReadAt(e.local, 30, head) || U32(reinterpret_cast<const unsigned char*>(head.data())) != 0x04034b50u) return false;
                const unsigned char* h = reinterpret_cast<const unsigned char*>(head.data());
                uint64_t data = static_cast<uint64_t>(e.local) + 30 + U16(h + 26) + U16(h + 28);
                if (!src.ReadAt(data, e.packed, packed)) return false;
                out.clear();
                if (e.method == 0) out = std::move(packed);
                else
                {
                    out.reserve(e.size);
                    Inflater inf(reinterpret_cast<const unsigned char*>(packed.data()), packed.size(), out);
                    if (!inf.Run()) return false;
                }
                return out.size() == e.size && Crc32(out) == e.crc;
            }
            return false;
        }

        inline bool OpenFile(const std::filesystem::path& zip, std::ifstream& f, Source& src)
        {
            f.open(zip, std::ios::binary);
            if (!f) return false;
            f.seekg(0, std::ios::end);
            src.file = &f;
            src.size = static_cast<uint64_t>(f.tellg());
            return true;
        }
    }

    // The archive's central directory. False if it isn't a plain zip this reader understands.
    inline bool Directory(const std::filesystem::path& zip, std::vector<Entry>& entries)
    {
        std::ifstream f;
        detail::Source src;
        return detail::OpenFile(zip, f, src) && detail::DirectoryOf(src, entries);
    }

    // The entries' names (folders left out), "a/b.ext".
    inline bool List(const std::filesystem::path& zip, std::vector<std::string>& names)
    {
        std::vector<Entry> entries;
        if (!Directory(zip, entries)) return false;
        for (const auto& e : entries)
            if (!e.name.empty() && e.name.back() != '/') names.push_back(e.name);
        return true;
    }

    // One entry's bytes (name: case and slashes ignored), checked against its CRC-32 and size. False if missing or
    // not readable here.
    inline bool Read(const std::filesystem::path& zip, const std::string& name, std::string& out)
    {
        std::ifstream f;
        detail::Source src;
        return detail::OpenFile(zip, f, src) && detail::ReadOf(src, name, out);
    }

    // The same, from a whole archive already in memory (pdnet reads files through the game's own file calls).
    inline bool ReadMemory(const std::string& zip, const std::string& name, std::string& out)
    {
        detail::Source src;
        src.memory = &zip;
        src.size = zip.size();
        return detail::ReadOf(src, name, out);
    }
}
