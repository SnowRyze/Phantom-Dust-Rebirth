#include "pch.h"
#include "mods.h"
#include "config.h"
#include "gamepatches.h"
#include "pdpl.h"
#include "log.h"
#include <algorithm>
#include <condition_variable>
#include <fstream>
#include <map>

namespace pdnet::mods
{
    namespace
    {
        std::mutex g_resultsLock;
        std::vector<std::string> g_results;
        std::atomic<bool> g_lobbyStart{ false };
        std::mutex g_tagLock;
        std::string g_tag;        // guarded by g_tagLock
        bool g_tagRead = false;   // "
        std::mutex g_liveLock;    // one live change at a time

        std::vector<std::string> Fields(const std::string& line, char sep)
        {
            std::vector<std::string> out(1);
            for (char c : line)
                if (c == sep) out.emplace_back();
                else out.back() += c;
            return out;
        }

        // A tag's parts must not hold the separators.
        std::string Clean(std::string s)
        {
            for (char& c : s) if (c == ',' || c == ':' || c == '\t' || c == '\r' || c == '\n') c = '_';
            return s;
        }
    }

    namespace
    {
        std::string ReadTag()
        {
            std::string out;
            g_lobbyStart = false;
            if (!GetModuleHandleW(L"pd_loader_core.dll")) return out; // no PDPL this start: no mods loaded
            std::ifstream in(LocalStatePath() + L"\\pdnet\\mods-state.txt", std::ios::binary);
            std::string line;
            std::vector<std::string> names;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                auto f = Fields(line, '\t');
                if (f[0] == "lobbystart") g_lobbyStart = true;
                // mod id on|off source name version author online touches plugins files problem path after before description sha tag
                if (f[0] != "mod" || f.size() < 17) continue;
                bool loaded = f[2] == "on" && !f[12].empty() && f[11].rfind("has plugins", 0) != 0;
                if (!loaded || f[7] == "local" || f[16].empty()) continue;
                out += (out.empty() ? "" : ",") + Clean(f[1]) + ":" + Clean(f[16]);
                if (f[3] == "catalog" && f.size() > 17 && !f[17].empty()) out += ":" + Clean(f[17]);
                names.push_back(f[1]);
            }
            std::string list;
            for (auto& n : names) list += (list.empty() ? "" : ", ") + n;
            Log(L"mods: gameplay mods in use (what lobbies compare): %S%s", list.empty() ? "none" : list.c_str(), g_lobbyStart ? L" - a lobby's, as asked when joining it" : L"");
            return out;
        }

        std::string LiveFile(const wchar_t* name)
        {
            std::ifstream in(LocalStatePath() + L"\\pdnet\\" + name, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }

        void WriteLiveFile(const wchar_t* name, const std::string& text)
        {
            std::wstring path = LocalStatePath() + L"\\pdnet\\" + name, tmp = path + L".tmp";
            FILE* f = nullptr;
            if (_wfopen_s(&f, tmp.c_str(), L"wb") || !f) return;
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
            for (int i = 0; i < 400 && !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING); ++i) Sleep(5); // (pdlaunch may be reading it)
        }

