#!/usr/bin/env bash
# Sets up pdnet for Phantom Dust on Linux, with wine-uwp (https://github.com/designgears/wine-uwp). The Linux
# counterpart of Setup.bat: run it from the kit's pdnet folder.
#
#   ./setup-linux.sh                  install Phantom Dust if needed, then set up pdnet (asks for your player name)
#   ./setup-linux.sh --name NAME      same, without asking
#   ./setup-linux.sh --iso FILE       use this Windows 11 ISO if wine-uwp isn't set up yet
#   ./setup-linux.sh --update         update this kit to the newest pdnet build now (the game also does it at start)
#   ./setup-linux.sh --remove         stop using pdnet (your pdnet saves are kept)
#   ./setup-linux.sh --logs           collect the logs on your Desktop, to send after a test (collect-logs-linux.sh)
#
# wine-uwp is looked for in $WINE_UWP (the wine-uwp script), on PATH, in ~/.local/opt/wine-uwp and ~/wine-uwp; if
# none can load pdnet, it offers to download the prebuilt one (github.com/designgears/wine-uwp releases).
# The game's files are not changed: wine-uwp starts the kit's pdlaunch.exe in the game's place (local.env in the
# game's folder), and pdlaunch starts the game, loads pdnet and the mod loader (PDPL) and keeps the mods in sync, as on
# Windows. Kits whose pdlaunch can't do that have wine-uwp load only pdnet.dll (WINE_UWP_INJECT): no mods. pdnet and
# its files are copied next to the game. The mod sync reads .zip / .7z mods with 7-Zip for Windows, which Wine lacks:
# setup puts it into the Wine prefix (official 7-Zip release, sha256 checked).
# Like pdlaunch.exe, a launcher (~/.local/bin/phantom-dust-rebirth, menu entry "Phantom Dust Rebirth") calls this
# script with --auto-update and then starts the game. A wine-uwp that runs the game folder's before-start.sh at
# each start does that update itself, so the launcher leaves it to wine-uwp. The update's and the launcher's steps go
# to pdlaunch.log in this folder, as on Windows. Right-click the menu entry for PD Helper, its folder and Collect logs.
set -euo pipefail

kit=$(cd "$(dirname "$0")" && pwd)
store_id=9PCDNBHR11MR
family=Microsoft.MSEsper_8wekyb3d8bbwe
inject="export WINE_UWP_INJECT='pdnet.dll!PdInjectedInit'"
# 7-Zip for Windows (github.com/ip7z/7zip, the official releases): pdlaunch's mod sync reads mod archives with it
sevenzip_url=https://github.com/ip7z/7zip/releases/download/26.06/7z2606-x64.exe
sevenzip_sha256=9b697f65ecc2d9b0152f5ee96d72dde522a7827690349d9307935dacf40f42ec

say()  { printf '%s\n' "$*"; }
fail() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }
ask()  { local a=""; read -r -p "$1 " a || true; printf "%s" "$a"; }

action=setup name="" iso="" auto=""
while [ $# -gt 0 ]; do
    case $1 in
        --name) name=${2:?--name needs a value}; shift ;;
        --iso) iso=${2:?--iso needs a file}; shift ;;
        --remove) action=remove ;;
        --logs) action=logs ;;
        --update) action=update ;;
        --auto-update) action=update auto=1 ;;   # at game start: nobody is there to answer
        -h|--help) sed -n '2,/^set -e/{/^set -e/d;s/^# \{0,1\}//;p}' "$0"; exit 0 ;;
        *) fail "unknown option $1 (see --help)" ;;
    esac
    shift
done
# Collect-Log.bat's counterpart is a script of its own
if [ $action = logs ]; then exec bash "$kit/collect-logs-linux.sh"; fi

# At game start nobody reads this script's output: its steps go to the kit's pdlaunch.log too, timestamped, as
# pdlaunch.exe logs its update on Windows (kept under 1 MB)
launch_log() { printf '%s %s\n' "$(date '+%F %T.%3N')" "$*" >> "$kit/pdlaunch.log" 2>/dev/null || true; }
if [ -n "$auto" ]; then
    if [ "$(stat -c %s "$kit/pdlaunch.log" 2>/dev/null || echo 0)" -gt 1000000 ]; then
        tail -n 5000 "$kit/pdlaunch.log" > "$kit/pdlaunch.log.new" && mv -f "$kit/pdlaunch.log.new" "$kit/pdlaunch.log" || true
    fi
    say()  { printf '%s\n' "$*"; launch_log "update: $*"; }
    fail() { printf '\nERROR: %s\n' "$*" >&2; launch_log "update: ERROR: $*"; exit 1; }
fi

# --- wine-uwp -------------------------------------------------------------------------------------------------------
# The first one found that can load pdnet (its wineuwp-launch knows WINE_UWP_INJECT); an older wine-uwp elsewhere
# is left alone. Every wine-uwp shares the same data folder (prefix, game), so nothing has to be reinstalled.
wup="" old=""
for c in "${WINE_UWP:-}" "$(command -v wine-uwp 2>/dev/null || true)" ~/.local/opt/wine-uwp/bin/wine-uwp ~/wine-uwp/bin/wine-uwp; do
    [ -n "$c" ] && [ -x "$c" ] || continue
    if grep -qa WINE_UWP_INJECT "$(dirname "$(readlink -f "$c")")/../lib/wine/x86_64-windows/wineuwp-launch.exe" 2>/dev/null; then
        wup=$c; break
    fi
    old=${old:-$c}
