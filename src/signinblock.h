#pragma once
#include <windows.h>
#include <winstring.h>
#include <string_view>

namespace pdnet
{
    // Windows' token manager (WebAuthenticationCoreManager), asked for its statics: pdnet answers it so that the game's
    // Xbox voice chat never opens Windows' Xbox sign-in window (signinblock.cpp).
    bool IsSignInManager(std::wstring_view cls, REFIID iid);
    HRESULT SignInManagerFactory(HRESULT (WINAPI* real)(HSTRING, REFIID, void**), HSTRING classId, REFIID iid, void** factory);
}
