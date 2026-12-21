#include "pch.h"
#include "signinblock.h"
#include "log.h"
#include <winrt/Windows.Security.Authentication.Web.Core.h>
#include <winrt/Windows.Security.Credentials.h>

// No Windows "Xbox - Join the community / Sign in" window when joining a lobby (2026-12-20, Stable 17.0.17).
// Joining starts the game's own Xbox voice chat (Microsoft.Xbox.GameChat, which Windows still runs; Rebirth's voice is
// EOS). It asks Windows for an Xbox token: silently first, then with RequestTokenAsync, which opens Windows' Xbox
// sign-in window whenever this PC's Windows isn't signed in to Xbox. Closing that window answers "user cancelled", and
// the game goes on (nothing in Rebirth needs Xbox Live). So pdnet gives every RequestTokenAsync that answer straight
// away; the silent requests and everything else still go to Windows.
namespace pdnet
{
    namespace
    {
        namespace wf = winrt::Windows::Foundation;
        namespace wac = winrt::Windows::Security::Authentication::Web::Core;
        namespace wsc = winrt::Windows::Security::Credentials;

        struct CancelledResult : winrt::implements<CancelledResult, wac::IWebTokenRequestResult>
        {
            wf::Collections::IVectorView<wac::WebTokenResponse> ResponseData() const
            {
                return winrt::single_threaded_vector<wac::WebTokenResponse>().GetView();
            }
            wac::WebTokenRequestStatus ResponseStatus() const { return wac::WebTokenRequestStatus::UserCancel; }
            wac::WebProviderError ResponseError() const { return nullptr; }
            wf::IAsyncAction InvalidateCacheAsync() const { co_return; }
        };

        wac::IWebAuthenticationCoreManagerStatics g_real{ nullptr }; // Windows' own (C++/WinRT makes factories without arguments)

        struct Statics : winrt::implements<Statics, wf::IActivationFactory, wac::IWebAuthenticationCoreManagerStatics>
        {
            wf::IInspectable ActivateInstance() const { throw winrt::hresult_not_implemented(); }

            wf::IAsyncOperation<wac::WebTokenRequestResult> GetTokenSilentlyAsync(wac::WebTokenRequest const& request) const
            {
                return g_real.GetTokenSilentlyAsync(request);
            }
            wf::IAsyncOperation<wac::WebTokenRequestResult> GetTokenSilentlyAsync(wac::WebTokenRequest const& request, wsc::WebAccount const& account) const
            {
                return g_real.GetTokenSilentlyAsync(request, account);
            }
            wf::IAsyncOperation<wac::WebTokenRequestResult> RequestTokenAsync(wac::WebTokenRequest const& request) const
            {
                return Cancelled(request);
            }
            wf::IAsyncOperation<wac::WebTokenRequestResult> RequestTokenAsync(wac::WebTokenRequest const& request, wsc::WebAccount const&) const
            {
                return Cancelled(request);
            }
            wf::IAsyncOperation<wsc::WebAccount> FindAccountAsync(wsc::WebAccountProvider const& provider, winrt::hstring const& id) const
            {
                return g_real.FindAccountAsync(provider, id);
            }
            wf::IAsyncOperation<wsc::WebAccountProvider> FindAccountProviderAsync(winrt::hstring const& id) const
            {
                return g_real.FindAccountProviderAsync(id);
            }
            wf::IAsyncOperation<wsc::WebAccountProvider> FindAccountProviderAsync(winrt::hstring const& id, winrt::hstring const& authority) const
            {
                return g_real.FindAccountProviderAsync(id, authority);
            }

        private:
            static wf::IAsyncOperation<wac::WebTokenRequestResult> Cancelled(wac::WebTokenRequest request)
            {
                static std::atomic<int> logged{ 0 };
                if (logged++ < 5)
                {
                    winrt::hstring provider;
                    try { provider = request.WebAccountProvider().Id(); } catch (...) {}
                    Log(L"signin: Windows sign-in window for '%s' not shown (answered as closed by the player)", provider.c_str());
                }
                co_return winrt::make<CancelledResult>().as<wac::WebTokenRequestResult>();
            }
        };
    }

    bool IsSignInManager(std::wstring_view cls, REFIID iid)
    {
        return cls == L"Windows.Security.Authentication.Web.Core.WebAuthenticationCoreManager" &&
            (winrt::guid(iid) == winrt::guid_of<wac::IWebAuthenticationCoreManagerStatics>() || winrt::guid(iid) == winrt::guid_of<wf::IActivationFactory>());
    }

    HRESULT SignInManagerFactory(HRESULT (WINAPI* real)(HSTRING, REFIID, void**), HSTRING classId, REFIID iid, void** factory)
    {
        static winrt::com_ptr<IUnknown> ours = [&]
        {
            winrt::check_hresult(real(classId, winrt::guid_of<wac::IWebAuthenticationCoreManagerStatics>(), winrt::put_abi(g_real)));
            winrt::com_ptr<IUnknown> made;
            made.attach(static_cast<IUnknown*>(winrt::detach_abi(winrt::make<Statics>())));
            return made;
        }();
        return ours->QueryInterface(iid, factory);
    }
}
