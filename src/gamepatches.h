#pragma once
#include <map>
#include <string>
#include <vector>
// Small in-memory changes to the game's own code (PDUWP.exe), applied once at startup. Each one checks that the bytes
// it replaces are exactly the expected ones first, so a different game version is left alone. No files are changed.
namespace pdnet::gamepatches
{
    void Apply();

    // A Capture the Capsule message from another player (p2p::SendCapsule); any thread.
    void CapsulePacket(const uint8_t* data, size_t size);
    // Capture the Capsule on the battle screen: the score (this team's, the other's, captures to win), what to do, and
    // this team's capsule ("" = nothing to say). False outside its battles.
    bool CapsuleHud(int (&score)[3], char (&todo)[96], char (&own)[96]);

    // Sends a call in the game's code at `site` (a 5-byte call or jump to `target`, both Ghidra addresses) to `hook` instead.
    // False, with nothing changed, if the code there isn't that call.
    bool HookCall(uint64_t site, uint64_t target, void* hook);

    // "Rebirth" on the title screen: the game's file opens are hooked (CreateFile2). The title picture loads
    // seconds before Apply runs, so pdlaunch's watcher calls this until it returns true.
    bool HookFileOpens();
    // The game's frame limiter (30 per second, FUN at 0x140015e3b): a log line a minute of how even the frames were.
    // False until the game's imports are filled in; call it again.
    bool HookFramePacing();
    // The B button for the start-up logos, movies and hung match loads: installed as soon as pdnet is in the game, as the logos
    // are over before Apply runs.
    void InstallEarlyHooks();

    // Nametags on dead bodies can be switched at any time: in a lobby the game host's setting applies to everyone
    // (xsapi/mpsd.cpp reads it from the host's lobby member attributes), otherwise this PC's nametags_on_bodies.
    void SetNametagsOnBodies(bool on, const wchar_t* why);
    void UseOwnSettings();

    // Lobby Custom Settings (the lobby Options menu's Gamertag row): starting health, starting Aura
    // and an Aura refill multiplier (x10) that the lobby host sets for everyone. xsapi/mpsd.cpp publishes this PC's as
    // the member attribute PD_MATCH ("health,aura,refill") and hands every PC the host's (SetHostMatchSettings; `mine`:
    // this PC hosts, or there is no host value). Any value off its default makes the match Unrated.
    struct MatchSettings
    {
        int health = 20, aura = 0, refill = 10;
        int debris = -1; // debris damage: -1 base (by piece size), -2 none (no hit), 0 none (knockdown), 1..10 every piece
        bool nametags = true, lockOn = true;
        bool idleTimer = true; // the game's inactivity timer: after a while without action the match clock drops to 30 s
        // Base stats: added to every player's own in the match, unseen (the HUD shows only skills' changes). In the game's
        // attribute order: damage, speed %, homing %, Aura recovery %.
        int stat[4] = { 0, 0, 0, 0 };
        // Special Environment lobbies: the environments left out of the game's pool (bit N = entry N of gsdata's list at
        // +0x33114, as the Lobby Settings' Environments page shows them). Not part of Custom(): that rule is never rated.
        uint32_t envOff = 0;
        int envCount = 0, envSeconds = 30; // how many of them a match uses (0 all), seconds each (the game's own 30)
        int captures = 3; // Capture the Capsule: captures that win the match (1-9); not part of Custom(), as envOff
        bool capsuleIdleTimer = false; // Capture the Capsule's own Inactivity Timer (the user, 2026-12-11: off by default there)
        // Annihilate the Odd One lobbies (rule 11): the per-player settings (starting health, starting Aura, Aura refill,
        // base stats) are set apart for the Odd One (the host, match slot 0) and the Others; the rest stay shared. The
        // defaults are the rule's own: the Odd One starts with 40 health, the Others with 10 (FUN_14024e790).
        struct Group { int health, aura, refill; int stat[4]; };
        Group odd[2] = { { 40, 0, 10, { 0, 0, 0, 0 } }, { 10, 0, 10, { 0, 0, 0, 0 } } };
        bool oddOne = false; // the lobby's rule is Annihilate the Odd One (MatchSettingsInUse sets it)
        // The per-player settings a match slot gets.
        Group For(int slot) const
        {
            if (oddOne) return odd[slot == 0 ? 0 : 1];
            return { health, aura, refill, { stat[0], stat[1], stat[2], stat[3] } };
        }
        bool OddChanged() const
        {
            for (int k = 0; k < 2; ++k)
                if (odd[k].health != (k ? 10 : 40) || odd[k].aura || odd[k].refill != 10 || odd[k].stat[0] || odd[k].stat[1] || odd[k].stat[2] || odd[k].stat[3])
                    return true;
            return false;
        }
        bool Custom() const
        {
            if (debris != -1 || !nametags || !lockOn || !idleTimer) return true;
            if (oddOne) return OddChanged();
            return health != 20 || aura != 0 || refill != 10 || stat[0] || stat[1] || stat[2] || stat[3];
        }
    };
    std::string MatchSettingsAttribute(); // this PC's own, as PD_MATCH
    void SetHostMatchSettings(const std::string& attribute, bool mine);
    MatchSettings MatchSettingsInUse();
    // Lobby Settings as text (the PD_MATCH attribute's form, also kept in saved rulesets) and back; fields the text
    // lacks keep their defaults.
    std::string FormatMatchSettings(const MatchSettings& m);
    MatchSettings ParseMatchSettings(const std::string& attribute);
    // This PC's own Lobby Settings become `m` (and Nametags on Bodies `bodyTags`), saved in pdnet.ini.
    void UseMatchSettings(const MatchSettings& m, bool bodyTags);
    // A battle has started (labtests' camera hook): the Aura refill multiplier goes on every player's rate.
    void MatchStarted();
    // Custom Settings' Nametags Off, in an online match: labtests' HUD hook draws no nametags then.
    bool NametagsHidden();
    // A new lobby that this PC hosts: its Lobby Settings back to the defaults (nametags on, nametags on bodies on,
    // lock-on on, health 20, Aura 0, refill x1.0, debris Base), saved.
    void ResetLobbySettings();