done
# None (or only an older one): offer the prebuilt runtime from designgears/wine-uwp's latest release, into ~/.local/opt.
wup_url=https://github.com/designgears/wine-uwp/releases/latest/download
wup_asset=wine-uwp-x86_64.tar.xz
dl_tmp=""
download_wine_uwp() {
    local dest=$HOME/.local/opt
    [ -z "$auto" ] || fail "no wine-uwp that can load pdnet was found."
    [ -f "$kit/pdnet.dll" ] && [ -f "$kit/eos.ini" ] ||
        fail "pdnet.dll or eos.ini is missing from $kit. Unzip the whole kit (eos.ini may come separately) and run this again."
    command -v curl >/dev/null || fail "curl is needed to download wine-uwp."
    if [ -z "${1:-}" ]; then
        if [ -n "$old" ]; then
            say "Your wine-uwp ($old) is too old to load pdnet. A newer one can be downloaded to $dest/wine-uwp"
            say "(about 80 MB; your game, prefix and sign-in are kept)."
        else
            say "wine-uwp (the Wine build that runs Phantom Dust) was not found. It can be downloaded to $dest/wine-uwp (about 80 MB)."
        fi
        case $(ask "Download it now? [Y/n]") in [nN]*) fail "set WINE_UWP=/path/to/bin/wine-uwp to use your own build." ;; esac
    fi
    dl_tmp=$(mktemp -d)
    trap 'rm -rf "$dl_tmp"' EXIT
    local tmp=$dl_tmp
    curl -fsL -o "$tmp/$wup_asset.sha256" "$wup_url/$wup_asset.sha256" ||
        fail "download failed (the wine-uwp release could not be reached; is the network up?)."
    say "Downloading ${wup_url%/latest/download}/latest"
    curl -fL --progress-bar -o "$tmp/$wup_asset" "$wup_url/$wup_asset" || fail "download failed ($wup_url/$wup_asset)."
    (cd "$tmp" && sha256sum -c --quiet "$wup_asset.sha256") || fail "the download is damaged (checksum mismatch); run this again."
    mkdir -p "$dest"
    if [ -e "$dest/wine-uwp" ]; then
        rm -rf "$dest/wine-uwp.old"
        mv "$dest/wine-uwp" "$dest/wine-uwp.old"
        say "(The previous $dest/wine-uwp is kept as $dest/wine-uwp.old.)"
    fi
    tar -xJf "$tmp/$wup_asset" -C "$dest" || fail "could not unpack $wup_asset."
    wup=$dest/wine-uwp/bin/wine-uwp
    if ! "$dest/wine-uwp/bin/wine" --version >/dev/null 2>&1; then
        fail "the downloaded wine-uwp doesn't start on this system. It needs glibc 2.38 or newer (Ubuntu 24.04, Debian 13, Fedora 39, Mint 22 or newer)."
    fi
    say "wine-uwp installed in $dest/wine-uwp."
}
[ -n "$wup" ] || [ $action = remove ] || download_wine_uwp
if [ -z "$wup" ]; then
    [ -n "$old" ] && fail "your wine-uwp ($old) is too old to load pdnet. Run this without --remove to update it, or set WINE_UWP=/path/to/bin/wine-uwp."
    fail "wine-uwp was not found. Run this without --remove to download it, or set WINE_UWP=/path/to/bin/wine-uwp."
fi
bindir=$(dirname "$(readlink -f "$wup")")
libdir="$bindir/../lib/wine/x86_64-windows"
data=${WINE_UWP_DATA:-${XDG_DATA_HOME:-$HOME/.local/share}/wine-uwp}
launcher=$HOME/.local/bin/phantom-dust-rebirth
menu_entry=${XDG_DATA_HOME:-$HOME/.local/share}/applications/phantom-dust-rebirth.desktop

