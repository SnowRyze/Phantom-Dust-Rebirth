#include "pch.h"
#include "film.h"
#include "gamepatches.h"
#include "p2p.h"
#include "mods.h"
#include "log.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <map>
#include <array>
#include <fstream>
#include <iterator>
#include <mutex>
#include <vector>

// Theatre films (made on the Conceptual branch; notes in its docs\CONCEPTUAL.md, "Theatre"). Records each match as a film of what drove it
// (strategy B of the replay spec: the state the PCs exchange, not inputs): every game datagram this PC's game sends and
// receives over EOS P2P (p2p.cpp), with the time and the game's frame counter, plus a snapshot of the match setup. Phantom Dust
// has no server: each PC runs its own player and sends the others its updates (26 streams, see docs\CONCEPTUAL.md), so a film
// is one PC's view of the match. Playback is a later step; this only writes.
//
// File: LocalState\pdnet\films\film-<date>-<time>.pdfilm, append-only, little-endian.
//   Header: "PDFILM\0\0", u32 format version, u32 game exe TimeDateStamp, u32 game exe SizeOfImage, u64 start (FILETIME, UTC),
//           u16 length + the kit label (kit-version.txt's first line).
//   Records: u8 type, u8 peer, u16 payload length, u32 ms since the start, i32 game frame (DAT_1404bc63c), payload.
//     1 packet received from the peer, 2 packet sent to the peer: payload = the datagram.
//     3 peer: payload = its EOS product user id (the peer number is this record's own).
//     4 match state: payload = i32 (0x1404bc950).
//     5 snapshot of the match setup (Snapshot below), when the match first reaches state 6.
//     7 camera tilt (since Experimental 178): peer = the player's slot, payload = i16 tilt * 30000 (Look).
//     255 end: payload = u32 records, u64 packet bytes, u32 dropped records.
// Disk: a background thread writes the buffer about once a second (no flush each time); the buffer is capped, and records past
// the cap are dropped and counted, never waiting on the disk. The newest 100 films are kept.
namespace pdnet::film
{
    namespace
    {
        constexpr uint64_t kGhidraBase = 0x140000000;
        uint8_t* At(uint64_t ghidra) { return reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + (ghidra - kGhidraBase); }
        template <typename T> T Var(uint64_t ghidra) { return *reinterpret_cast<volatile T*>(At(ghidra)); }

        constexpr uint32_t kFormat = 1;
        constexpr size_t kBufferCap = 8 * 1024 * 1024;
        constexpr size_t kKeepFilms = 100; // the user, 2026-11-14 (was 25)
        enum : uint8_t { kIn = 1, kOut = 2, kPeer = 3, kState = 4, kSnapshot = 5, kOrder = 6, kLook = 7, kEnd = 255 };

        // Record 6 (at the start of each film since Conceptual 38): its place in the recording order and its lobby. This
        // PC's clock jumped about an hour back and forth on 2026-11-16, so names and times alone put films out of order.
#pragma pack(push, 1)
        struct Order
        {
            uint32_t version = 1;
            uint32_t sequence = 0, lobbySession = 0, matchInLobby = 0;
            char lobby[96] = {};
        };
#pragma pack(pop)
        std::mutex g_lobbyLock;
        std::string g_lobby; // the current game lobby (SetLobby)

        // films\order.txt: the last film number, the last lobby session number, the match number in it, that lobby's id.
        struct Counters { uint32_t sequence = 0, lobbySession = 0, matchInLobby = 0; std::string lobby; };

        std::mutex g_lock;              // the buffer and the peer table
        std::vector<uint8_t> g_buffer;  // records not yet written
        std::map<std::string, uint8_t> g_peers;
        std::atomic<bool> g_recording{ false };
        ULONGLONG g_start = 0;
        uint32_t g_records = 0, g_dropped = 0;
        uint64_t g_packetBytes = 0;

        std::wstring FilmsDir() { return LocalStatePath() + L"\\pdnet\\films"; }