        // One live change, start to end (pdlaunch.cpp, WatchLiveMods, is the other side of the files).
        Live RunLive(const std::string& reason, std::string& why)
        {
            if (!LiveAvailable()) { why = "PDPL here can't change mods while the game runs"; return Live::NotNow; }
            if (!gamepatches::CanSwapMods()) { why = "a match or its lobby is on screen"; return Live::NotNow; }
            static std::atomic<uint32_t> counter{ GetTickCount() };
            std::string number = std::to_string(++counter);
            Log(L"mods: live: asking pdlaunch (%S, request %S)", reason.c_str(), number.c_str());
            WriteLiveFile(L"mods-live.txt", number);
            bool working = false, unmounted = false;
            Live result = Live::Failed;
            ULONGLONG start = GetTickCount64();
            for (;;)
            {
                Sleep(50);
                std::string reply = LiveFile(L"mods-reply.txt");
                std::string state = reply.rfind(number + "\t", 0) == 0 ? reply.substr(number.size() + 1) : "";
                working = working || !state.empty();
                ULONGLONG waited = GetTickCount64() - start;
                if (!working && waited > 4000) { DeleteFileW((LocalStatePath() + L"\\pdnet\\mods-live.txt").c_str()); why = "pdlaunch didn't answer"; break; }
                if (waited > 300000) { why = "pdlaunch took too long"; break; }
                if (state == "ready" && !unmounted)
                {
                    std::string bad;
                    if (!gamepatches::CanSwapMods()) bad = "a match or its lobby came on screen";
                    else if (!pdpl::UnmountArchives(bad)) pdpl::MountArchives(); // some may be out already
                    else unmounted = true;
                    WriteLiveFile(L"mods-go.txt", number + (unmounted ? "\tgo" : "\tno"));
                    if (!unmounted) { why = bad; result = Live::NotNow; break; }
                }
                else if (state == "done") { result = Live::Done; break; }
                else if (state.rfind("restart", 0) == 0) { why = state.size() > 8 ? state.substr(8) : ""; result = Live::Restart; break; }
                else if (state == "failed") { why = "pdlaunch couldn't (see pdlaunch.log)"; break; }
            }
            if (unmounted) pdpl::MountArchives(); // whatever is in the folder now: the new mods, or the old ones
            if (result == Live::Done)
            {
                {
                    std::lock_guard guard(g_tagLock);
                    g_tag = ReadTag();
                    g_tagRead = true;
                }
                gamepatches::ModsSwapped();
            }
            Log(L"mods: live: %s%S (%llu ms)", result == Live::Done ? L"done" : result == Live::Restart ? L"at the next game start, these load only then: " : L"not done: ", why.c_str(), GetTickCount64() - start);
            return result;
        }
    }

    std::string LobbyTag()
    {
        std::lock_guard guard(g_tagLock);
        if (!g_tagRead) g_tag = ReadTag(), g_tagRead = true;
        return g_tag;
    }

    bool LiveAvailable() { return pdpl::LiveReady(); }

    Live ApplyLive(const char* reason, DWORD timeoutMs, std::string& why)
    {
        struct Shared { std::mutex lock; std::condition_variable ready; bool finished = false; Live result = Live::Failed; std::string why; };
        auto shared = std::make_shared<Shared>();
        std::thread([shared, text = std::string(reason)]
        {
            std::string w;
            Live r;
            {
                std::lock_guard one(g_liveLock);
                r = RunLive(text, w);
            }
            std::lock_guard guard(shared->lock);
            shared->result = r;
            shared->why = w;
            shared->finished = true;
            shared->ready.notify_all();
        }).detach();
        std::unique_lock guard(shared->lock);
        if (!shared->ready.wait_for(guard, std::chrono::milliseconds(timeoutMs), [&] { return shared->finished; })) return Live::Busy;
        why = shared->why;
        return shared->result;
    }

    size_t Count(const std::string& lobbyTag) { return lobbyTag.empty() ? 0 : Fields(lobbyTag, ',').size(); }

    // Two entries ("id:sha12[:tag]") are the same mod version: the same id and either the same file (sha) or the same
    // release tag (the user, 2026-12-01: a lobby's Ashes2Dust v2.1.7 had another sha than this PC's v2.1.7 - the release's
    // zip was uploaded again under the same tag - and joining was refused though both have v2.1.7).
    bool SameEntry(const std::string& a, const std::string& b)
    {
        if (a == b) return true;
        auto x = Fields(a, ':'), y = Fields(b, ':');
        if (x[0] != y[0]) return false;
        if (x.size() > 1 && y.size() > 1 && x[1] == y[1]) return true;
        return x.size() > 2 && y.size() > 2 && !x[2].empty() && x[2] == y[2];
    }

    bool Differs(const std::string& lobbyTag)
    {
        std::vector<std::string> theirs, mine;
        if (!lobbyTag.empty()) theirs = Fields(lobbyTag, ',');
        if (std::string own = LobbyTag(); !own.empty()) mine = Fields(own, ',');
        if (theirs.size() != mine.size()) return true;
        for (const auto& t : theirs)
        {
            bool found = false;
            for (const auto& m : mine) found = found || SameEntry(t, m);
            if (!found) return true;
        }
        return false;
    }

    bool LobbyStart()
    {
        LobbyTag();
        return g_lobbyStart;
    }

    bool RequestForNextStart(const std::string& lobbyId, const std::string& lobbyTag, std::string& why)
    {
        if (!GetConfig().lobbyModsAuto)
        {
            why = "lobby_mods=off";
            return false;
        }
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        uint64_t now = ((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000000ull - 11644473600ull; // Unix seconds (pdlaunch reads it)
        std::string text = "lobby\t" + lobbyId + "\ntime\t" + std::to_string(now) + "\n";
        if (!lobbyTag.empty())
            for (const auto& entry : Fields(lobbyTag, ','))
            {
                auto p = Fields(entry, ':');
                if (p.size() < 2 || p[0].empty()) continue;
                text += "mod\t" + p[0] + "\t" + p[1] + (p.size() > 2 ? "\t" + p[2] : "") + "\n";
            }
        std::wstring path = LocalStatePath() + L"\\pdnet\\lobby-mods.txt";
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") || !f)
        {
            why = "couldn't write lobby-mods.txt";
            return false;
        }
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
        Log(L"mods: lobby %S has other mods (%S) - set up for the next game start (lobby-mods.txt)", lobbyId.c_str(), lobbyTag.empty() ? "none" : lobbyTag.c_str());
        return true;
    }

    namespace
    {
        std::atomic<uint32_t> g_joinNumber{ 0 };   // the lobby joined: a newer one (or leaving again) ends an older's restore
    }

    namespace
    {
        std::mutex g_syncLock;
        std::string g_syncText;                     // guarded by g_syncLock
        std::atomic<bool> g_syncing{ false }, g_syncCancel{ false };

        void SyncSay(const std::string& text)
        {
            {
                std::lock_guard guard(g_syncLock);
                g_syncText = text;
            }
            Log(L"mods: sync: %S", text.c_str());
        }

        // mods-state.txt's names: id -> name (catalog mods not here yet are shown by id until they are)
        std::map<std::string, std::string> Names()
        {
            std::map<std::string, std::string> out;
            std::ifstream in(LocalStatePath() + L"\\pdnet\\mods-state.txt", std::ios::binary);
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                auto f = Fields(line, '\t');
                if (f[0] == "mod" && f.size() > 4 && !f[4].empty()) out[f[1]] = f[4];
            }
            return out;
        }

        std::string Joined(const std::vector<std::string>& v)
        {
            std::string out;
            for (const auto& e : v) out += (out.empty() ? "" : ",") + e;
            return out;
        }
    }

    std::string MapSlotMod(int entry)
    {
        std::ifstream in(LocalStatePath() + L"\\pdnet\\map-slots.txt", std::ios::binary);
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto f = Fields(line, '\t');
            if (f[0] == "slot" && f.size() > 3 && atoi(f[1].c_str()) == entry) return f[3];
        }
        return entry == 30 ? gamepatches::ActiveMapId() : std::string(); // the custom map entry (map-slots.txt "map" lines)
    }

    std::vector<std::pair<int, std::string>> MapSlots()
    {
        std::vector<std::pair<int, std::string>> out;
        std::ifstream in(LocalStatePath() + L"\\pdnet\\map-slots.txt", std::ios::binary);
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto f = Fields(line, '\t');
            if (f[0] == "slot" && f.size() > 3) out.emplace_back(atoi(f[1].c_str()), f[3]);
            else if (f[0] == "map" && f.size() > 2) out.emplace_back(30, f[2]); // a custom map, read when picked (entry 30)
        }
        return out;
    }

    std::string ModName(const std::string& id)
    {
        if (id.empty()) return {};
        auto names = Names();
        auto it = names.find(id);
        return it != names.end() ? it->second : std::string();
    }

    bool SyncForLobby(const std::string& lobbyId, const std::string& lobbyTag)
    {
        ++g_joinNumber;                           // no "own mods back" from an earlier lobby meanwhile
        g_syncCancel = false;
        g_syncing = true;
        std::vector<std::string> wanted, mine;
        if (!lobbyTag.empty()) wanted = Fields(lobbyTag, ',');
        if (std::string own = LobbyTag(); !own.empty()) mine = Fields(own, ',');
        auto names = Names();
        auto nameOf = [&](const std::string& entry)
        {
            auto p = Fields(entry, ':');
            auto it = names.find(p[0]);
            std::string n = it != names.end() ? it->second : p[0];
            return p.size() > 2 && !p[2].empty() ? n + " " + p[2] : n;
        };
        auto here = [&](const std::string& entry) { for (const auto& m : mine) if (SameEntry(entry, m)) return true; return false; };
        Log(L"mods: sync: lobby %S has %zu mod(s) (%S); here %S", lobbyId.c_str(), wanted.size(), lobbyTag.empty() ? "none" : lobbyTag.c_str(),
            mine.empty() ? "none" : Joined(mine).c_str());

        bool restartAsked = false, changed = false;
        auto fail = [&](const std::string& reason)
        {
            Log(L"mods: sync: not joining lobby %S - %S", lobbyId.c_str(), reason.c_str());
            SyncSay("Couldn't join: " + reason);
            Sleep(5000);                          // the reason stays up a moment before the game says it couldn't join
            DeleteFileW((LocalStatePath() + L"\\pdnet\\lobby-mods.txt").c_str());
            if (changed)                          // the backup: this PC's own mods (settings.ini's list) back, now
            {
                SyncSay("Couldn't join: " + reason + "\nPutting your own mods back...");
                std::string why;
                Live r = ApplyLive("lobby sync failed: this PC's own mods back", 180000, why);
                if (r != Live::Done)
                {
                    SyncSay("Your own mods couldn't come back now (" + why.substr(0, 60) + ").\nThey will at the next game start.");
                    Sleep(4000);
                }
            }
            if (restartAsked)                     // the lobby's mods for the next start
            {
                std::string why;
                RequestForNextStart(lobbyId, lobbyTag, why);
            }
            g_syncing = false;
            return false;
        };

        if (!GetConfig().lobbyModsAuto) return fail("lobby mods are off here (settings: lobby_mods=off)");
        if (!LiveAvailable()) return fail(pdpl::NotLiveWhy());

        // The steps: what the lobby doesn't use goes first, then each of its mods that isn't here (lobby order).
        std::vector<std::string> keep, load;
        for (const auto& e : wanted) (here(e) ? keep : load).push_back(e);
        bool extras = false;
        for (const auto& e : mine) { bool used = false; for (const auto& w : wanted) used = used || SameEntry(w, e); extras = extras || !used; }
        size_t total = wanted.size(), done = keep.size();
        std::vector<std::string> now = keep;       // the lobby's mods in use so far, in the lobby's order
        auto inOrder = [&](std::vector<std::string> v)
        {
            std::vector<std::string> out;
            for (const auto& e : wanted) if (std::find(v.begin(), v.end(), e) != v.end()) out.push_back(e);
            return out;
        };
        auto step = [&](const std::string& label, const std::string& entry) -> bool
        {
            if (g_syncCancel) return fail("stopped (B)");
            SyncSay(label);
            std::vector<std::string> target = now;
            if (!entry.empty()) target.push_back(entry);
            target = inOrder(target);
            std::string why;
            if (!RequestForNextStart(lobbyId, Joined(target), why)) return fail(why);
            changed = true;
            Live r = ApplyLive("syncing a lobby's mods", 180000, why);
            if (r == Live::Restart)
            {
                restartAsked = true;
                return fail((entry.empty() ? std::string("a mod") : nameOf(entry)) + " loads only at game start.\nRestart the game and join again (it's set up).");
            }
            if (r == Live::Busy) return fail("still downloading " + (entry.empty() ? std::string("") : nameOf(entry)) + ".\nJoin again in a moment.");
            if (r != Live::Done) return fail(why.empty() ? std::string("the mods couldn't change") : why);
            names = Names();                     // a mod new here has its name now
            // The exact version: archive and release as the lobby's
            std::vector<std::string> in;
            if (std::string own = LobbyTag(); !own.empty()) in = Fields(own, ',');
            bool inNow = false;
            for (const auto& e : in) inNow = inNow || SameEntry(entry, e);
            if (!entry.empty() && !inNow)
            {
                auto id = Fields(entry, ':')[0];
                std::string got;
                for (const auto& e : in) if (Fields(e, ':')[0] == id) got = e;
                Log(L"mods: sync: %S - wanted %S, here now %S", id.c_str(), entry.c_str(), got.empty() ? "nothing" : got.c_str());
                if (got.empty()) return fail("couldn't get " + nameOf(entry) + ".");
                auto g = Fields(got, ':');
                return fail("version differs: " + nameOf(entry) + " in the lobby,\n" + (g.size() > 2 && !g[2].empty() ? g[2] : "another build") + " here.");
            }
            now = target;
            Sleep(1000);                         // a second between mods: each one in before the next
            return true;
        };

        if (extras && !step("Syncing mods: turning off what the lobby doesn't use", "")) return false;
        for (const auto& e : load)
            if (!step("Syncing mods (" + std::to_string(++done) + "/" + std::to_string(total) + "): " + nameOf(e), e)) return false;
        if (Differs(lobbyTag)) return fail("the mods still differ from the lobby's.");
        SyncSay(total ? "Mods synced (" + std::to_string(total) + "/" + std::to_string(total) + ") - joining" : "Mods synced - joining");
        Log(L"mods: sync: done, the lobby's mods are in use (%zu)", total);
        Sleep(500);
        g_syncing = false;
        return true;
    }

    bool Syncing() { return g_syncing; }
    void CancelSync() { if (g_syncing && !g_syncCancel.exchange(true)) Log(L"mods: sync: B - stopping after this mod"); }

    std::string SyncText()
    {
        std::lock_guard guard(g_syncLock);
        return g_syncText;
    }

    void LobbyLeft()
    {
        uint32_t number = ++g_joinNumber;
        // This PC's own mods again, once out of the lobby (a restart the lobby needs keeps its request: nothing was changed).
        std::thread([number]
        {
            for (int i = 0; i < 300; ++i)
            {
                Sleep(1000);
                if (g_joinNumber != number) return; // another lobby already
                std::lock_guard one(g_liveLock); // after a change still going on
                LobbyTag();
                if (!g_lobbyStart) return;
                if (!gamepatches::CanSwapMods()) continue;
                DeleteFileW((LocalStatePath() + L"\\pdnet\\lobby-mods.txt").c_str());
                std::string why;
                if (RunLive("out of the lobby: this PC's own mods", why) == Live::Done) return;
            }
        }).detach();
    }

    namespace { std::atomic<ULONGLONG> g_listOpenedAt{ 0 }; }
    void ListOpened() { g_listOpenedAt = GetTickCount64(); }
    bool ListJustOpened() { ULONGLONG at = g_listOpenedAt; return at && GetTickCount64() - at < 3000; }

    void SetSearchResults(std::vector<std::string> tags)
    {
        std::lock_guard guard(g_resultsLock);
        g_results = std::move(tags);
    }

    std::string SearchResultTag(size_t index)
    {
        std::lock_guard guard(g_resultsLock);
        return index < g_results.size() ? g_results[index] : std::string();
    }
}