    // The lobby's invite button (no Xbox Live invites any more) opens the Arsenal editor; leaving it returns to the
    // lobby. Returns false when not in the lobby menu (or the menu hooks aren't installed).
    bool OpenLobbyArsenalEditor();

    // The game's own "Voice Chat" setting (lobby Options, settings flag 15; pdnet labels it "Mic"): false = off.
    // With voice_chat=on it switches only this PC's microphone in the EOS voice room.
    bool GameMicOn();

    // Quick Join: bit N set = this player could play a lobby with game rule N (0-11), i.e. the rule needs no arsenal
    // (Quick) or one of the player's multiplayer arsenals is legal for it - the same test the lobby makes before it
    // sends a player out with "no arsenals for this session". All bits set if the save can't be read.
    uint32_t JoinableRules();

    // Tag Team voice channels: true while a Tag Team match is being played (not in its lobby). Then `teamOf` maps
    // each player's name (as shown in the lobby) to their team, and `myTeam` is this PC's team.
    bool TagTeamMatch(std::map<std::string, int>& teamOf, int& myTeam);
    // True while this PC's player has Mind Reading ("listen in on target team's conversation"): the team channels
    // then let the other team be heard too, as the game's own voice rule did.
    bool MindReading();
    // True from Lab > Test Arsenal until back in the menus: its wins don't count for the scoreboard.
    bool TestBattle();
    // A join was refused because the lobby's mods aren't this start's (they're set up for the next): for the next 30 s
    // the game's "Could not find a session." says "This lobby uses mods. Restart the game ..." instead.
    void ModLobbyRefused();
    // Live mod loading: whether the mods may change now (not in a match or its loading, a lobby, or the pickers before
    // one), and that they have (map slots, stage entries and previews are read again on the game's thread).
    bool CanSwapMods();
    void ModsSwapped();
    // The lobby browser (search options, menu 38, or its list, menu 43) is on screen.
    bool LobbyBrowserOpen();
    // Theatre films: slot's Advanced pick (the PD_VARIANT text, "1|slot|character|colour|dodge|set") while that slot plays
    // a variant, into `out`; false (and "") for a normal pick.
    bool FilmVariant(int slot, char* out, size_t size);
    // Custom maps (all in stage entry 30, read when picked): the mod id of the map entry 30 is now (a film's snapshot), and
    // a map mod's .dat bytes (older films without the mod id: their capsule spots are matched against each map's).
    std::string ActiveMapId();
    std::string ActiveMapName();
    // A game lobby update (xsapi/mpsd.cpp): its PD_MAP / PD_MAPNAME, the custom map the host picked. Its name goes on the
    // lobby screen and its files are made ready in the background, so the match load doesn't wait for them.
    void LobbyMap(const std::string& id, const std::string& name);
    std::vector<std::string> MapModIds();
    bool MapDatBytes(const std::string& id, std::string& out);

    // The multiplayer rating as kept in the save (progress.dat; 0x1405b1370), or -1 before the save is loaded.
    int SavedRating();

    // The game reported a win in the current match (its win event): its rating result is at least +1.
    void NoteMatchWin();

    // The lobby this player is in closed, removed them, or lost its game host (xsapi/mpsd.cpp). If they are in the
    // Arsenal editor opened from the lobby, leaving it takes them out the way the lobby would, not back into it.
    void LobbyEnded();

    // Advanced list variants online: this PC's lobby member attribute PD_VARIANT (empty: a normal pick), and every
    // update of a game lobby's members (EOS user id, PD_NAME, PD_VARIANT) / leaving it. xsapi/mpsd.cpp calls these.
    struct LobbyVariant { std::string userId, name, value; };
    std::string VariantAttribute();
    void LobbyVariants(const std::string& lobbyId, const std::vector<LobbyVariant>& members);
    void LobbyVariantsLeft(const std::string& lobbyId);

    // xsapi's title storage had no copy of gsdata_<lang>.dat to give the game (TitleStorage.TitleStorageService.cpp), so
    // no stored online copy will come over the file's skill data: mods' skill data goes on without waiting for it.
    void SkillDataNotStored();

    // True while the save's multiplayer profile is the active one (online play; the story uses the other).
    bool MultiplayerProfile();
}
