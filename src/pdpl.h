#pragma once
// PDPL (Phantom Dust Plugin Loader, Torphedo's pd_loader_core.dll) in the game: pdlaunch injects it after pdnet, while
// the game is still suspended (mod loader step 1, Conceptual branch; see docs\MOD_LOADER_CODE.md).

namespace pdnet::pdpl
{
    // pdlaunch runs this in the game (export PdBeforePdpl) right before it loads pd_loader_core.dll. PDPL opens a console
    // window with AllocConsole and then reads commands from it forever. pdnet gets in first: it makes a console itself and
    // hides it (so PDPL's AllocConsole fails and no window shows), makes that console PDPL's standard output and error
    // (read back into LocalState\pdnet\pdpl.log every 100 ms; a C runtime writes to a console at once, while a pipe is
    // buffered in 4 KB blocks), and points standard input at an empty pipe (PDPL's command loop waits there instead of
    // spinning). Without a console (Microsoft Store copies) its output is a pipe. PDPL's C runtime takes these handles
    // when the DLL loads.
    void BeforeLoad();

    // From pdnet's set-up (injected mode): logs whether PDPL is in the game, and after 1 and 5 minutes how much CPU time
    // its threads have used (a busy loop would show as tens of seconds).
    void Report();

    // Safe mode: BeforeLoad writes LocalState\pdnet\mods-boot.txt and this deletes it once the title screen is passed. If
    // the game dies before that (a broken mod?), pdlaunch finds the file at the next start and leaves PDPL out once.
    void TitleReached();

    // Live mod loading: PDPL's archives swapped while the game runs, through the functions its DLL exports since the
    // build of 2026-11-23 (PhysicsFS's and its open_mutex, which its CreateFile2 hook holds for each file the game opens;
    // it's held here too, so no file is being looked up meanwhile). LiveReady: all of them are there.
    bool LiveReady();
    // Why mods can't change while the game runs (for messages): safe mode, PDPL not loaded, or an old PDPL.
    std::string NotLiveWhy();
    // Takes every archive (what's mounted between PDPL's mods folder and the game folder) out. Loose files and the game's
    // own stay. False (with the reason) if some couldn't be: those taken out are put back by MountArchives.
    bool UnmountArchives(std::string& why);
    // Mounts the .zip / .7z files now in PDPL's mods folder, in name order, as PDPL does at start. Returns how many.
    int MountArchives();
}
