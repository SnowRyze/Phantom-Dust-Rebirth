#pragma once
// Scoreboard through EOS (scoreboard=on): global leaderboards shared by every player on the EOS deployment, the
// same four the original Xbox scoreboard had. Each EOS leaderboard id and the stat it ranks are named as the game
// names them:
//   CurrentMPRanking  the multiplayer rating (stat aggregation Latest); its rows also show TotalWin
//   BattleRoyaleWin, TagTeamWin, OneOnOneWin   wins per mode (aggregation Sum)
//   (Total Wins, the Rating board's column, is those three added up)
//   PlayerName0-8     the player's display_name, packed 31 bits per stat (aggregation Latest; EOS keeps no names
//                     for device-id accounts)
// The rating comes from the game's Hero_MP_Ranking event (and once per session from the save); a win event adds 1
// to its mode and to TotalWin. All of it is set up in the EOS Developer Portal (HANDOFF, "Scoreboard").
// Plain C++ for the XSAPI stand-in.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pdnet::scores
{
    // Lobby Custom Settings: sends this PC's PD_MATCH member attribute to the game lobby it is in
    // now (xsapi/mpsd.cpp), on a worker thread. Nothing when not in a lobby.
    void PublishMatchSettings();

    struct Record
    {
        uint32_t rank = 0;   // 1 = top
        int32_t score = 0;   // the leaderboard's stat
        std::string userId;  // EOS product user id
        std::string name;    // UTF-8 display name (the player's pdnet name)
        bool me = false;     // this PC's player
    };

    // Sends the rating to CurrentMPRanking (asynchronous; skipped while EOS is signed out or when unchanged).
    void SubmitRating(int rating);

    // A multiplayer win: `mode` is BattleRoyaleWin, TagTeamWin or OneOnOneWin. Adds 1 to it.
    void AddWin(const std::string& mode);

    // A finished online match: the player shows on the scoreboard from now on - rating, name, and 0 added to that
    // mode's win stat (so they appear on its board too). `mode` may be empty.
    void MatchPlayed(const std::string& mode, int rating);

    // A leaderboard's ranks (EOS keeps the top 1000), refreshed at most every 20 s. Waits on the calling thread
    // (up to ~12 s). Empty if EOS is signed out or the leaderboard is missing.
    std::vector<Record> Ranks(const std::string& leaderboard);

    // The Tournament board (src/tournament.h): five Sum stats per player, ranked by the leaderboard on TournamentWins.
    // EOS Developer Portal: stats TournamentWins, TournamentLosses, TournamentDraws, TournamentKills, TournamentRevives
    // (all Sum) and a leaderboard TournamentWins on the stat TournamentWins (Sum, descending).
    struct TournamentStats { int wins = 0, losses = 0, draws = 0, kills = 0, revives = 0; };
    // A finished Tournament match of this PC's player: adds it to their five stats (asynchronous).
    void AddTournamentResult(const TournamentStats& match);
    // The Discord message with this player's tournament usage data (usage.h), for the admin tool: EOS stats Ghost10-12
    // (22 bits each, low first) and Ghost13 = kUsageMark (tells it from an old ghost's data). Asynchronous.
    constexpr int kUsageMark = 0x2d15c0d;
    void SendUsageMessage(uint64_t message);
    struct TournamentRow
    {
        uint32_t rank = 0; // 1 = top; players with the same wins, losses, draws and kills share a rank
        std::string userId, name;
        bool me = false;
        TournamentStats stats;
    };
    // Everyone with a tournament result (players with all five at 0, e.g. after the admin tool removed the board, are
    // left out), by wins, then fewer losses, more draws, more kills. Waits like Ranks.
    std::vector<TournamentRow> TournamentRows();
    // The scoreboard page the game asked for last is the Tournament board (set by the Leaderboard stand-in, with its
    // rows): the scoreboard's texts then show its five columns (gamepatches.cpp, TournamentBoardText).
    void SetTournamentShown(bool shown, std::vector<TournamentRow> rows = {});
    bool TournamentShown();
    // That board's row with this rank and name (UTF-8, as drawn); false if none.
    bool ShownTournamentRow(uint32_t rank, const char* name, TournamentRow& row);

    // The game session this PC is in: 1 = Rated, 0 = Unrated, 2 = Tournament (its Rating option: search handle
    // ratinglimit), -1 = no session with that setting found. Implemented in xsapi/mpsd.cpp.
    int RatedMatch();

    // The Rated setting of the sessions the last search returned, in the order the game lists them (1 / 0 / -1).
    // Implemented in xsapi/mpsd.cpp; set by the search (Multiplayer.MultiplayerService.cpp).
    void SetSearchResultsRated(std::vector<int> rated);
    int SearchResultRated(size_t index);

    // Players' names (UTF-8) by EOS user id, from the PlayerName0-8 stats (each player's display_name, sent once per
    // session when the scoreboard opens; aggregation Latest).
    std::map<std::string, std::string> DisplayNames(const std::vector<std::string>& userIds);

    // Each player's total of a Sum stat (for extra columns such as TotalWin); missing players are left out.
    std::map<std::string, int32_t> UserScores(const std::string& stat, const std::vector<std::string>& userIds);
}
