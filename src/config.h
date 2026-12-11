#pragma once
#include <string>
#include <cstdint>
#include <vector>

namespace pdnet
{
    // Fixed (not read from pdnet.ini, 2026-10-24): networking (EOS P2P, no Xbox Live, ports, relay), test_peer, eos_test,
    // and the features lobby_arsenal_editor, lobby_gamertag_option, shop_max_out, rated_lobbies (each lobby picks Rated /
    // Unrated in the game), scoreboard, the megaphone voice icon and remember_volume (pdlaunch).
    struct Config
    {
        bool teredo = false;                // network_mode=teredo: leave Xbox networking (Teredo/SDA) to Windows
        bool p2p = true;                    // match traffic through EOS P2P (NAT traversal + relays, see p2p.h)
        std::wstring p2pRelay = L"allow";   // p2p_relay=allow|force|off: EOS relay use (force = always relay, for testing)
        std::wstring advertiseIp = L"auto"; // address peers use to reach this PC, or "auto" (primary IPv4)
        uint16_t gamePort = 43210;          // must match networkmanifest.xml (PeerSocketUDP)
        uint16_t controlPort = 43211;       // pdnet control channel (connect handshake, pings)
        uint32_t qosProbes = 5;
        bool testPeer = false;              // test_peer=on: in-process fake second player (debug, see testpeer.h)
        int menuDebug = 0;                  // menu_debug=on: log the lobby's (44) script commands; menu_debug=<menu number>: that menu's (debug, see gamepatches.cpp)
        bool lobbyArsenalEditor = true;     // lobby_arsenal_editor=on: the lobby's invite button opens the Arsenal editor (see gamepatches.h)
        bool ratedLobbies = true;           // rated_lobbies=on: the lobby's Rating option is Unrated / Rated; only Rated matches change ratings (see gamepatches.cpp)
        bool scoreboard = true;             // scoreboard=on: the Scoreboard shows global EOS leaderboards (rating, wins per mode) (see scores.h)
        bool shopMaxOut = true;             // shop_max_out=on: the shop's Online Store item gives max credits and skills (see gamepatches.cpp)
        bool lobbyGamertagOption = true;    // lobby_gamertag_option=on: the lobby's Gamertag option works even when alone (see gamepatches.cpp)
        bool voiceChat = true;              // voice_chat=on: lobbies get an EOS voice room; the lobby's Mic option mutes only your mic (see lobbies.h)
        bool voiceListen = true;            // voice_listen=on: hear the other players in the voice room (voice_mode=mic only)
        bool voiceClassic = false;          // voice_mode=classic: the game's Voice Chat option switches talking AND hearing (original game);
                                            // voice_mode=mic (default): it is labelled Mic and switches only this PC's microphone
        std::string voiceTalkMark = "\xE2\x99\xAA"; // voice_talk_mark=: blinks after a talking player's name in the lobby (UTF-8 text, or #N = the game's inline icon N); default a music note
        bool p2pDebug = false;              // p2p_debug=on: log every pdnet control message sent and received over EOS P2P (debug, see p2p.cpp)
        bool p2pGameReliable = true;        // p2p_game_reliable=on|off: game packets sent reliable-unordered, so a brief EOS interruption pauses the match instead of freezing it (see p2p.cpp)
        bool voiceDebug = false;           // voice_debug=on: EOS voice logs at Info, the input devices EOS sees, and the mic level every 3 s (debug)
        int voiceTalkIcon = 36;             // voice_talk_icon=N: MNET sprite N after the name of each player whose mic is on (36 = the original game's megaphone); -1 = voice_talk_mark text after a talking player's name instead
        int voiceTalkIconX = 6;             // voice_talk_icon_x=: gap in pixels between the end of the name and the megaphone
        bool iconGallery = false;         // icon_gallery=on: the main menu's hint line shows the game's 37 inline icons (debug, see gamepatches.cpp)
        bool previewUnstick = true;       // preview_unstick=off: pdnet doesn't run the town's update itself when the game stops calling it (testing)
        int previewArea = 0;              // preview_area=1-8: the town area (st09_0N) loaded under the online skill preview (testing; 0: the game's default, 7)
        bool debugMenu = false;           // debug_menu=on (developer copies): Split Screen opens the game's debug menu (menu 2), see gamepatches.cpp
        bool nametagsOnBodies = true;    // nametags_on_bodies=on: keep nametags over dead players (game code patch, see gamepatches.h)
        uint32_t deadNametagColor = 0xFFFFE600; // dead_nametag_color=RRGGBB: colour of a dead player's nametag (default yellow; Tag Team only)
        uint32_t allyNametagColor = 0xFF4FB4FF; // ally_nametag_color=RRGGBB: a teammate's nametag in Tag Team (default blue)
        uint32_t enemyNametagColor = 0xFFFF5A5A; // enemy_nametag_color=RRGGBB: an opponent's nametag, every game type (default red)
        int nametagDebug = 0;               // nametag_debug=on (1): log the nametag-related fields of each player when they change; deep (2): also rare changes in player 1's game structures (debug, see gamepatches.cpp)
        int nameTrace = 0;                  // name_trace=draw|on (2): log game text draws of other players' names; memory (1): log reads of name copies (debug, see xsapi/nametrace.h)
        bool eosTest = false;               // eos_test=on: one-shot Epic Online Services feasibility check (see eostest.h)
        bool eos = true;                    // stay signed in to Epic Online Services (see eos.h)
        bool xboxOff = true;                // pdnet answers every Xbox Live (XSAPI) class itself (see xsapi/)
        std::wstring displayName = L"Player"; // display_name=: name shown to other players (max 16 characters; longer can crash the game)
        std::wstring discordWebhook;        // discord_webhook=<URL>: announce lobbies this PC hosts in a Discord channel (see discord.h)
        bool discordLobbyMessages = true;   // discord_lobby_messages=on|off: "opened" / "closed" messages
        bool discordPlayerMessages = true;  // discord_player_messages=on|off: "<name> joined / left" (and "full") messages
        std::wstring logWebhook;            // log_webhook=<URL>: where Options > Send Log uploads this PC's logs (see discord.h)
        bool partnerClassic = false;        // partner_aim=classic: RB / the key switches the game's Lock Onto Partner option; modern (default): it locks onto the partner
        uint32_t partnerLockKey = 0x09;     // partner_lock_key=Tab: keyboard key (Windows virtual-key code) that locks onto the Tag Team partner; none = 0 (controllers: RB)
        bool conceptualUpdatesOff = false; // conceptual_updates=off: this Conceptual kit doesn't update itself (Conceptual branch only)
        bool lobbyModsAuto = true;         // lobby_mods=auto|off: joining a lobby with other mods sets them up for the next game start (off: the join just fails) (Conceptual, see mods.h)
        std::wstring updateChannel;        // update_channel=stable|experimental|off: which builds pdlaunch updates to (empty: the kit's own kind; Options > Updates)
        std::wstring discordInvite;        // discord_invite=<URL>: the community Discord the main menu's Community button opens (see gamesave.cpp)
        // Lobby Custom Settings: what this PC sets for everyone when it hosts a lobby.
        int matchHealth = 20;               // match_health=5..60: starting health (the HUD draws at most 60)
        int matchAura = 0;                  // match_aura=0..99: starting Aura
        bool matchNametags = true;          // match_nametags=on|off: players' nametags shown in the match
        bool matchLockOn = true;            // match_lockon=on|off: players can lock onto a target
        bool matchCapsuleIdleTimer = false; // match_capsule_idle_timer=on|off: the same in Capture the Capsule lobbies (default off)
        bool matchIdleTimer = true;         // match_idle_timer=on|off: the game's inactivity timer (match clock to 30 s)
        int matchStat[4] = {};              // match_stat_damage=-9..9, match_stat_speed / _homing / _aura=-90..90: base stats
        // Annihilate the Odd One lobbies: the Odd One's (match_odd_host_*) and the Others' (match_odd_others_*) health,
        // aura, refill, stat_damage, stat_speed, stat_homing, stat_aura.
        int matchOddHealth[2] = { 40, 10 }, matchOddAura[2] = {}, matchOddRefill[2] = { 10, 10 }, matchOddStat[2][4] = {};
        int matchEnvCount = 0;              // match_env_count=: Special Environment: how many a match uses (0 all)
        int matchEnvSeconds = 30;           // match_env_time=: Special Environment: seconds per environment
        int matchCaptures = 3;              // match_captures=1-9: Capture the Capsule: captures that win the match
        uint32_t matchEnvOff = 0;           // match_env_off=hex: Special Environment pool entries left out (bit N = entry N)
        int matchDebris = -1;               // match_debris=: debris damage: -1 base, -2 none (no hit), 0 none (knockdown), 1..10 every piece
        int matchRefill = 10;               // match_refill=5..20: Aura refill multiplier x10 (10 = x1, on top of the case's rate)
        int splashVolume = 40;              // splash_volume=: % of the remembered volume from the start-up logos until the main menu (pdlaunch; the Settings menu shows it)
        bool auraBeeps = true;              // aura_beeps=on|off: the aura particles' beeping (Options > Sound shows it)
        bool previewSound = true;           // preview_sound=on|off: the skill preview's sounds online (Options > Sound shows it)
        bool moreControllers = true;        // more_controllers=on|off: PlayStation, Nintendo and other controllers, read by pdlaunch with SDL3 (see gamepads.cpp)
        std::string variantTest;            // variant_test=c,colour,dodge,set: play your Test Arsenal character as that Advanced-list variant (testing, see variants.h)
        bool charselPortraits = true;       // charsel_portraits=on|off: the monsters' portraits on the character select, and its Advanced list (Y) (kit\pdnet\charsel-portraits.bin, see gamepatches.cpp)
        bool soundLog = false;              // sound_log=on: log each game sound (bank, cue, caller) the first time it plays (debug, see gamepatches.cpp)
    };

    // Loaded once: pdnet.ini next to the DLL, else LocalState\pdnet.ini (written with defaults if missing).
    const Config& GetConfig();

    // The same settings, for the in-game Settings menu (gamepatches.cpp): change fields, then SaveSettings writes
    // key=value lines to LocalState\pdnet\settings.ini (read after pdnet.ini, so they win; the game can't write the kit
    // folder). pdlaunch reads splash_volume from there too.
    Config& EditableConfig();
    void SaveSettings(const std::vector<std::pair<std::string, std::string>>& values);
    void SaveSetting(const std::string& key, const std::string& value);
}
