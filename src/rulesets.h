#pragma once
// Saved rulesets (the user, 2026-12-08, after Halo 3's game variants): the lobby's Lobby Settings plus its game type and
// rule, kept as small text files in the Rulesets folder next to the kit's Setup.bat so players can share them. See
// rulesets.cpp for the file format; the Lobby Settings' Rulesets page (gamepatches.cpp) saves and loads them.
#include <string>
#include <vector>

namespace pdnet::rulesets
{
    struct Ruleset
    {
        std::wstring path;     // its file
        std::string name;      // as saved (printable ASCII, no %)
        int gameType = -1;     // 0 Battle Royale, 1 Tag Team, 2 One-on-One (-1 unknown)
        int rule = -1;         // 0 Standard Battle ... 11 Annihilate the Odd One (-1 unknown)
        bool bodyTags = true;  // Nametags on Bodies (sent apart from PD_MATCH)
        std::string settings;  // the Lobby Settings, as PD_MATCH text
    };

    // <kit>\Rulesets (pdlaunch makes it and lets the game write there).
    std::wstring Dir();
    // The saved rulesets, by name. Unreadable files are left out.
    std::vector<Ruleset> List();
    // Saves a new ruleset (a name already used gets " 2", " 3", ...). Returns "" when saved, else a short reason.
    std::string Save(const std::string& name, int gameType, int rule, bool bodyTags, const std::string& settings, std::string& savedAs);
    bool Delete(const Ruleset& ruleset);
    // "Ruleset N": the first N no saved ruleset uses.
    std::string SuggestedName();
    // Keeps what a menu row can show: printable ASCII without % (the game's text formatting), at most 32 characters.
    std::string CleanName(const std::string& name);
    // "Battle Royale", "Tag Team", "One-on-One"; and the short "BR", "Tag", "1v1" ("?" when unknown).
    const char* TypeName(int gameType);
    const char* TypeShort(int gameType);
    // "Standard Battle" ... "Annihilate the Odd One"; and short forms ("Standard" ... "Odd One").
    const char* RuleName(int rule);
    const char* RuleShort(int rule);
    // Capture the Capsule (the user, 2026-12-08): a Tag Team lobby with rule 10 (KO Battle), a pair Tag Team can't
    // otherwise have. It has no rules of its own.
    inline bool Capsule(int gameType, int rule) { return gameType == 1 && rule == 10; }
    // "Tag Team - Ante", or "Capture the Capsule"; short: "Tag Ante", or "Capsule".
    std::string MatchName(int gameType, int rule);
    std::string MatchShort(int gameType, int rule);
}
