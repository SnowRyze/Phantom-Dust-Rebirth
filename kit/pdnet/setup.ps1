# Sets up pdnet for Phantom Dust: the Microsoft Store install or an unpacked copy. The game's files are NOT changed:
# Windows starts pdlaunch.exe (from this folder) every time Phantom Dust starts, and pdlaunch loads pdnet into the game.
#   Double-click Setup.bat (or: powershell -ExecutionPolicy Bypass -File setup.ps1 -Name "MyName" [-GameFolder "D:\Games\PhantomDust"])
# This script and everything it uses are in the kit's pdnet folder; Setup.bat (the only file outside it) runs it.
# Undo with pdnet\Remove.bat (remove.ps1). Keep the kit folder where it is while pdnet is set up.
# An unpacked copy set up with an older kit (which replaced Microsoft.Xbox.Services.dll) gets its original files back first.
#   -Mic yes|no answers the microphone question without asking (voice chat).
param([string]$Name, [string]$GameFolder, [ValidateSet('', 'yes', 'no')][string]$Mic = '', [switch]$NoPause)
$ErrorActionPreference = 'Stop'
$kit = $PSScriptRoot
$package = 'Microsoft.MSEsper'
$testedVersion = '1.3.25854.2'
# Asks a question after dropping keypresses already waiting: the Enter that opened Setup.bat could otherwise answer
# the first question with nothing (Windows Terminal passes it on).
function Ask([string]$question) {
    try { $Host.UI.RawUI.FlushInputBuffer() } catch {}
    Read-Host $question
}
function Done { if (-not $NoPause) { Ask 'Press Enter to close' | Out-Null } }
function Fail($msg) { Write-Host "`nERROR: $msg" -ForegroundColor Red; Done; exit 1 }