        // The kit's folder: pdnet.dll is in <kit>\pdnet, Setup.bat in <kit>.
        std::wstring KitDir()
        {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&KitDir), &self);
            wchar_t path[MAX_PATH];
            GetModuleFileNameW(self, path, MAX_PATH);
            std::wstring dir = path;
            dir = dir.substr(0, dir.find_last_of(L'\\')); // <kit>\pdnet
            return dir.substr(0, dir.find_last_of(L'\\'));
        }

        template <typename T> void Put(std::vector<uint8_t>& b, T v) { const uint8_t* p = reinterpret_cast<const uint8_t*>(&v); b.insert(b.end(), p, p + sizeof(T)); }

        // This PC's player's camera tilt: the y of its look direction (player object +0x12d90 is the camera's turn, rows
        // right / up / forward; forward +0x12da0, its y +0x12da4: -1 looking straight down, 1 up; about -0.15 at rest). Found
        // live 2026-11-19 by tilting the camera in Test Arsenal; the game's PlayerPos doesn't send it (its +0x1c / +0x1e,
        // object +0x13b34 / +0x13b48, stayed 0xffff). False if there is no player object.
        bool LocalTilt(float& tilt)
        {
            __try
            {
                int slot = Var<int32_t>(0x1404bbe00);
                if (slot < 0 || slot >= 4) return false;
                uint8_t* object = reinterpret_cast<uint8_t**>(At(0x1404bc9d8))[slot];
                if (!object) return false;
                tilt = *reinterpret_cast<volatile float*>(object + 0x12da4);
                return tilt >= -1.0f && tilt <= 1.0f;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        // With g_lock held.
        void AddRecord(uint8_t type, uint8_t peer, const void* payload, size_t bytes)
        {
            if (bytes > 0xffff) bytes = 0xffff;
            if (g_buffer.size() + 12 + bytes > kBufferCap) { ++g_dropped; return; }
            Put<uint8_t>(g_buffer, type);
            Put<uint8_t>(g_buffer, peer);
            Put<uint16_t>(g_buffer, static_cast<uint16_t>(bytes));
            Put<uint32_t>(g_buffer, static_cast<uint32_t>(GetTickCount64() - g_start));
            Put<int32_t>(g_buffer, Var<int32_t>(0x1404bc63c));
            const uint8_t* p = static_cast<const uint8_t*>(payload);
            g_buffer.insert(g_buffer.end(), p, p + bytes);
            ++g_records;
        }

        std::string KitLabel()
        {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&KitLabel), &self);
            wchar_t path[MAX_PATH];
            GetModuleFileNameW(self, path, MAX_PATH);
            std::wstring file = path;
            file = file.substr(0, file.find_last_of(L'\\') + 1) + L"kit-version.txt";
            std::string label;
            if (FILE* f = nullptr; _wfopen_s(&f, file.c_str(), L"rb") == 0 && f)
            {
                char line[256] = {};
                if (fgets(line, sizeof(line), f)) label = line;
                fclose(f);
            }
            if (label.rfind("\xEF\xBB\xBF", 0) == 0) label.erase(0, 3);
            while (!label.empty() && (label.back() == '\n' || label.back() == '\r')) label.pop_back();
            return label;
        }

#pragma pack(push, 1)
        struct SlotInfo
        {
            uint8_t present;
            int32_t team;    // player object +0x1c
            int32_t health;  // status record +0xc
            int32_t target;  // status record +0x60: its index among the targetable objects
            char name[0x41]; // DAT_1404bca30 + slot * 0x41
        };
        struct Snapshot
        {
            uint32_t version = 5;
            int32_t gameType, rule, stage, layout, localSlot, mode, test;
            SlotInfo slots[4];
            uint8_t localArsenal[100]; // this PC's arsenal for the match (save list + index at save +0x3b08)
            // Version 2 (for playback):
            int32_t character[4];      // the match setup (DAT_1404bc420, 0x48 per player, +8; FUN_140128990)
            int16_t skills[4][30];     // each player's arsenal: its deck counts (DAT_140585fe8[slot], made by FUN_14014f830)
                                       // plus the cards in hand (status record +0x378 per slot, in use at +0x350); -1 unused
            float auraRate[4];         // the Aura refill rate the arsenal gives (DAT_1404bc958)
            // Version 3 (Experimental 180): the 12 capsule spots, 3 per player (DAT_140585c90 + (slot * 3 + i) * 0x48, a
            // vector). FUN_140148780 sets them at the battle's start from the stage's spot table and one variant value
            // (slot 0's player object +0x18), and each capsule takes its spot when it appears (FUN_14026ff20).
            float capsules[12][3];
            // Version 4 (Experimental 186): each slot's Advanced pick, the PD_VARIANT text ("1|slot|character|colour|dodge|set";
            // empty for a normal pick). Such a player's character value is only their slot's carrier (gamepatches.cpp kCarriers).
            char variant[4][96];
            // Version 5: the map mod's id when the stage is a new map slot (30 up; the number differs between PCs).
            char stageMod[64];
        };
        constexpr size_t kSnapshotV1 = offsetof(Snapshot, character);
