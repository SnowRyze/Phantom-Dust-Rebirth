#include "pch.h"
#include "rulesets.h"
#include "log.h"
#include <algorithm>
#include <cstdio>
#include <iterator>

// File: <kit>\Rulesets\<name>.pdrules, UTF-8 text, one "key=value" a line after the first:
//   Phantom Dust Rebirth ruleset
//   name=My Ruleset
//   type=0            (game type: 0 Battle Royale, 1 Tag Team, 2 One-on-One)
//   rule=11           (game rule: 0 Standard Battle ... 11 Annihilate the Odd One)
//   bodytags=1        (Nametags on Bodies)
//   settings=20,0,10,...  (the Lobby Settings, the same text as the PD_MATCH lobby attribute)
// Unknown keys are skipped, so later versions can add some.
namespace pdnet::rulesets
{
    namespace
    {
        const char* kHeader = "Phantom Dust Rebirth ruleset";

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

        std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); } // ASCII only (CleanName)

        bool Read(const std::wstring& path, Ruleset& r)
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
            char line[1024];
            bool header = false, any = false;
            while (fgets(line, sizeof(line), f))
            {
                std::string s = line;
                if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (!header) { header = s == kHeader; if (!header) break; continue; }
                size_t eq = s.find('=');
                if (eq == std::string::npos) continue;
                std::string key = s.substr(0, eq), value = s.substr(eq + 1);
                if (key == "name") r.name = CleanName(value);
                else if (key == "type") r.gameType = atoi(value.c_str());
                else if (key == "rule") r.rule = atoi(value.c_str());
                else if (key == "bodytags") r.bodyTags = value != "0";
                else if (key == "settings") { r.settings = value; any = true; }
            }
            fclose(f);
            if (!header || !any) return false;
            if (r.name.empty())
            {
                std::wstring file = path.substr(path.find_last_of(L'\\') + 1);
                r.name = CleanName(std::string(file.begin(), file.end() - (std::min<size_t>)(8, file.size()))); // without .pdrules
            }
            r.path = path;
            return true;
        }
    }

    std::wstring Dir() { return KitDir() + L"\\Rulesets"; }

    std::string CleanName(const std::string& name)
    {
        std::string out;
        for (char ch : name)
            if (ch >= 32 && ch < 127 && ch != '%' && out.size() < 32) out += ch;
        while (!out.empty() && out.back() == ' ') out.pop_back();
        while (!out.empty() && out.front() == ' ') out.erase(0, 1);
        return out;
    }

    std::vector<Ruleset> List()
    {
        std::vector<Ruleset> list;
        WIN32_FIND_DATAW found;
        HANDLE find = FindFirstFileW((Dir() + L"\\*.pdrules").c_str(), &found);
        if (find == INVALID_HANDLE_VALUE) return list;
        do
        {
            if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            Ruleset r;
            if (Read(Dir() + L"\\" + found.cFileName, r)) list.push_back(r);
        } while (FindNextFileW(find, &found));
        FindClose(find);
        std::sort(list.begin(), list.end(), [](const Ruleset& a, const Ruleset& b) { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
        return list;
    }

    std::string SuggestedName()
    {
        std::vector<Ruleset> list = List();
        for (int n = 1;; ++n)
        {
            std::string name = "Ruleset " + std::to_string(n);
            if (std::none_of(list.begin(), list.end(), [&](const Ruleset& r) { return _stricmp(r.name.c_str(), name.c_str()) == 0; })) return name;
        }
    }

    std::string Save(const std::string& wanted, int gameType, int rule, bool bodyTags, const std::string& settings, std::string& savedAs)
    {
        std::string base = CleanName(wanted);
        if (base.empty()) base = SuggestedName();
        // The file name: the name without the characters Windows doesn't allow there.
        std::string file;
        for (char ch : base) file += strchr("\\/:*?\"<>|", ch) ? '_' : ch;
        CreateDirectoryW(Dir().c_str(), nullptr);
        std::vector<Ruleset> list = List();
        std::string name = base;
        std::wstring path = Dir() + L"\\" + Widen(file) + L".pdrules";
        for (int n = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES ||
                        std::any_of(list.begin(), list.end(), [&](const Ruleset& r) { return _stricmp(r.name.c_str(), name.c_str()) == 0; }); ++n)
        {
            name = base + " " + std::to_string(n);
            path = Dir() + L"\\" + Widen(file) + L" " + std::to_wstring(n) + L".pdrules";
        }
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f)
        {
            DWORD error = GetLastError();
            Log(L"rulesets: couldn't write %s (%lu)", path.c_str(), error);
            return "Couldn't save it: restart the game so pdlaunch sets up the Rulesets folder.";
        }
        fprintf(f, "%s\r\nname=%s\r\ntype=%d\r\nrule=%d\r\nbodytags=%d\r\nsettings=%s\r\n", kHeader, name.c_str(), gameType, rule, bodyTags ? 1 : 0, settings.c_str());
        bool ok = fclose(f) == 0;
        Log(L"rulesets: saved '%S' (type %d, rule %d, %S) as %s%s", name.c_str(), gameType, rule, settings.c_str(), path.c_str(), ok ? L"" : L" - FAILED");
        if (!ok) return "Couldn't save it.";
        savedAs = name;
        return "";
    }

    bool Delete(const Ruleset& ruleset)
    {
        bool ok = DeleteFileW(ruleset.path.c_str()) != 0;
        Log(L"rulesets: %s deleted by the player%s", ruleset.path.c_str(), ok ? L"" : L" - FAILED");
        return ok;
    }

    const char* TypeName(int t)
    {
        static const char* names[] = { "Battle Royale", "Tag Team", "One-on-One" };
        return t >= 0 && t < 3 ? names[t] : "an unknown game type";
    }

    const char* TypeShort(int t)
    {
        static const char* names[] = { "BR", "Tag", "1v1" };
        return t >= 0 && t < 3 ? names[t] : "?";
    }

    const char* RuleName(int r)
    {
        static const char* names[] = { "Standard Battle", "Ante", "Quick", "Puny", "Heavy", "Special Environment", "Single School",
                                       "Highlander", "Puny Only", "Heavy Only", "KO Battle", "Annihilate the Odd One" };
        return r >= 0 && r < static_cast<int>(std::size(names)) ? names[r] : "an unknown rule";
    }

    std::string MatchName(int t, int r)
    {
        if (Capsule(t, r)) return "Capture the Capsule";
        return std::string(TypeName(t)) + " - " + RuleName(r);
    }

    std::string MatchShort(int t, int r)
    {
        if (Capsule(t, r)) return "Capsule";
        return std::string(TypeShort(t)) + " " + RuleShort(r);
    }

    const char* RuleShort(int r)
    {
        static const char* names[] = { "Standard", "Ante", "Quick", "Puny", "Heavy", "Spec Enviro", "1 School", "Highlander",
                                       "Puny Only", "Heavy Only", "KO", "Odd One" };
        return r >= 0 && r < static_cast<int>(std::size(names)) ? names[r] : "?";
    }
}