# Setup.bat double-clicked inside the zip (without unzipping): Windows unpacks the whole zip to a new folder in Temp
# (Temp\<guid>_PhantomDust-Rebirth-...zip.xxx) and runs it there. Everything set up fine, but the startup entry then
# pointed into that folder, which Windows cleans up later, so pdnet stopped loading until Setup.bat was run again
# (BrokenYozeff, Stable 17, 2026-12-06: each run's pdnet from a different Temp folder). Same for 7-Zip / WinRAR's temp.
function FullPath([string]$p) { try { (Get-Item -LiteralPath $p -ErrorAction Stop).FullName.TrimEnd('\') } catch { $p.TrimEnd('\') } }
$kitFull = FullPath $kit
$inTemp = @($env:TEMP, $env:TMP, [IO.Path]::GetTempPath()) | Where-Object { $_ } | ForEach-Object { FullPath $_ } |
    Where-Object { $kitFull.StartsWith($_ + '\', [StringComparison]::OrdinalIgnoreCase) }
if ($inTemp -or $kitFull -match '\.zip\.[0-9a-f]+\\') {
    Fail ("Setup.bat is running from inside the zip (Windows unpacked it to a temporary folder:`n  $kitFull`n" +
          "That folder gets deleted, and Rebirth would stop working.`n`n" +
          "Right-click the zip > Extract All..., pick a folder that stays put (for example Documents\PhantomDust-Rebirth),`n" +
          "then open that folder and double-click Setup.bat there.")
}

foreach ($f in 'pdlaunch.exe', 'pdnet.dll', 'EOSSDK-Win64-Shipping.dll', 'pdnet.ini') {
    if (-not (Test-Path "$kit\$f")) { Fail "The kit is incomplete: $f is missing from $kit. Unzip the whole kit (Setup.bat and the pdnet folder) and run Setup.bat again." }
}
if (-not (Test-Path "$kit\eos.ini")) { Fail "eos.ini is missing. The person who sent you the kit sends it separately; put it in $kit." }
$creds = Get-Content "$kit\eos.ini" | Where-Object { $_ -match '^(ProductId|SandboxId|DeploymentId|ClientId|ClientSecret)=(.+)$' }
if (@($creds).Count -lt 5) { Fail 'eos.ini is incomplete (it needs ProductId, SandboxId, DeploymentId, ClientId and ClientSecret).' }
if (Get-Process PDUWP -ErrorAction SilentlyContinue) { Fail 'Close Phantom Dust first.' }

function Register($folder) {
    $dev = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock' -ErrorAction SilentlyContinue
    if ($dev.AllowDevelopmentWithoutDevLicense -ne 1) { Fail 'Developer Mode is off. Turn it on in Settings > (Update & Security >) For developers, then run this again.' }
    if (-not (Get-AppxPackage Microsoft.VCLibs.140.00 | Where-Object Architecture -eq 'X64')) {
        Fail 'Missing Microsoft.VCLibs.140.00 (x64). Install Microsoft''s "C++ Runtime framework packages for Desktop Bridge", then run this again.'
    }
    # A copy unpacked straight from the Store package still has its Store signature, and Windows then refuses it
    # (0x80073CFF, "Windows Store origin cannot be sideloaded"). Those three files are moved into a subfolder, not deleted.
    $signature = 'AppxSignature.p7x', 'AppxBlockMap.xml', 'AppxMetadata\CodeIntegrity.cat' | Where-Object { Test-Path "$folder\$_" }
    if ($signature) {
        $aside = "$folder\_store_signature"
        foreach ($f in $signature) {
            $to = Join-Path $aside $f
            New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
            Move-Item "$folder\$f" $to -Force
        }
        Write-Host "Moved the Store signature files into $aside (Windows won't install the copy with them)."
    }
    try { Add-AppxPackage -Register "$folder\AppxManifest.xml" }
    catch { Fail "Windows refused to install the game from $folder : $($_.Exception.Message)" }
}

# --- find the game --------------------------------------------------------------------------------
$pkg = Get-AppxPackage $package
if (-not $pkg) {
    Write-Host 'Phantom Dust is not installed. If you have the Microsoft Store version, install it from the Store first and run this again.'
    if (-not $GameFolder) { $GameFolder = Ask 'If you have an unpacked copy instead, enter its folder (the one with PDUWP.exe and AppxManifest.xml)' }
    $GameFolder = $GameFolder.Trim('"').TrimEnd('\')
    if (-not $GameFolder -or -not (Test-Path "$GameFolder\AppxManifest.xml") -or -not (Test-Path "$GameFolder\PDUWP.exe")) { Fail "No PDUWP.exe / AppxManifest.xml in '$GameFolder'." }
    $head = [IO.File]::ReadAllBytes("$GameFolder\PDUWP.exe")[0..1]
    if ($head[0] -ne 0x4D -or $head[1] -ne 0x5A) { Fail 'PDUWP.exe is not readable as a normal program (still encrypted?). pdnet needs an unpacked copy or the Store install.' }
    Register $GameFolder
    $pkg = Get-AppxPackage $package
}
$store = $pkg.SignatureKind -eq 'Store'
$folder = $pkg.InstallLocation
Write-Host "Found Phantom Dust $($pkg.Version) ($(if ($store) { 'Microsoft Store' } else { 'unpacked copy' })) at $folder"
if ($pkg.Version -ne $testedVersion) { Write-Host "Note: pdnet was built against version $testedVersion. Trying anyway." -ForegroundColor Yellow }

# --- unpacked copy set up by an older kit: put the original files back ----------------------------
if (-not $store) {
    $backup = "$folder\_pdnet_backup"
    $orig = "$folder\Microsoft.Xbox.Services.orig.dll"
    $changed = $false
    if (Test-Path $backup) {
        Write-Host 'This copy was set up with an older pdnet kit (replaced files). Restoring the original files...'
        Copy-Item "$backup\Microsoft.Xbox.Services.dll" "$folder\Microsoft.Xbox.Services.dll" -Force
        if (Test-Path "$backup\AppxManifest.xml") { Copy-Item "$backup\AppxManifest.xml" "$folder\AppxManifest.xml" -Force }
        Remove-Item $orig, "$folder\EOSSDK-Win64-Shipping.dll", "$folder\eos.ini", "$folder\pdnet.ini" -ErrorAction SilentlyContinue
        Remove-Item $backup -Recurse -Force
        $changed = $true
    }
    elseif ((Test-Path $orig) -and (Get-Item "$folder\Microsoft.Xbox.Services.dll").Length -lt 6MB) {
        Write-Host 'Microsoft.Xbox.Services.dll in this copy is a pdnet build; putting the original back...'
        Copy-Item $orig "$folder\Microsoft.Xbox.Services.dll" -Force
        Remove-Item $orig
        $changed = $true
    }
    if ($changed) {
        # In its own process: it defines the same Windows interface type as this script does below.
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $kit 'nosuspend.ps1') -Off | Out-Null
        Remove-AppxPackage $pkg.PackageFullName -PreserveApplicationData
        Register $folder
        $pkg = Get-AppxPackage $package
        Write-Host 'Original files restored.'
    }
}

# --- name -----------------------------------------------------------------------------------------
# The name used last time is offered, so pressing Enter (or setting up a newer kit) keeps it: remembered in
# %LOCALAPPDATA%\pdnet-name.txt, else the name pdnet last signed in with (its log in the game's data).
$nameFile = Join-Path $env:LOCALAPPDATA 'pdnet-name.txt'
$previous = if (Test-Path $nameFile) { (Get-Content $nameFile -Raw -Encoding UTF8).Trim() } else { '' }
if (-not $previous) {
    $log = Join-Path $env:LOCALAPPDATA "Packages\$($pkg.PackageFamilyName)\LocalState\pdnet.log"
    if (Test-Path $log) {
        $signedIn = Select-String -Path $log -Pattern "eos: signed in as '(.+?)'" -Encoding UTF8 | Select-Object -Last 1
        if ($signedIn) { $previous = $signedIn.Matches[0].Groups[1].Value }
    }
}
if ($previous -eq $env:COMPUTERNAME) { $previous = '' } # an earlier empty answer, not a chosen name
$prompt = 'Your player name (what the other players will see, max 16 characters)'
if ($previous) { $prompt += " [$previous - press Enter to keep it]" }
for ($try = 0; -not $Name -and $try -lt 3; ++$try) {
    $Name = ((Ask $prompt) -replace '[\r\n=$]', '').Trim()
    if (-not $Name -and $previous) { $Name = $previous }
    elseif (-not $Name) { Write-Host 'Please type a name.' -ForegroundColor Yellow }
}
$Name = ($Name -replace '[\r\n=$]', '').Trim()
if (-not $Name) { $Name = $env:COMPUTERNAME } # three empty answers with no earlier name
if ($Name.Length -gt 16) { $Name = $Name.Substring(0, 16) } # longer names can crash the game
$ini = Get-Content "$kit\pdnet.ini" -Raw -Encoding UTF8 # UTF-8: voice_talk_mark is a music note
Set-Content "$kit\pdnet.ini" ($ini -replace '(?m)^display_name=.*$', "display_name=$Name") -Encoding UTF8 -NoNewline
Set-Content $nameFile $Name -Encoding UTF8 -ErrorAction SilentlyContinue

# --- let the game load pdnet from this folder -----------------------------------------------------
# The game runs in a sandbox; let it read (only) this folder, so it can load pdnet.dll and the settings files.
Get-ChildItem $kit -Recurse -File | Unblock-File -ErrorAction SilentlyContinue
# With 'Stop', Windows PowerShell ends the script at icacls's first error line, before its exit code is looked at.
function GrantRead([string]$path, [string[]]$more) {
    $ErrorActionPreference = 'Continue'
    & icacls.exe $path /grant '*S-1-15-2-1:(OI)(CI)(RX)' @more /Q 2>&1 | Out-Null
    $LASTEXITCODE -eq 0
}
if (-not (GrantRead $kit '/T')) {
    # Some file was refused: firewall.log from an earlier Setup (its administrator step made it) or one an antivirus
    # blocks (Reason flags remove.ps1). Only the folder and the files the game loads (dll, ini, bin) must work; Setup
    # carries on without the others.
    $refused = @()
    foreach ($f in @(Get-Item $kit) + @(Get-ChildItem $kit -Recurse -File -Include *.dll, *.ini, *.bin)) {
        if (-not (GrantRead $f.FullName)) { $refused += $f.Name }
    }
    if ($refused) { Fail "Could not give the game read access to $($refused -join ', ') (icacls failed). If your antivirus blocks it, add this folder to its exclusions; otherwise move the folder somewhere under your user folder. Then try again." }
    Write-Host 'Note: some pdnet files the game does not need were skipped (normal when Setup has run here before). Setup carries on.' -ForegroundColor Yellow
    Write-Host 'If Remove.bat or Collect-Log.bat does not work later, your antivirus may block it: add this folder to its exclusions.' -ForegroundColor Yellow
}

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[ComImport, Guid("F27C3930-8029-4AD1-94E3-3DBA417810C1"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IPackageDebugSettings
{
    [PreserveSig] int EnableDebugging([MarshalAs(UnmanagedType.LPWStr)] string packageFullName, [MarshalAs(UnmanagedType.LPWStr)] string debuggerCommandLine, IntPtr environment);
    [PreserveSig] int DisableDebugging([MarshalAs(UnmanagedType.LPWStr)] string packageFullName);
}
[ComImport, Guid("B1AEC16F-2383-4852-B0E9-8F0B1DC66B4D")] public class PackageDebugSettings { }
public static class PdPlm
{
    public static int Enable(string pkg, string cmd) { return ((IPackageDebugSettings)new PackageDebugSettings()).EnableDebugging(pkg, cmd, IntPtr.Zero); }
}
'@
$hr = [PdPlm]::Enable($pkg.PackageFullName, "`"$kit\pdlaunch.exe`"")
if ($hr -ne 0) { Fail ('Windows refused to attach pdlaunch to Phantom Dust (HRESULT 0x{0:X8}).' -f $hr) }
# That setting doesn't survive a restart: this sign-in entry sets it again (pdlaunch.exe -attach; Remove.bat deletes it).
Set-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name 'PhantomDust pdnet' -Value "`"$kit\pdlaunch.exe`" -attach" -Type String

# pdnet passes match traffic between the game and itself through sockets on this PC, which Windows blocks for
# Store-style apps unless they are exempted, and which a firewall rule against the app blocks too. firewall.ps1 sets
# the exemption, adds Windows Firewall allow rules for the app and switches off rules that block it. This needs
# administrator rights once.
Write-Host "`nWindows will now ask for administrator permission, to let Phantom Dust use connections on this PC (needed for matches)."
try {
    $p = Start-Process powershell.exe -Verb RunAs -Wait -PassThru -WindowStyle Hidden -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$kit\firewall.ps1`" -Add -Family $($pkg.PackageFamilyName)"
    if ($p.ExitCode -ne 0) { throw "exit code $($p.ExitCode)" }
    $fwLog = Join-Path $kit 'firewall.log'
    $blocked = if (Test-Path $fwLog) { @(Select-String -Path $fwLog -Pattern 'block rule switched off' -SimpleMatch).Count } else { 0 }
    if ($blocked) { Write-Host "Done. The Windows Firewall was blocking Phantom Dust ($blocked rule(s)); that is switched off now." -ForegroundColor Green }
    else { Write-Host 'Done.' }
}
catch { Write-Host "Warning: the network permissions were not set ($_). Lobbies will work, but matches may not connect; run Setup.bat again and allow it." -ForegroundColor Yellow }

# --- microphone (voice chat) ----------------------------------------------------------------------
# Windows asks each Store-style app once before it may use the microphone (desktop programs, like games from other
# launchers, only need the global switch). Answering here sets that per-app permission up front, for this Windows user
# only. The previous value is kept in mic-permission-before.txt so Remove.bat can put it back.
$consent = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\microphone'
$appConsent = "$consent\$($pkg.PackageFamilyName)"
$current = (Get-ItemProperty $appConsent -ErrorAction SilentlyContinue).Value
$voiceOff = (Get-Content "$kit\pdnet.ini" -Encoding UTF8) -match '^\s*voice_chat\s*=\s*off\s*$'
if ($voiceOff) { } # this kit has voice chat switched off: the microphone isn't used, nothing to ask
elseif ($current -eq 'Allow') { Write-Host "`nMicrophone: Phantom Dust may already use it (voice chat)." }
else {
    if (-not $Mic -and -not $NoPause) {
        $answer = Ask "`nAllow Phantom Dust to use your microphone for voice chat? You can mute yourself in the lobby (Options > Mic). (Y/N)"
        $Mic = if ($answer -match '^\s*y') { 'yes' } else { 'no' }
    }
    if ($Mic -eq 'yes') {
        if (-not (Test-Path "$kit\mic-permission-before.txt")) { Set-Content "$kit\mic-permission-before.txt" $(if ($current) { $current } else { 'none' }) }
        if (-not (Test-Path $appConsent)) { New-Item $appConsent -Force | Out-Null } # -Force on an existing key would wipe its values
        Set-ItemProperty $appConsent -Name Value -Value 'Allow' -Type String
        Write-Host 'Microphone allowed for Phantom Dust.'
    }
    elseif ($Mic -eq 'no') { Write-Host 'Microphone not changed: Windows will ask the first time voice chat uses it (you can still hear others).' }
}
if ((Get-ItemProperty $consent -ErrorAction SilentlyContinue).Value -eq 'Deny') {
    Write-Host 'Note: microphone access for apps is switched off in Windows (Settings > Privacy > Microphone), so others will not hear you.' -ForegroundColor Yellow
}

Write-Host "`nSet up as '$Name'. Start Phantom Dust the normal way (Start menu)." -ForegroundColor Green
Write-Host 'pdnet now loads every time the game starts, and the game keeps running when minimized.'
Write-Host "Check after the first start: $kit\pdlaunch.log should say 'pdnet loaded into the game'."
Write-Host "To stop using pdnet, double-click Remove.bat in $kit."
Done
