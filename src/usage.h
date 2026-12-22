#pragma once
// Tournament usage data (2026-12-21, the user): which skills, schools and movement type players bring to and use in
// Tournament matches (src/tournament.h), for the organisers. Nothing of it is shown in game; the leaderboard admin tool
// (outside this repository) exports it as CSV files.
//
// Each PC records its own player's match: LocalState\pdnet\tournament-usage.csv, a row per skill (kHeader in usage.cpp).
// After each match the whole file goes to log_webhook's Discord channel as the attachment of one message per player,
// edited from then on. The message's id is in the player's EOS stats Ghost10-13 (Latest; free since ghost battles were
// removed; scores::SendUsageMessage), which is how the admin tool finds it: EOS keeps only a stat's newest value, so the
// history itself can't live there.
#include <string>
#include <vector>

namespace pdnet::usage
{
    struct Skill
    {
        int id = 0;
        std::string name, school; // UTF-8; school "" = none
        int inArsenal = 0, used = 0;
    };
    struct Match
    {
        std::string mode, movement, character;
        std::vector<Skill> skills;
    };
    // Adds the match to the file and sends it, on a worker thread.
    void Record(Match match);
}
