#pragma once
// Tournament board (2026-12-20, the user): a scoreboard of its own that counts only Tournament matches (the lobby's
// Rating option: Unrated / Rated / Tournament), apart from the Rated board. It tracks each player's Wins, Losses, Draws,
// Kills and Revives (EOS Sum stats, see scores.h).
//
// A tournament is "on" while tournament.txt exists on the repository's mod-catalog branch (next to the mod catalog,
// mods.txt). Only the leaderboard admin tool writes it (outside this repository, with the GitHub token the Mod Admin
// uses): starting a tournament writes it, removing the board deletes it and zeroes every player's tournament stats.
// While it is off the Rating option has no Tournament value and the Scoreboard has no Tournament item.
// The file: "name=<tournament name>" (other lines and ; comments are ignored).
#include <string>

namespace pdnet::tournament
{
    // Reads the file now (on a worker thread) and again every 2 minutes. raw.githubusercontent.com may serve a copy up
    // to 5 minutes old, so a change from the admin tool reaches games within about 7 minutes.
    void Start();

    bool Active();
    std::string Name(); // the file's name= (may be empty); "" while off
}
