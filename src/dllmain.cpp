// pdnet: stands in for Microsoft.Xbox.Services.dll.
// Stage 1: forwards every XSAPI class to the original (renamed Microsoft.Xbox.Services.orig.dll),
// logs what the game activates, and replaces Xbox cloud saves with local files.
#include "pch.h"
#include "config.h"
#include "eos.h"
#include "eostest.h"
#include "gamepatches.h"
#include "hooks.h"
#include "log.h"
#include "pdpl.h"
#include "../xsapi/xsapi.h"
#include <timeapi.h>
#pragma comment(lib, "winmm.lib") // timeBeginPeriod

namespace
{
    HMODULE g_self;
    bool g_injected = false; // loaded by pdlaunch into an unmodified game (PdInjectedInit) rather than as Microsoft.Xbox.Services.dll
    using GetFactoryFn = HRESULT(WINAPI*)(HSTRING, IActivationFactory**);
    GetFactoryFn g_origGetFactory;

    void EnsureInitialized()
    {
        static std::once_flag once;
        std::call_once(once, []
        {
            wchar_t path[MAX_PATH];
            GetModuleFileNameW(g_self, path, MAX_PATH);
            pdnet::Log(L"pdnet loaded from %s (pid %lu)%s", path, GetCurrentProcessId(), g_injected ? L", injected by pdlaunch" : L"");
            pdnet::gamepatches::Apply();
            if (!g_injected) timeBeginPeriod(1); // as PdInjectedInit does (frame pacing)
            pdnet::gamepatches::HookFramePacing();

            if (g_injected)
            {
                pdnet::pdpl::Report(); // mod loader step 1 (Conceptual): is PDPL in the game, and how busy is it
                if (pdnet::GetConfig().eos) pdnet::eos::Start();
                return;
            }
            std::wstring orig = path;
            orig.replace(orig.find_last_of(L'\\') + 1, std::wstring::npos, L"Microsoft.Xbox.Services.orig.dll");
            HMODULE module = LoadLibraryExW(orig.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            if (module)
            {
                g_origGetFactory = reinterpret_cast<GetFactoryFn>(GetProcAddress(module, "DllGetActivationFactory"));
            }
            pdnet::Log(L"original XSAPI %s (error %lu)", g_origGetFactory ? L"loaded" : L"NOT loaded", module ? 0 : GetLastError());

            if (pdnet::GetConfig().eos)
            {
                pdnet::eos::Start();
            }
            else if (pdnet::GetConfig().eosTest)
            {
                pdnet::StartEosTest();
            }
        });
        pdnet::InstallActivationHooks(g_self, g_injected);
    }
}

// pdlaunch calls this in the game process (a remote thread) before the game's main thread starts. At that point the
// game hasn't even loaded its own DLLs, and Windows' app APIs aren't ready (using them this early made the Store game
// fail at start). So only a watcher starts here: it hooks RoGetActivationFactory in each module as the game loads it,
// and pdnet sets itself up on the game's first Xbox Live request, as it does when it stands in for the XSAPI DLL.
extern "C" DWORD WINAPI PdInjectedInit(LPVOID)
{
    g_injected = true;
    // The game's frame limiter waits with Sleep(1) and never sets a finer timer: at Windows' default (~15.6 ms) frames
    // come unevenly and the game stutters on some PCs (gamepatches.cpp, frame pacing). 1 ms from the start.
    timeBeginPeriod(1);
    pdnet::SetFirstXboxActivationHandler(EnsureInitialized);
    std::thread([]
    {
        pdnet::gamepatches::InstallEarlyHooks();
        // The game's DLLs (vccorlib140_app.dll first) load within a moment of the main thread starting; its first
        // Xbox Live request comes much later. Watch for 60 s at most, every 15 ms: what Sleep(1) gave at the default
        // timer, before pdnet set it to 1 ms above (1000 checks a second would cost a slow PC at start-up).
        for (ULONGLONG end = GetTickCount64() + 60000; GetTickCount64() < end && !pdnet::FirstXboxActivationSeen();)
        {
            pdnet::InstallActivationHooks(g_self, true);
            pdnet::gamepatches::HookFileOpens(); // before the title screen loads its picture
            pdnet::gamepatches::HookFramePacing();
            Sleep(15);
        }
        pdnet::gamepatches::HookFramePacing();
    }).detach();
    return 0;
}

// pdlaunch calls this in the game right before it loads PDPL (pd_loader_core.dll): a hidden console and pipes for PDPL's
// input and output (see pdpl.h).
extern "C" DWORD WINAPI PdBeforePdpl(LPVOID)
{
    pdnet::pdpl::BeforeLoad();
    return 0;
}

extern "C" HRESULT WINAPI PdGetActivationFactory(HSTRING classId, IActivationFactory** factory)
{
    EnsureInitialized();
    if (pdnet::GetConfig().xboxOff)
    {
        return pdnet::xsapi::GetActivationFactory(classId, factory);
    }
    if (!g_origGetFactory)
    {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    HRESULT hr = g_origGetFactory(classId, factory);
    pdnet::Log(L"xsapi %s -> 0x%08X", WindowsGetStringRawBuffer(classId, nullptr), hr);
    return hr;
}

extern "C" HRESULT WINAPI PdCanUnloadNow()
{
    return S_FALSE;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_self = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}