#pragma pack(pop)

        bool TakeSnapshot(Snapshot& s)
        {
            __try
            {
                s.gameType = Var<int32_t>(0x1405277b4);
                s.rule = Var<int32_t>(0x1405277fc);
                s.stage = Var<int32_t>(0x1403e0304);
                s.layout = Var<uint8_t>(0x140531dcf);
                s.localSlot = Var<int32_t>(0x1404bbe00);
                s.mode = Var<int32_t>(0x1404bc9d4);
                s.test = gamepatches::TestBattle() ? 1 : 0;
                for (int i = 0; i < 4; ++i)
                {
                    uint8_t* object = reinterpret_cast<uint8_t**>(At(0x1404bc9d8))[i];
                    uint8_t* record = reinterpret_cast<uint8_t**>(At(0x1404bc608))[i];
                    SlotInfo& slot = s.slots[i];
                    slot.present = object ? 1 : 0;
                    slot.team = object ? *reinterpret_cast<int32_t*>(object + 0x1c) : -1;
                    slot.health = record ? *reinterpret_cast<int32_t*>(record + 0xc) : 0;
                    slot.target = record ? *reinterpret_cast<int32_t*>(record + 0x60) : -1;
                    memcpy(slot.name, At(0x1404bca30) + i * 0x41, 0x41);
                    slot.name[0x40] = 0;
                }
                uint8_t* save = *reinterpret_cast<uint8_t**>(At(0x1404bec10));
                uint8_t* list = save ? *reinterpret_cast<uint8_t**>(save + 0x10a * 0x38) : nullptr;
                int index = save ? *reinterpret_cast<int32_t*>(save + 0x3b08) : -1;
                if (list && index >= 0 && index < 16) memcpy(s.localArsenal, list + index * 100, 100);
                const int32_t* rates = reinterpret_cast<const int32_t*>(At(0x1404bc958));
                uint8_t* table = *reinterpret_cast<uint8_t**>(At(0x1404bdc40));
                int kinds = table ? *reinterpret_cast<int32_t*>(table + 4) - 1 : 0;
                for (int i = 0; i < 4; ++i)
                {
                    // The character (colour << 16 | character, e.g. 0x3000a), as the player object keeps it (+0x12c70, copied
                    // from its setup entry +8 by FUN_14024e790). The setup copy (DAT_1404bc420 + 8) was 0 for the other
                    // player in a 2-player match (film 32), so a film's battle got character 0 colour 0 for them.
                    uint8_t* player = reinterpret_cast<uint8_t**>(At(0x1404bc9d8))[i];
                    s.character[i] = player ? *reinterpret_cast<int32_t*>(player + 0x12c70) : *reinterpret_cast<int32_t*>(At(0x1404bc420) + i * 0x48 + 8);
                    for (int k = 0; k < 3; ++k) memcpy(s.capsules[i * 3 + k], At(0x140585c90) + (i * 3 + k) * 0x48, 12);
                    memcpy(&s.auraRate[i], rates + i, 4);
                    for (int k = 0; k < 30; ++k) s.skills[i][k] = -1;
                    int n = 0;
                    uint8_t* record = reinterpret_cast<uint8_t**>(At(0x1404bc608))[i];
                    if (record)
                        for (int h = 0; h < 4 && n < 30; ++h)
                            if (*reinterpret_cast<int32_t*>(record + 0x350 + h * 0x50) != 0) s.skills[i][n++] = static_cast<int16_t>(*reinterpret_cast<int32_t*>(record + 0x378 + h * 0x50));
                    const int32_t* counts = reinterpret_cast<int32_t**>(At(0x140585fe8))[i];
                    for (int id = 1; counts && id < kinds && id < 0x8000 && n < 30; ++id)
                        for (int c = 0; c < counts[id] && c < 30 && n < 30; ++c) s.skills[i][n++] = static_cast<int16_t>(id);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Keeps the newest kKeepFilms films (by name, which starts with the date and time).
        // A film's number from its name (film-00042-20261116-172420.pdfilm), 0 for older names (film-20261116-172420).
        uint32_t SequenceOf(const std::wstring& name)
        {
            unsigned n = 0;
            wchar_t dash = 0;
            if (name.size() > 11 && name[10] == L'-' && swscanf_s(name.c_str(), L"film-%5u%c", &n, &dash, 1) == 2 && dash == L'-') return n;
            return 0;
        }

        // Oldest first: numbered films by number, after the older ones (by name).
        bool OlderFilm(const std::wstring& a, const std::wstring& b)
        {
            uint32_t x = SequenceOf(a), y = SequenceOf(b);
            return x != y ? x < y : a < b;
        }

        Counters ReadCounters()
        {
            Counters c;
            FILE* f = nullptr;
            if (_wfopen_s(&f, (FilmsDir() + L"\\order.txt").c_str(), L"rb") == 0 && f)
            {
                char lobby[128] = {};
                if (fscanf_s(f, "%u %u %u %127s", &c.sequence, &c.lobbySession, &c.matchInLobby, lobby, static_cast<unsigned>(sizeof(lobby))) >= 3) c.lobby = lobby;
                fclose(f);
            }
            if (c.lobby == "-") c.lobby.clear();
            // Never below a film already there (order.txt lost or older).
            WIN32_FIND_DATAW fd;
            HANDLE find = FindFirstFileW((FilmsDir() + L"\\film-*.pdfilm").c_str(), &fd);
            if (find != INVALID_HANDLE_VALUE)
            {
                do c.sequence = (std::max)(c.sequence, SequenceOf(fd.cFileName)); while (FindNextFileW(find, &fd));
                FindClose(find);
            }
            return c;
        }

        void WriteCounters(const Counters& c)
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, (FilmsDir() + L"\\order.txt").c_str(), L"wb") != 0 || !f) return;
            fprintf(f, "%u %u %u %s\n", c.sequence, c.lobbySession, c.matchInLobby, c.lobby.empty() ? "-" : c.lobby.c_str());
            fclose(f);
        }

        void Prune()
        {
            std::vector<std::wstring> films;
            WIN32_FIND_DATAW fd;
            HANDLE find = FindFirstFileW((FilmsDir() + L"\\film-*.pdfilm").c_str(), &fd);
            if (find == INVALID_HANDLE_VALUE) return;
            do films.push_back(fd.cFileName); while (FindNextFileW(find, &fd));
            FindClose(find);
            std::sort(films.begin(), films.end(), OlderFilm);
            for (size_t i = 0; i + kKeepFilms < films.size(); ++i)
            {
                DeleteFileW((FilmsDir() + L"\\" + films[i]).c_str());
                Log(L"film: oldest film removed (%zu kept): %s", kKeepFilms, films[i].c_str());
            }
        }

        std::mutex g_fileLock; // g_file: the writer thread and the watcher (opening, closing)
        FILE* g_file = nullptr;
        std::wstring g_name;

        // Writes what is buffered (the writer thread, and the end of a film).
        void Drain()
        {
            std::vector<uint8_t> out;
            {
                std::lock_guard guard(g_lock);
                out.swap(g_buffer);
                g_buffer.reserve(256 * 1024);
            }
            std::lock_guard file(g_fileLock);
            // Flushed to the system each time (not to the disk itself): a game crash then loses at most the last second. A
            // crash left an empty film before this (2026-11-14).
            if (g_file && !out.empty() && (fwrite(out.data(), 1, out.size(), g_file) != out.size() || fflush(g_file) != 0))
            {
                static int told = 0;
                if (told++ < 3) Log(L"film: writing %s failed", g_name.c_str());
            }
        }

        bool OpenFilm()
        {
            CreateDirectoryW((LocalStatePath() + L"\\pdnet").c_str(), nullptr);
            CreateDirectoryW(FilmsDir().c_str(), nullptr);
            // Its number and lobby session: a new lobby id starts the next lobby session.
            Counters c = ReadCounters();
            std::string lobby;
            {
                std::lock_guard guard(g_lobbyLock);
                lobby = g_lobby;
            }
            ++c.sequence;
            if (lobby.empty() || lobby != c.lobby || c.lobbySession == 0) { ++c.lobbySession; c.matchInLobby = 1; c.lobby = lobby; }
            else ++c.matchInLobby;
            WriteCounters(c);
            Order order;
            order.sequence = c.sequence;
            order.lobbySession = c.lobbySession;
            order.matchInLobby = c.matchInLobby;
            strncpy_s(order.lobby, lobby.c_str(), _TRUNCATE);
            SYSTEMTIME t;
            GetLocalTime(&t);
            wchar_t name[64];
            swprintf_s(name, L"film-%05u-%04u%02u%02u-%02u%02u%02u.pdfilm", c.sequence, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            g_name = name;
            if (_wfopen_s(&g_file, (FilmsDir() + L"\\" + g_name).c_str(), L"wb") != 0 || !g_file)
            {
                g_file = nullptr;
                Log(L"film: %s could not be created", g_name.c_str());
                return false;
            }
            std::vector<uint8_t> header;
            const char magic[8] = { 'P', 'D', 'F', 'I', 'L', 'M', 0, 0 };
            header.insert(header.end(), magic, magic + 8);
            Put<uint32_t>(header, kFormat);
            auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
            auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<uint8_t*>(dos) + dos->e_lfanew);
            Put<uint32_t>(header, nt->FileHeader.TimeDateStamp);
            Put<uint32_t>(header, nt->OptionalHeader.SizeOfImage);
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            Put<uint64_t>(header, (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime);
            std::string label = KitLabel();
            Put<uint16_t>(header, static_cast<uint16_t>(label.size()));
            header.insert(header.end(), label.begin(), label.end());
            fwrite(header.data(), 1, header.size(), g_file);
            fflush(g_file);
            {
                std::lock_guard guard(g_lock);
                g_buffer.clear();
                g_peers.clear();
                g_records = g_dropped = 0;
                g_packetBytes = 0;
                g_start = GetTickCount64();
                AddRecord(kOrder, 0, &order, sizeof(order));
            }
            g_recording = true;
            Log(L"film: recording %s (lobby session %u, match %u, lobby %S)", g_name.c_str(), c.lobbySession, c.matchInLobby, lobby.empty() ? "none" : lobby.c_str());
            return true;
        }

        void CloseFilm()
        {
            g_recording = false;
            uint32_t records, dropped;
            uint64_t bytes;
            ULONGLONG ms;
            {
                std::lock_guard guard(g_lock);
                uint8_t end[16];
                records = g_records; bytes = g_packetBytes; dropped = g_dropped;
                memcpy(end, &records, 4); memcpy(end + 4, &bytes, 8); memcpy(end + 12, &dropped, 4);
                AddRecord(kEnd, 0, end, sizeof(end));
                ms = GetTickCount64() - g_start;
            }
            Drain();
            long size = 0;
            {
                std::lock_guard file(g_fileLock);
                size = g_file ? ftell(g_file) : 0;
                if (g_file) fclose(g_file);
                g_file = nullptr;
            }
            double minutes = ms / 60000.0;
            Log(L"film: %s saved: %.1f min, %u records, %llu KB of packets, %ld KB file (%.0f KB a minute)%s", g_name.c_str(), minutes, records,
                bytes / 1024, size / 1024, minutes > 0 ? size / 1024.0 / minutes : 0.0, dropped ? L", SOME RECORDS DROPPED (buffer full)" : L"");
            if (dropped) Log(L"film: %u records dropped", dropped);
            Prune();
        }
    }

    void SetLobby(const std::string& lobbyId)
    {
        std::lock_guard guard(g_lobbyLock);
        g_lobby = lobbyId;
    }

    const char* MatchType(const Info& info)
    {
        int players = 0, teams[4], distinct = 0;
        for (int s = 0; s < 4; ++s)
        {
            if (!info.present[s]) continue;
            ++players;
            bool seen = false;
            for (int k = 0; k < distinct; ++k) seen = seen || teams[k] == info.team[s];
            if (!seen) teams[distinct++] = info.team[s];
        }
        if (players == 0) return "Match";
        if (players == 2) return "One-on-One";
        return distinct == 2 ? "Tag Team" : "Battle Royale";
    }

    void Look(int slot, float tilt)
    {
        if (!g_recording || slot < 0 || slot >= 4) return;
        int16_t v = static_cast<int16_t>((std::max)(-1.0f, (std::min)(1.0f, tilt)) * 30000.0f);
        std::lock_guard guard(g_lock);
        AddRecord(kLook, static_cast<uint8_t>(slot), &v, sizeof(v));
    }

    void Packet(bool out, const std::string& peer, const uint8_t* data, size_t bytes)
    {
        if (!g_recording) return;
        std::lock_guard guard(g_lock);
        auto it = g_peers.find(peer);
        uint8_t index;
        if (it == g_peers.end())
        {
            if (g_peers.size() >= 250) return;
            index = static_cast<uint8_t>(g_peers.size() + 1);
            g_peers[peer] = index;
            AddRecord(kPeer, index, peer.data(), peer.size());
        }
        else index = it->second;
        AddRecord(out ? kOut : kIn, index, data, bytes);
        g_packetBytes += bytes;
    }

    std::wstring ShelfDir(Shelf shelf)
    {
        if (shelf == Shelf::Favorites) return FilmsDir() + L"\\favorites";
        if (shelf == Shelf::Imported) return KitDir() + L"\\Imported";
        return FilmsDir();
    }

    std::wstring ExportDir() { return KitDir() + L"\\Exported"; }

    namespace
    {
        std::vector<Info> ListIn(Shelf shelf, const std::wstring& pattern, size_t max);
    }

    std::string MapMod(const Info& info)
    {
        if (info.stage < 30) return {};
        if (!info.stageMod.empty()) return info.stageMod;
        if (!info.haveCapsules) return {};
        static std::map<std::wstring, std::string> known; // film path -> its map mod (the slots are read once a start)
        if (auto it = known.find(info.path); it != known.end()) return it->second;
        std::wstring local = LocalStatePath(), maps = local.substr(0, local.find_last_of(L'\\')) + L"\\RoamingState\\mods\\Assets\\Data\\Map\\";
        std::string best;
        int bestHits = 2; // at least 3 of the film's spots
        for (const auto& [entry, mod] : mods::MapSlots())
        {
            wchar_t name[16];
            swprintf_s(name, L"st%02d.dat", entry);
            std::ifstream in(maps + name, std::ios::binary);
            std::vector<char> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::vector<std::array<float, 3>> orbs; // every layout's orb points
            for (size_t i = 0; i + 8 <= d.size(); ++i)
            {
                if (memcmp(&d[i], "CP00", 4) != 0) continue;
                uint32_t count = *reinterpret_cast<const uint32_t*>(&d[i + 4]) & 0xffff;
                for (uint32_t e = 0; e < count && i + 8 + e * 0x50 + 0x38 <= d.size(); ++e)
                    for (int k = 0; k < 3; ++k)
                    {
                        std::array<float, 3> p;
                        memcpy(p.data(), &d[i + 8 + e * 0x50 + 0x14 + k * 12], 12);
                        orbs.push_back(p);
                    }
            }
            int hits = 0;
            for (const auto& c : info.capsules)
            {
                if (fabsf(c[0]) + fabsf(c[1]) + fabsf(c[2]) < 0.01f) continue; // a slot without a player
                for (const auto& p : orbs)
                    if (fabsf(c[0] - p[0]) + fabsf(c[1] - p[1]) + fabsf(c[2] - p[2]) < 1.0f) { ++hits; break; }
            }
            if (hits > bestHits) bestHits = hits, best = mod;
        }
        Log(L"theatre: film %s on stage %d: map mod '%S' from its capsule spots (%d match)", info.file.c_str(), info.stage, best.c_str(), best.empty() ? 0 : bestHits);
        known[info.path] = best;
        return best;
    }

    std::vector<Info> List(size_t max, Shelf shelf)
    {
        return ListIn(shelf, shelf == Shelf::Recent ? L"film-*.pdfilm" : L"*.pdfilm", max);
    }

    namespace
    {
    std::vector<Info> ListIn(Shelf shelf, const std::wstring& pattern, size_t max)
    {
        const std::wstring dir = ShelfDir(shelf);
        std::vector<std::wstring> names;
        WIN32_FIND_DATAW fd;
        HANDLE find = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
        if (find != INVALID_HANDLE_VALUE)
        {
            do if (fd.nFileSizeLow > 64 || fd.nFileSizeHigh) names.push_back(fd.cFileName); while (FindNextFileW(find, &fd));
            FindClose(find);
        }
        std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return OlderFilm(b, a); }); // newest first
        std::vector<Info> films;
        static const char* kMonths[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        // Up to 100 films of a few MB each: only the start of each (the setup snapshot comes a few seconds in) and its last
        // record (the end record's time is the length) are read, not the whole file.
        constexpr size_t kHead = 256 * 1024;
        for (const auto& name : names)
        {
            if (films.size() >= max) break;
            if (shelf == Shelf::Recent && g_recording && name == g_name) continue; // still being written
            FILE* f = nullptr;
            if (_wfopen_s(&f, (dir + L"\\" + name).c_str(), L"rb") != 0 || !f) continue;
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            std::vector<uint8_t> d((std::min)(static_cast<size_t>(size > 0 ? size : 0), kHead));
            fseek(f, 0, SEEK_SET);
            d.resize(fread(d.data(), 1, d.size(), f));
            uint8_t tail[28] = {};
            bool haveTail = false;
            if (size >= 28 + 30 && fseek(f, size - 28, SEEK_SET) == 0) haveTail = fread(tail, 1, sizeof(tail), f) == sizeof(tail);
            fclose(f);
            if (d.size() < 30 || memcmp(d.data(), "PDFILM\0\0", 8) != 0) continue;
            Info info;
            info.file = name;
            info.path = dir + L"\\" + name;
            info.shelf = shelf;
            int mo = 0, day = 0, hh = 0, mm = 0;
            info.sequence = SequenceOf(name);
            const wchar_t* date = name.c_str() + (info.sequence ? 11 : 5); // past "film-00042-" (numbered) or "film-"
            if (swscanf_s(date, L"%*4d%2d%2d-%2d%2d", &mo, &day, &hh, &mm) == 4 && mo >= 1 && mo <= 12)
            {
                char when[32];
                sprintf_s(when, "%s %d %02d:%02d", kMonths[mo - 1], day, hh, mm);
                info.when = when;
            }
            size_t o = 30 + *reinterpret_cast<const uint16_t*>(&d[28]);
            uint32_t lastMs = 0;
            while (o + 12 <= d.size())
            {
                uint8_t type = d[o];
                uint16_t length = *reinterpret_cast<const uint16_t*>(&d[o + 2]);
                if (o + 12 + length > d.size()) break;
                lastMs = *reinterpret_cast<const uint32_t*>(&d[o + 4]);
                if (type == kOrder && length >= sizeof(Order) - sizeof(Order::lobby))
                {
                    Order order;
                    memcpy(&order, &d[o + 12], (std::min)(static_cast<size_t>(length), sizeof(order)));
                    order.lobby[sizeof(order.lobby) - 1] = 0;
                    info.sequence = order.sequence;
                    info.lobbySession = order.lobbySession;
                    info.matchInLobby = order.matchInLobby;
                    info.lobby = order.lobby;
                }
                if (type == kSnapshot && length >= kSnapshotV1)
                {
                    Snapshot s{};
                    memcpy(&s, &d[o + 12], (std::min)(static_cast<size_t>(length), sizeof(s)));
                    info.layout = s.layout;
                    info.version = s.version;
                    for (int i = 0; i < 4; ++i)
                    {
                        if (s.version >= 2)
                        {
                            memcpy(info.skills[i], s.skills[i], sizeof(info.skills[i]));
                            for (int16_t id : s.skills[i]) if (id > 0) info.haveSkills[i] = true;
                        }
                        info.present[i] = s.slots[i].present != 0;
                        info.name[i] = std::string(s.slots[i].name, strnlen(s.slots[i].name, sizeof(s.slots[i].name)));
                        info.team[i] = s.slots[i].team;
                        info.character[i] = s.version >= 2 ? s.character[i] : -1;
                    }
                    info.haveCapsules = s.version >= 3 && length >= offsetof(Snapshot, variant);
                    if (s.version >= 4 && length >= offsetof(Snapshot, stageMod))
                        for (int i = 0; i < 4; ++i) info.variant[i] = std::string(s.variant[i], strnlen(s.variant[i], sizeof(s.variant[i])));
                    if (info.haveCapsules) memcpy(info.capsules, s.capsules, sizeof(info.capsules));
                    info.gameType = s.gameType;
                    info.stage = s.stage;
                    if (s.version >= 5 && length >= sizeof(Snapshot)) info.stageMod = std::string(s.stageMod, strnlen(s.stageMod, sizeof(s.stageMod)));
                    for (const SlotInfo& slot : s.slots)
                    {
                        if (!slot.present || !slot.name[0]) continue;
                        if (!info.players.empty()) info.players += ", ";
                        info.players += std::string(slot.name, strnlen(slot.name, sizeof(slot.name)));
                    }
                }
                o += 12 + length;
            }
            // The end record (type 255, 16-byte payload) is the file's last 28 bytes when the film was closed properly.
            if (haveTail && tail[0] == kEnd && *reinterpret_cast<const uint16_t*>(&tail[2]) == 16)
            {
                lastMs = *reinterpret_cast<const uint32_t*>(&tail[4]);
                info.packets = *reinterpret_cast<const uint32_t*>(&tail[12]);
                // No match traffic at all: a film of the Lab's skill preview or an offline battle (made before Experimental
                // 187), nothing to play: left out of the Theater list.
                if (*reinterpret_cast<const uint64_t*>(&tail[16]) == 0) continue;
            }
            info.minutes = lastMs / 60000.0;
            films.push_back(std::move(info));
        }
        return films;
    }

    // The film is one of a shelf's (its path is that shelf's folder and its name), not being recorded.
    bool Movable(const Info& film)
    {
        if (film.file.empty() || film.file.find_first_of(L"\\/:") != std::wstring::npos) return false;
        if (_wcsicmp(film.path.c_str(), (ShelfDir(film.shelf) + L"\\" + film.file).c_str()) != 0) return false;
        return !(film.shelf == Shelf::Recent && g_recording && film.file == g_name);
    }
    }

    bool Delete(const Info& film)
    {
        if (!Movable(film)) return false;
        bool ok = DeleteFileW(film.path.c_str()) != 0;
        Log(L"film: %s deleted by the player%s", film.path.c_str(), ok ? L"" : L" - FAILED");
        return ok;
    }

    std::string ToggleFavorite(const Info& film)
    {
        if (!Movable(film)) return "That film can't be moved now.";
        bool ok;
        std::string result;
        if (film.shelf == Shelf::Favorites)
        {
            ok = MoveFileExW(film.path.c_str(), (FilmsDir() + L"\\" + film.file).c_str(), 0) != 0;
            result = ok ? "Taken out of Favorites (back in the Library)." : "Couldn't move it back to the Library.";
        }
        else
        {
            std::wstring favorites = ShelfDir(Shelf::Favorites);
            CreateDirectoryW(FilmsDir().c_str(), nullptr);
            CreateDirectoryW(favorites.c_str(), nullptr);
            std::wstring to = favorites + L"\\" + film.file;
            if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) return "It's already in Favorites.";
            ok = film.shelf == Shelf::Recent ? MoveFileExW(film.path.c_str(), to.c_str(), 0) != 0 : CopyFileW(film.path.c_str(), to.c_str(), TRUE) != 0;
            result = ok ? "Added to Favorites." : "Couldn't add it to Favorites.";
        }
        Log(L"film: %s - %S (%lu)", film.path.c_str(), result.c_str(), ok ? 0ul : GetLastError());
        return result;
    }

    std::string Export(const Info& film)
    {
        if (!Movable(film)) return "That film can't be exported now.";
        std::wstring dir = ExportDir();
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring to = dir + L"\\" + film.file;
        if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) return "Already exported (in the Exported folder).";
        bool ok = CopyFileW(film.path.c_str(), to.c_str(), TRUE) != 0;
        DWORD error = ok ? 0 : GetLastError();
        Log(L"film: %s exported to %s%s (%lu)", film.path.c_str(), dir.c_str(), ok ? L"" : L" - FAILED", error);
        if (ok) return "Exported to the Exported folder next to Setup.bat.";
        return error == ERROR_ACCESS_DENIED ? "Couldn't export: restart the game so pdlaunch sets up the Exported folder." : "Couldn't export it.";
    }

    bool Load(const std::wstring& file, std::vector<Event>& events, Info& info)
    {
        events.clear();
        // A full path (Info::path) or a name in the Recent folder.
        std::wstring path = file.find(L'\\') != std::wstring::npos ? file : FilmsDir() + L"\\" + file;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> d(size > 0 && size < 256 * 1024 * 1024 ? size : 0);
        d.resize(fread(d.data(), 1, d.size(), f));
        fclose(f);
        if (d.size() < 30 || memcmp(d.data(), "PDFILM\0\0", 8) != 0) return false;
        {
            std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
            for (Shelf shelf : { Shelf::Recent, Shelf::Favorites, Shelf::Imported })
            {
                if (_wcsicmp(path.c_str(), (ShelfDir(shelf) + L"\\" + name).c_str()) != 0) continue;
                std::vector<Info> one = ListIn(shelf, name, 1);
                if (!one.empty()) info = one[0];
            }
        }
        // The game's stream table (0x1403fb4d0): data size and whether it carries a sequence number.
        static const int kSize[26] = { 40, 8, 28, 96, 28, 96, 28, 32, 12, 28, 12, 4, 16, 4, 6, 4, 2, 3, 1, 4, 6, 28, 8, 4, 6, 4 };
        size_t o = 30 + *reinterpret_cast<const uint16_t*>(&d[28]);
        while (o + 12 <= d.size())
        {
            uint8_t type = d[o];
            uint16_t length = *reinterpret_cast<const uint16_t*>(&d[o + 2]);
            uint32_t ms = *reinterpret_cast<const uint32_t*>(&d[o + 4]);
            if (o + 12 + length > d.size()) break;
            const uint8_t* p = &d[o + 12];
            o += 12 + length;
            if (type == kLook && length == 2 && d[o - 12 - length + 1] < 4)
            {
                Event e;
                e.ms = ms;
                e.slot = d[o - 12 - length + 1];
                e.stream = kLookStream;
                e.data.assign(p, p + 2);
                events.push_back(std::move(e));
                continue;
            }
            if (type != kIn && type != kOut) continue;
            // 7-byte mesh header (type 0x40 = game data, u32 length), 8-byte message header (kind 8), then the block.
            if (length < 15 + 24 || p[2] != 0x40 || *reinterpret_cast<const uint32_t*>(p + 3) != length) continue;
            if (*reinterpret_cast<const uint16_t*>(p + 11) != 8) continue;
            uint64_t mask = *reinterpret_cast<const uint64_t*>(p + 15);
            if (mask >> 63) continue; // end-of-match message
            uint32_t slot = *reinterpret_cast<const uint32_t*>(p + 23);
            uint32_t half = *reinterpret_cast<const uint32_t*>(p + 27);
            size_t at = 15 + 24;
            for (int i = 0; i < 26; ++i)
            {
                if (!((mask >> i) & 1)) continue;
                bool sequenced = i >= 2;
                size_t need = kSize[i] + (sequenced ? 4 : 0);
                if (at + need > length) { at = length + 1; break; }
                Event e;
                e.ms = ms;
                e.slot = static_cast<uint8_t>(slot);
                e.stream = static_cast<uint8_t>(i);
                e.half = half;
                // A sequenced stream's u32 number comes after its data (Condition's and DmgEffect's numbers count 0, 1, 2
                // there, and their data then names real players and skills; read before, it was 4 bytes off).
                e.number = sequenced ? *reinterpret_cast<const uint32_t*>(p + at + kSize[i]) : 0;
                e.data.assign(p + at, p + at + kSize[i]);
                events.push_back(std::move(e));
                at += need;
            }
        }
        std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.ms < b.ms; });
        // Films without recorded arsenals: each player's deck is the skills seen in their hand (CardKind: 4 shorts, the
        // card in each hand slot; 0 or -1 = none) and the skills they fired (FireStartReq: the id is the u16 at +20; the
        // hand alone missed most of them), repeated to 30 cards.
        std::vector<int16_t> seen[4];
        auto see = [&](int slot, int16_t id)
        {
            if (id > 0 && std::find(seen[slot].begin(), seen[slot].end(), id) == seen[slot].end()) seen[slot].push_back(id);
        };
        for (const Event& e : events)
        {
            if (e.slot >= 4 || info.haveSkills[e.slot]) continue;
            if (e.stream == 1 && e.data.size() >= 8)
                for (int h = 0; h < 4; ++h) see(e.slot, *reinterpret_cast<const int16_t*>(&e.data[h * 2]));
            else if (e.stream == 2 && e.data.size() >= 22)
                see(e.slot, *reinterpret_cast<const int16_t*>(&e.data[20]));
        }
        for (int s = 0; s < 4; ++s)
        {
            if (info.haveSkills[s] || seen[s].empty()) continue;
            for (int k = 0; k < 30; ++k) info.skills[s][k] = seen[s][k % seen[s].size()];
            info.haveSkills[s] = true;
        }
        return true;
    }

    void Start()
    {
        static std::once_flag once;
        std::call_once(once, []
        {
            std::thread([] // the writer: about once a second
            {
                for (;;)
                {
                    Sleep(1000);
                    if (g_recording) Drain();
                }
            }).detach();
            std::thread([] // the watcher: a film per match
            {
                int last = -1;
                bool snapshot = false;
                for (;;)
                {
                    Sleep(50);
                    int state = Var<int32_t>(0x1404bc950);
                    bool match = state != 0 && state != 13;
                    // Only online matches (game mode 0x1404bc9d4: 4 host, 5 joiner). The Lab's skill preview runs a town session
                    // (mode 0) and debug-menu battles are offline: both made empty films (the user, 2026-11-21).
                    int mode = Var<int32_t>(0x1404bc9d4);
                    bool online = mode == 4 || mode == 5;
                    if (match && online && !g_recording && !gamepatches::TestBattle()) { snapshot = false; OpenFilm(); } // not Test Arsenal / playback
                    if (g_recording && state != last)
                    {
                        std::lock_guard guard(g_lock);
                        AddRecord(kState, 0, &state, sizeof(state));
                    }
                    if (g_recording && state == 6 && !snapshot)
                    {
                        Snapshot s{};
                        if (TakeSnapshot(s))
                        {
                            for (int i = 0; i < 4; ++i)
                                if (gamepatches::FilmVariant(i, s.variant[i], sizeof(s.variant[i])))
                                    Log(L"film: slot %d plays an Advanced pick: '%S' (character value %X)", i, s.variant[i], s.character[i]);
                            if (s.stage >= 30) strncpy_s(s.stageMod, mods::MapSlotMod(s.stage).c_str(), _TRUNCATE);
                            std::lock_guard guard(g_lock);
                            AddRecord(kSnapshot, 0, &s, sizeof(s));
                        }
                        snapshot = true;
                        Log(L"film: match setup recorded (type %d, rule %d, stage %d, layout %d, this PC slot %d%s)", s.gameType, s.rule, s.stage, s.layout,
                            s.localSlot, s.test ? L", Test Arsenal" : L"");
                    }
                    // This PC's camera tilt, for every player's film (the game doesn't send it): to the other players and
                    // into this PC's own film, when it changes (at most 20 a second) and at least every half second.
                    if (state == 6 && !gamepatches::TestBattle())
                    {
                        static float sent = 2.0f;
                        static ULONGLONG sentAt = 0;
                        float tilt;
                        ULONGLONG now = GetTickCount64();
                        if (LocalTilt(tilt) && (std::fabs(tilt - sent) > 0.01f || now - sentAt >= 500))
                        {
                            int slot = Var<int32_t>(0x1404bbe00);
                            p2p::SendLook(slot, tilt);
                            Look(slot, tilt);
                            sent = tilt;
                            sentAt = now;
                        }
                    }
                    if (!match && g_recording) CloseFilm();
                    last = state;
                }
            }).detach();
            Log(L"film: recorder ready (each match is saved to LocalState\\pdnet\\films, the newest %zu kept)", kKeepFilms);
        });
    }
}
