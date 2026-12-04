#pragma once
// Map mods in the multiplayer map picker (Conceptual; docs\CONCEPTUAL.md "New map slots"). Since 2026-12-04 nothing of a
// map is written at start-up: pdlaunch writes LocalState\pdnet\map-slots.txt (every map mod that's on: preview strip,
// mod id, where its .alr / .dat are: the mod's zip and the entries, or unpacked files for archives pdnet can't read) and
// map-previews.bin (the previews on one DXT1 sheet, at most 512 wide, which pdnet adds to its MNet.alr copy). pdnet
// lists every map in the picker and, for the one picked (the host's, online: lobby attribute PD_MAP), reads its files out
// of the archive at the match load into stage entry 30, the one custom stage. Files earlier versions wrote into PDPL's
// mods folder (stage list, Map\stNN.alr / .dat) are removed.
#include <string>
#include <vector>

namespace mapslots
{
    using LogFn = void (*)(const wchar_t* fmt, ...);

    struct MapMod
    {
        std::string id, name;         // the mod's id and display name
        std::string archive;          // the mod's .zip (UTF-8 path) the map is read from when picked; empty: alr / dat are files
        std::string alr, dat;         // the .alr / .dat entry names in the archive, or (no archive) the files' UTF-8 paths
        std::string preview;          // preview image bytes (PNG or anything WIC reads), may be empty
    };

    // Writes (or removes, with no maps) the generated files. Slots are handed out by mod id (the same on every PC with the same maps). gameDir: the game folder (holds Assets\Data); pdplDir:
    // RoamingState\mods; pdnetDir: LocalState\pdnet. Maps beyond the 27 slots are left out (logged).
    // previews: every mod's preview image for the Mods list (id + preview only), put on the same sheet after the maps'
    // strips; LocalState\pdnet\mod-previews.txt lists "preview <strip> <mod id>".
    void Generate(const std::wstring& gameDir, const std::wstring& pdplDir, const std::wstring& pdnetDir,
                  const std::vector<MapMod>& maps, const std::vector<MapMod>& previews, LogFn log);
}