# The installed Phantom Dust: the stage folder whose identity.env names the package.
find_game() {
    local f
    for f in "$data"/stage/*/identity.env; do
        case $f in *.new/*|*.old/*) continue ;; esac
        [ -f "$f" ] && grep -q 'Microsoft\.MSEsper' "$f" && { dirname "$f"; return; }
    done
    true
}
game=$(find_game)
running() { pgrep -x PDUWP.exe >/dev/null 2>&1; }
pdlog="$data/prefix/drive_c/users/$USER/AppData/Local/Packages/$family/LocalState/pdnet.log"
previous_name=""
[ -n "$game" ] && [ -f "$game/pdnet.ini" ] &&
    previous_name=$(sed -n 's/^\xEF\xBB\xBF//; s/^display_name=//p' "$game/pdnet.ini" | tr -d '\r' | head -1)
keep_name=$previous_name   # what --update passes on, "Player" included
[ "$previous_name" = Player ] && previous_name=""

# --- the launcher and its menu entry -------------------------------------------------------------------------------
# With a wine-uwp without the before-start.sh hook the launcher does the update, then starts the game (pdlaunch's job
# on Windows). Not inside a Flatpak: its paths are the sandbox's, and the Flatpak starts the game its own way.
in_flatpak=""
if [ -f /.flatpak-info ] || [ -n "${FLATPAK_ID:-}" ]; then
    in_flatpak=${FLATPAK_ID:-$(sed -n 's/^name=//p' /.flatpak-info 2>/dev/null | head -1)}
    in_flatpak=${in_flatpak:-flatpak}
fi
# Written to a new file and renamed: the launcher may be running this script while it is rewritten.
write_launcher() {
    local app; app=$(basename "$game")
    mkdir -p "$(dirname "$launcher")" 2>/dev/null && [ -w "$(dirname "$launcher")" ] || return 1
    {
        printf '#!/usr/bin/env bash\n'
        printf '# Phantom Dust Rebirth: update pdnet, then start the game, as pdlaunch.exe does on Windows\n'
        printf '# (written by setup-linux.sh; running it again rewrites this file; launcher-version 2)\n'
        printf '#   %s                     the game\n' "$(basename "$launcher")"
        printf '#   %s pdhelper [modloader]  PD Helper, or its Skill Editor\n' "$(basename "$launcher")"
        printf '#   %s pdhelper-folder       open PD Helper'"'"'s folder (arsenals, mods)\n' "$(basename "$launcher")"
        printf '#   %s logs                  collect the logs for the developers\n' "$(basename "$launcher")"
        [ -n "${WINE_UWP_DATA:-}" ] && printf 'export WINE_UWP_DATA=%q\n' "$WINE_UWP_DATA"
        printf 'wup=%q kit=%q app=%q log=%q\n' "$wup" "$kit" "$app" "$data/logs/$app-before-start.log"
        cat <<'EOF'
export WINE_UWP=$wup
# started from the menu, nobody sees a terminal: errors in a window
oops() {
    if [ -t 2 ]; then echo "$1" >&2
    elif command -v zenity >/dev/null; then LC_ALL=C.UTF-8 zenity --error --title="Phantom Dust Rebirth" --width=460 --text="$1"
    elif command -v kdialog >/dev/null; then kdialog --title "Phantom Dust Rebirth" --error "$1"
    else notify-send "Phantom Dust Rebirth" "$1" 2>/dev/null || echo "$1" >&2; fi
    exit 1
}
# a kit without the script, or with one from before the menu entries (a kit back on an older build)
tool() {
    [ -d "$kit" ] || oops "The Rebirth kit isn't in $kit any more. Run setup-linux.sh from where it is now."
    grep -qs -- "$2" "$kit/$1" || oops "This kit's $1 doesn't work from the menu yet. In a terminal: bash $kit/$3"
}
gui=--gui; [ -t 1 ] && gui=
case ${1:-} in
    pdhelper)        shift; tool pdhelper-linux.sh --gui-child pdhelper-linux.sh; exec bash "$kit/pdhelper-linux.sh" $gui "$@" ;;
    pdhelper-folder) tool pdhelper-linux.sh --open-folder pdhelper-linux.sh; exec bash "$kit/pdhelper-linux.sh" $gui --open-folder ;;
    logs)            tool collect-logs-linux.sh --gui "setup-linux.sh --logs"; exec bash "$kit/collect-logs-linux.sh" $gui ;;
esac
# the launcher's steps in the kit's pdlaunch.log, as pdlaunch.exe keeps them on Windows
note() { if [ -d "$kit" ]; then printf '%s %s\n' "$(date '+%F %T.%3N')" "$*" >> "$kit/pdlaunch.log" 2>/dev/null; fi; true; }
note "linux launcher: starting $app (wine-uwp $(cat "$(dirname "$(readlink -f "$wup")")/../share/wine-uwp/VERSION" 2>/dev/null || echo '?'), $wup)"
# a wine-uwp that runs before-start.sh at each start does the update itself
if ! grep -q before-start.sh "$(readlink -f "$wup")" 2>/dev/null; then
    if [ -f "$kit/setup-linux.sh" ]; then
        mkdir -p "$(dirname "$log")"
        # no input, output to its log; a failed update doesn't stop the game
        bash "$kit/setup-linux.sh" --auto-update < /dev/null > "$log" 2>&1 || echo "pdnet update failed: see $log" >&2
    else
        echo "The Rebirth kit isn't in $kit any more, so pdnet isn't updated. Run setup-linux.sh from where it is now." >&2
    fi
fi
"$wup" run "$app" "$@"
code=$?
note "game exited (code $code)"
exit $code
EOF
    } > "$launcher.new" && chmod 755 "$launcher.new" && mv -f "$launcher.new" "$launcher"
}
# menu entry (Exec quoting from the desktop entry spec); right-click actions for PD Helper, its folder and the logs
dq() { printf '"%s"' "$(printf '%s' "$1" | sed 's/[\\"`$]/\\&/g; s/%/%%/g')"; }
write_menu_entry() {
    local icon=""
    [ ! -e "$menu_entry" ] || grep -qs 'written by setup-linux.sh' "$menu_entry" || return 0
    mkdir -p "$(dirname "$menu_entry")" 2>/dev/null || return 1
    [ -f "$game/.wine-uwp-icon.png" ] && icon=$game/.wine-uwp-icon.png
    {
        printf '[Desktop Entry]\n# written by setup-linux.sh (Phantom Dust Rebirth)\n'
        printf 'Type=Application\nName=Phantom Dust Rebirth\nComment=Phantom Dust with Rebirth online play (wine-uwp)\n'
        printf 'Exec=%s\n' "$(dq "$launcher")"
        [ -n "$icon" ] && printf 'Icon=%s\n' "$icon"
        printf 'Terminal=false\nCategories=Game;\nStartupWMClass=pduwp.exe\n'
        printf 'Actions=pdhelper;pdhelper-folder;logs;\n'
        printf '\n[Desktop Action pdhelper]\nName=PD Helper\nExec=%s pdhelper\n' "$(dq "$launcher")"
        printf '\n[Desktop Action pdhelper-folder]\nName=PD Helper folder (arsenals, mods)\nExec=%s pdhelper-folder\n' "$(dq "$launcher")"
        printf '\n[Desktop Action logs]\nName=Collect logs (to send to the developers)\nExec=%s logs\n' "$(dq "$launcher")"
    } > "$menu_entry.new" && mv -f "$menu_entry.new" "$menu_entry" || return 1
    command -v update-desktop-database >/dev/null && update-desktop-database -q "$(dirname "$menu_entry")" 2>/dev/null || true
}

# Data files pdnet reads next to pdnet.dll (on Windows it runs from the kit folder; here it runs from the game's).
# charsel-portraits.bin: the Advanced character select's portraits and lobby banners (without it the grid shows the
# game's own monster pictures and the lobby shows the carrier monsters' banners).
copy_extras() {
    local f
    for f in charsel-portraits.bin; do
        if [ -f "$kit/$f" ]; then cp -f "$kit/$f" "$game/"; fi
    done
    use_pdlaunch
}

# Newer kits' pdlaunch.exe can start the game itself (Linux: Wine has no package debugger to start it with the game). It
# looks for PDLAUNCH_GAME, so that name (UTF-16 in the exe) is what tells.
pdlaunch_runs_game() {
    [ -f "$kit/pdlaunch.exe" ] && [ -f "$kit/pd_loader_core.dll" ] &&
        LC_ALL=C grep -qaP 'P\x00D\x00L\x00A\x00U\x00N\x00C\x00H\x00_\x00G\x00A\x00M\x00E\x00' "$kit/pdlaunch.exe"
}
# local.env without what this script wrote into it (older versions included)
clean_local_env() {
    [ -f "$game/local.env" ] || return 0
    sed -i '/WINE_UWP_INJECT/d; /^export UWP_EXE=.pdlaunch\.exe.$/d; /PDLAUNCH_GAME/d; /^# Phantom Dust Rebirth/d' "$game/local.env"
}
# How wine-uwp starts the game: through pdlaunch.exe (mods), else with pdnet.dll injected (no mods).
use_pdlaunch() {
    local exe
    clean_local_env
    touch "$game/local.env"
    if pdlaunch_runs_game; then
        cp -f "$kit/pdlaunch.exe" "$kit/pd_loader_core.dll" "$game/"
        # SkillEditor's PDPL plugin for skill packs (.sp4): pdlaunch takes it from its own folder, which is the game's here
        if [ -f "$kit/skill_loader.dll" ]; then cp -f "$kit/skill_loader.dll" "$game/"; else rm -f "$game/skill_loader.dll"; fi
        exe=$(sed -n "s/^export UWP_EXE='\(.*\)'$/\1/p" "$game/identity.env" | tail -1)
        printf "# Phantom Dust Rebirth: wine-uwp starts pdlaunch.exe, which starts the game with pdnet and the mod loader, as on Windows (setup-linux.sh)\nexport UWP_EXE='pdlaunch.exe'\nexport PDLAUNCH_GAME='%s'\n" \
            "${exe:-PDUWP.exe}" >> "$game/local.env"
        install_7zip || say "(Without 7-Zip the mods still load, but the Mods list can't read their details or new maps.)"
    else
        rm -f "$game/pdlaunch.exe" "$game/pd_loader_core.dll" "$game/skill_loader.dll"
        printf '# Phantom Dust Rebirth: pdnet loaded the way pdlaunch.exe does on Windows (setup-linux.sh)\n%s\n' "$inject" >> "$game/local.env"
    fi
}
# 7-Zip for Windows in the prefix, where pdlaunch's mod sync looks for it (%ProgramFiles%\7-Zip\7z.exe). At game start
# (--auto-update) a failed try is repeated a day later at the earliest, so it can't hold every start back.
sevenzip_tried="$data/logs/.rebirth-7zip-tried"
install_7zip() {
    local prefix="$data/prefix" wine="$bindir/wine" tmp
    [ -f "$prefix/drive_c/Program Files/7-Zip/7z.exe" ] && return 0
    [ -d "$prefix/drive_c" ] || return 1   # no prefix yet (wine would make one)
    [ -n "$auto" ] && [ -n "$(find "$sevenzip_tried" -mmin -1440 2>/dev/null)" ] && return 1
    mkdir -p "$(dirname "$sevenzip_tried")" && touch "$sevenzip_tried"
    [ -x "$wine" ] || { say "(No wine next to $wup, so 7-Zip isn't installed into the prefix.)"; return 1; }
    command -v curl >/dev/null || return 1
    say "Installing 7-Zip for Windows into the Wine prefix (for the in-game Mods list; $sevenzip_url)..."
    tmp=$(mktemp -d) || return 1
    if curl -fsSL --connect-timeout 10 --max-time 120 -o "$tmp/7z-setup.exe" "$sevenzip_url" &&
       [ "$(sha256sum "$tmp/7z-setup.exe" | cut -d' ' -f1)" = "$sevenzip_sha256" ]; then
        WINEPREFIX=$prefix WINEDEBUG=-all "$wine" "$tmp/7z-setup.exe" /S < /dev/null > /dev/null 2>&1 || true
    fi
    rm -rf "$tmp"
    [ -f "$prefix/drive_c/Program Files/7-Zip/7z.exe" ] || { say "(7-Zip could not be installed.)"; return 1; }
    rm -f "$sevenzip_tried"
}

# --- --remove -------------------------------------------------------------------------------------------------------
if [ $action = remove ]; then
    [ -n "$game" ] || fail "Phantom Dust is not installed in $data."
    running && fail "close Phantom Dust first."
    rm -f "$game"/{pdnet.dll,pdnet.ini,eos.ini,EOSSDK-Win64-Shipping.dll,xaudio2_9redist.dll,kit-version.txt,charsel-portraits.bin,before-start.sh,pdlaunch.exe,pd_loader_core.dll,skill_loader.dll}
    # only what this script wrote
    grep -qs 'written by setup-linux.sh' "$launcher" && rm -f "$launcher"
    grep -qs 'written by setup-linux.sh' "$menu_entry" && rm -f "$menu_entry"
    if [ -f "$game/local.env" ]; then
        clean_local_env
        grep -q '[^[:space:]]' "$game/local.env" || rm -f "$game/local.env"
    fi
    say "pdnet removed. Phantom Dust starts with Xbox Live again. (pdnet's saves are kept, in its LocalState\\pdnet folder.)"
    exit 0
fi

# --- --update -------------------------------------------------------------------------------------------------------
# What pdlaunch.exe does at game start on Windows (launcher/pdlaunch.cpp, CheckForUpdate): the newest
# pdnet-update-<build>.zip on this kit's channel from the GitHub releases, checked against the "sha256 <zip> <hex>" line
# in its notes, replaces the kit's files except eos.ini and pdnet.ini (old ones kept in update/backup until it worked).
# Then the new files are copied into the game; its pdnet.ini stays, as on Windows. With --auto-update (before-start.sh,
# at game start) a failure only ends this script, and a game with another pdnet.dll than the kit's is left alone.
if [ $action = update ]; then
    running && fail "close Phantom Dust first."
    # a launcher from an older kit gets PD Helper, its folder and Collect logs (right-click the menu entry)
    if [ -z "$in_flatpak" ] && [ -n "$game" ] && grep -qs 'written by setup-linux.sh' "$launcher" &&
       ! grep -qs 'launcher-version 2' "$launcher"; then
        if write_launcher && write_menu_entry; then
            say "Launcher updated: right-click Phantom Dust Rebirth in the app menu for PD Helper and Collect logs."
        fi
    fi
    # set up before newer wine-uwp only ends the game with its window when asked to (see "have wine-uwp load pdnet")
    if [ -f "$game/local.env" ] && grep -qE 'WINE_UWP_INJECT|PDLAUNCH_GAME' "$game/local.env" && ! grep -q WINE_UWP_EXIT_WITH_WINDOW "$game/local.env"; then
        printf '# wine-uwp: end the game when its window is gone, as Windows does (setup-linux.sh)\n%s\n' \
            "export WINE_UWP_EXIT_WITH_WINDOW=1" >> "$game/local.env"
    fi
    command -v curl >/dev/null || fail "curl is needed to update."
    command -v python3 >/dev/null || fail "python3 is needed to update."
    [ -f "$kit/kit-version.txt" ] || fail "kit-version.txt is missing from $kit, so this kit's build is unknown."
    kv() { sed -n "$1" "$kit/kit-version.txt" | tr -d '\r' | sed 's/^\xEF\xBB\xBF//' | head -1; }
    label=$(kv 1p); build=$(kv 's/^Build: //p'); want_md5=$(kv 's/^pdnet\.dll MD5 //p' | tr 'A-F' 'a-f')
    # Conceptual kits are never published: an update would replace the concept with a master build.
    case $label in *Conceptual*) say "Updates are off for this kit (Conceptual build)."; exit 0 ;; esac
    # Stable is the public version since build 144: a Public kit follows Stable
    case $label in *Experimental*) own_channel=experimental ;; *Stable*|*Public*) own_channel=stable ;; *) own_channel=off ;; esac
    channel=""
    # update_channel: the kit's pdnet.ini, the game's copy, then the file in-game Options > Updates writes (later wins)
    for f in "$kit/pdnet.ini" "$game/pdnet.ini" "$data/prefix/drive_c/users/$USER/AppData/Local/Packages/$family/LocalState/pdnet/settings.ini"; do
        c=$(sed -n 's/^\xEF\xBB\xBF//; s/^update_channel=//p' "$f" 2>/dev/null | tr -d '\r' | tail -1 || true)
        if [ -n "$c" ]; then channel=$c; fi
    done
    channel=$(printf '%s' "$channel" | tr 'A-Z' 'a-z')
    [ "$channel" = public ] && channel=stable
    case $channel in
        stable|experimental|off) ;;
        "") channel=$own_channel ;;
        # a typo must not count as stable, which would take an Experimental kit back to a Stable
        *) say "update_channel=$channel isn't stable, experimental or off; using this kit's own ($own_channel)."; channel=$own_channel ;;
    esac
    [ "$channel" = off ] && { say "Updates are off for this kit (update_channel=off, or a development build)."; exit 0; }
    have_md5=$(md5sum "$kit/pdnet.dll" | cut -c1-8)
    [ -z "$want_md5" ] || [ "$have_md5" = "$want_md5" ] ||
        fail "this kit's pdnet.dll isn't the one its kit-version.txt names (a build put in by hand), so it isn't updated."
    if [ -n "$auto" ] && ! cmp -s "$kit/pdnet.dll" "$game/pdnet.dll"; then
        say "The game's pdnet.dll isn't this kit's (a build put in by hand?), so it isn't updated at game start."
        exit 0
    fi
    # The new files into the game. Not set up yet: the whole setup (same name as before).
    update_game() {
        [ -f "$game/pdnet.dll" ] || exec bash "$kit/setup-linux.sh" ${keep_name:+--name "$keep_name"}
        cp -f "$kit/pdnet.dll" "$kit/EOSSDK-Win64-Shipping.dll" "$kit/kit-version.txt" "$game/"
        copy_extras
    }

    repo=$(sed -n 's/^\xEF\xBB\xBF//; s/^update_repo=//p' "$kit/pdnet.ini" 2>/dev/null | tr -d '\r' | tail -1 || true)
    repo=${repo:-SnowRyze/Phantom-Dust-Rebirth}
    say "This kit: ${label:-unknown} (build ${build:-?}), $channel channel. Checking github.com/$repo..."
    # Newest first, 100 to a page. Experimentals and Conceptual kits pile up on top of the newest Stable, so reading goes
    # on until a Stable has been seen, 5 pages at most (pdlaunch.exe does the same).
    json=""
    for page in 1 2 3 4 5; do
        more=$(curl -fsSL --connect-timeout 4 --max-time 10 -H 'Accept: application/vnd.github+json' "https://api.github.com/repos/$repo/releases?per_page=100&page=$page") ||
            { [ "$page" -gt 1 ] && break; fail "GitHub could not be reached."; }
        json="$json$more"
        case $more in *'/download/stable-'*) break ;; *'"tag_name"'*) ;; *) break ;; esac
        [ "$channel" = experimental ] && break
    done
    pick=$(printf '%s' "$json" | python3 -I -c '
import json, re, sys
channel, build, label = sys.argv[1], int(sys.argv[2] or 0), sys.argv[3]
best = None
text, releases, at = sys.stdin.read(), [], 0
while text[at:].strip():  # one list for each page
    at += len(text[at:]) - len(text[at:].lstrip())
    page, at = json.JSONDecoder().raw_decode(text, at)
    releases += page
for rel in releases:
    if rel.get("prerelease") and channel != "experimental":
        continue
    for a in rel.get("assets", []):
        m = re.fullmatch(r"pdnet-update-(\d+)\.zip", a.get("name", ""))
        if m and (best is None or int(m.group(1)) > best[0]):
            best = (int(m.group(1)), a["browser_download_url"], a["name"], rel.get("body") or "")
# on the stable channel a kit that is not a Stable goes back to the newest Stable, even with a lower build number
revert = channel != "experimental" and "Stable" not in label
if best is None:
    print("none"); sys.exit()
if (best[0] == build) if revert else (best[0] <= build):
    print("current", best[0]); sys.exit()
m = re.search(r"sha256 " + re.escape(best[2]) + r" ([0-9a-fA-F]{64})", best[3])
print("update", best[0], best[1], m.group(1).lower() if m else "-", "revert" if revert else "newer")
' "$channel" "${build:-0}" "$label") || fail "could not read GitHub's answer."
    set -- $pick
    case $1 in
        none) fail "no update is published on the $channel channel yet." ;;
        current)
            say "Up to date (build ${build:-?})."
            if [ -n "$game" ] && [ -f "$game/pdnet.dll" ] &&
               { ! cmp -s "$kit/pdnet.dll" "$game/pdnet.dll" || ! cmp -s "$kit/kit-version.txt" "$game/kit-version.txt" ||
                 { [ -f "$kit/charsel-portraits.bin" ] && ! cmp -s "$kit/charsel-portraits.bin" "$game/charsel-portraits.bin"; } ||
                 { pdlaunch_runs_game && { ! cmp -s "$kit/pdlaunch.exe" "$game/pdlaunch.exe" || ! cmp -s "$kit/pd_loader_core.dll" "$game/pd_loader_core.dll" ||
                   { [ -f "$kit/skill_loader.dll" ] && ! cmp -s "$kit/skill_loader.dll" "$game/skill_loader.dll"; } ||
                   ! grep -qs PDLAUNCH_GAME "$game/local.env"; }; }; }; then
                say "The game's pdnet files aren't this kit's; copying the kit's."
                update_game
            elif [ -n "$game" ] && pdlaunch_runs_game && [ ! -f "$data/prefix/drive_c/Program Files/7-Zip/7z.exe" ]; then
                install_7zip || true
            fi
            exit 0 ;;
    esac
    new_build=$2 url=$3 sum=$4
    [ "$5" = revert ] && say "Stable channel: going back to the newest Stable build ($new_build)."
    [ "$sum" != - ] || fail "build $new_build has no sha256 line in its release notes, so it isn't installed."
    say "Downloading build $new_build..."
    dl_tmp=$(mktemp -d)
    trap 'rm -rf "$dl_tmp"' EXIT
    # a stalled download gives up, so it can't hold the game back for long
    curl -fL ${auto:+-sS} --connect-timeout 10 --speed-limit 10000 --speed-time 30 -o "$dl_tmp/update.zip" "$url" ||
        fail "download failed ($url)."
    [ "$(sha256sum "$dl_tmp/update.zip" | cut -d' ' -f1)" = "$sum" ] || fail "the download is damaged (sha256 mismatch); nothing was changed."
    python3 -I -m zipfile -e "$dl_tmp/update.zip" "$dl_tmp/new" && [ -f "$dl_tmp/new/pdnet/pdnet.dll" ] ||
        fail "could not unpack build $new_build; nothing was changed."

    # Swap the files in by renaming (a running script keeps reading its old copy), keeping the old ones until done.
    backup="$kit/update/backup"
    rm -rf "$kit/update"; mkdir -p "$backup"
    done_files=() failed=""
    for f in "$dl_tmp/new/pdnet/"*; do
        n=$(basename "$f")
        [ -f "$f" ] || continue
        case $n in eos.ini|pdnet.ini) continue ;; esac
        if [ -e "$kit/$n" ]; then mv -f "$kit/$n" "$backup/$n" || { failed=$n; break; }; fi
        mv -f "$f" "$kit/$n" || { failed=$n; [ -e "$backup/$n" ] && mv -f "$backup/$n" "$kit/$n"; break; }
        done_files+=("$n")
    done
    if [ -n "$failed" ]; then
        for n in "${done_files[@]}"; do if [ -e "$backup/$n" ]; then mv -f "$backup/$n" "$kit/$n"; fi; done
        fail "replacing $failed failed; the old kit is back."
    fi
    [ -f "$dl_tmp/new/Setup.bat" ] && [ -f "$kit/../Setup.bat" ] && mv -f "$dl_tmp/new/Setup.bat" "$kit/../Setup.bat"
    rm -rf "$kit/update"
    say "Kit updated to build $new_build."
    if [ -z "$game" ]; then
        say "Phantom Dust isn't installed yet: run bash $kit/setup-linux.sh to install it and set up pdnet."
        exit 0
    fi
    update_game
    say "pdnet build $new_build is in the game."
    exit 0
fi

# --- check the kit --------------------------------------------------------------------------------------------------
for f in pdnet.dll EOSSDK-Win64-Shipping.dll pdnet.ini; do
    [ -f "$kit/$f" ] || fail "the kit is incomplete: $f is missing from $kit. Unzip the whole kit and run this again."
done
[ -f "$kit/eos.ini" ] || fail "eos.ini is missing. The person who sent you the kit sends it separately; put it in $kit."
[ "$(grep -cE '^(ProductId|SandboxId|DeploymentId|ClientId|ClientSecret)=.+' "$kit/eos.ini")" -ge 5 ] ||
    fail "eos.ini is incomplete (it needs ProductId, SandboxId, DeploymentId, ClientId and ClientSecret)."
[ -f "$libdir/xaudio2_9.dll" ] || fail "$libdir/xaudio2_9.dll is missing from wine-uwp."
running && fail "close Phantom Dust first."

# --- install Phantom Dust if needed ---------------------------------------------------------------------------------
if [ -z "$game" ]; then
    say "Phantom Dust is not installed yet. It's free in the Microsoft Store: your Microsoft account must own it"
    say "(\"Get\" it once at https://apps.microsoft.com/detail/$store_id if you never did). It needs about 10 GB."
    if [ ! -f "$data/prefix/.wine-uwp-ready" ]; then
        if [ ! -d "$data/windows" ]; then
            say ""
            say "wine-uwp first needs some files from a Windows 11 ISO (Microsoft's free evaluation ISO, about 7 GB)."
            if [ -z "$iso" ]; then
                iso=$(ask "Path to a Windows 11 ISO, or press Enter to download it to ~/Downloads:")
                iso=${iso/#\~/$HOME}
            fi
            if [ -z "$iso" ]; then
                iso="$HOME/Downloads/Windows11.iso"
                mkdir -p "$HOME/Downloads"
                dl=$(find "$bindir/../share" -name download_iso.py -path '*harvest*' 2>/dev/null | head -1)
                [ -n "$dl" ] || fail "download_iso.py not found in wine-uwp; download the ISO yourself and pass --iso FILE."
                [ -f "$iso" ] || python3 -I "$dl" "$iso"
            fi
            [ -f "$iso" ] || fail "no ISO at $iso"
            say "Extracting the Windows files (a few minutes)..."
            "$wup" harvest "$iso"
            say "Done. You can delete $iso now if you like."
        fi
        say "Creating the Wine prefix..."
        "$wup" new-prefix
    fi
    say ""
    say "Downloading Phantom Dust. Sign in with the browser link it shows. A licence error about the newest version"
    say "(1.3.25854.70) is expected: it then takes 1.3.25854.2, which is the version pdnet is made for."
    # a newer wine-uwp takes an older version only when asked to (--allow-older); an older one does it by itself
    older=""
    grep -qa -- --allow-older "$(dirname "$(readlink -f "$wup")")/../lib/wine/x86_64-windows/wineuwp-install.exe" 2>/dev/null &&
        older=--allow-older
    "$wup" install-store "$store_id" $older
    game=$(find_game)
    [ -n "$game" ] || fail "the install didn't finish (see the messages above)."
fi
say "Phantom Dust is installed in $game"

# --- an older swap-style setup: put the original Xbox Live DLL back -------------------------------------------------
if [ -f "$game/Microsoft.Xbox.Services.orig.dll" ]; then
    say "This copy had pdnet in place of Microsoft.Xbox.Services.dll; putting the original back."
    mv -f "$game/Microsoft.Xbox.Services.orig.dll" "$game/Microsoft.Xbox.Services.dll"
fi

# --- name -----------------------------------------------------------------------------------------------------------
previous=$previous_name
tries=0
while [ -z "$name" ] && [ $tries -lt 3 ]; do
    prompt="Your player name (what the other players will see, max 16 characters)"
    [ -n "$previous" ] && prompt="$prompt [$previous - press Enter to keep it]"
    name=$(ask "$prompt:")
    [ -z "$name" ] && name=$previous
    tries=$((tries + 1))
done
name=$(printf '%s' "${name:-Player}" | tr -d '\r\n=$' | sed 's/^ *//; s/ *$//' | cut -c1-16)

# --- copy pdnet in --------------------------------------------------------------------------------------------------
cp -f "$kit/pdnet.dll" "$kit/EOSSDK-Win64-Shipping.dll" "$game/"
# pdnet reads it next to itself: the build on the main menu and the Updates row in Options
if [ -f "$kit/kit-version.txt" ]; then cp -f "$kit/kit-version.txt" "$game/"; fi
copy_extras
install -m 600 "$kit/eos.ini" "$game/eos.ini"
# EOS needs xaudio2_9redist.dll next to it for voice; Wine's own XAudio2 works under that name.
cp -f "$libdir/xaudio2_9.dll" "$game/xaudio2_9redist.dll"
# the kit's settings with the chosen name (as Setup.bat does)
esc=$(printf '%s' "$name" | sed 's/[\\&|]/\\&/g')
sed "s|^display_name=.*|display_name=$esc|" "$kit/pdnet.ini" > "$game/pdnet.ini"

# --- have wine-uwp load pdnet into the game -------------------------------------------------------------------------
touch "$game/local.env"
# (copy_extras above wrote how the game starts: pdlaunch.exe, or pdnet.dll injected)
sed -i '/WINE_UWP_EXIT_WITH_WINDOW/d; /^# wine-uwp: end the game/d' "$game/local.env"
# End Game and closing the window end the game (newer wine-uwp only does that when asked; this stays after --remove)
printf '# wine-uwp: end the game when its window is gone, as Windows does (setup-linux.sh)\n%s\n' \
    "export WINE_UWP_EXIT_WITH_WINDOW=1" >> "$game/local.env"

# --- look for updates at each game start, as Windows' pdlaunch.exe does ---------------------------------------------
app=$(basename "$game")
uplog="$data/logs/$app-before-start.log"
# A wine-uwp that runs the game folder's before-start.sh at each start updates through this one.
{
    printf '# Phantom Dust Rebirth: update pdnet before the game starts (written by setup-linux.sh)\n'
    printf 'export WINE_UWP=%q\n' "$wup"
    printf 'exec bash %q --auto-update\n' "$kit/setup-linux.sh"
} > "$game/before-start.sh"
launched="" flatpak=$in_flatpak
if [ -n "$flatpak" ]; then
    :
elif write_launcher; then
    launched=1
    write_menu_entry || say "(Could not add the menu entry $menu_entry.)"
else
    say "(Could not write $launcher.)"
fi

say ""
if [ -n "$launched" ]; then
    say "Set up as '$name'. Start Phantom Dust from your app menu (\"Phantom Dust Rebirth\") or with:"
    case ":$PATH:" in *":$(dirname "$launcher"):"*) say "  $(basename "$launcher")" ;; *) say "  $launcher" ;; esac
    say "Started that way, pdnet updates itself first, as on Windows (in-game Options > Updates; log: $uplog)."
elif [ -n "$flatpak" ]; then
    say "Set up as '$name'. Start Phantom Dust from your app menu or with:"
    say "  flatpak run $flatpak"
    say "pdnet updates itself when the game starts (in-game Options > Updates; log: $uplog)."
else
    say "Set up as '$name'. Start Phantom Dust with:"
    say "  $wup run $app"
    say "If your wine-uwp runs before-start.sh, pdnet updates itself at each start (log: $uplog);"
    say "otherwise run $0 --update now and then."
fi
say "Keep this kit folder where it is: the updates go through it."
say "The first title screen should say \"Rebirth\". Your Xbox profile doesn't show while pdnet is on: make a new one."
if [ -n "$launched" ]; then
    say "Right-click \"Phantom Dust Rebirth\" in the app menu for PD Helper (arsenal editor; optional, downloaded the"
    say "first time), its folder, and Collect logs (after a test, to send to the developers)."
    say "To stop using pdnet: $0 --remove"
else
    say "After a test: $0 --logs     To stop using pdnet: $0 --remove"
    say "PD Helper (arsenal editor; optional, now or any time later): bash \"$kit/pdhelper-linux.sh\""
fi
