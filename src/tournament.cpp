#include "pch.h"
#include "tournament.h"
#include "log.h"
#include <thread>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

namespace pdnet::tournament
{
    namespace
    {
        // Next to the mod catalog (pdlaunch's kModListUrl): written and deleted only by the leaderboard admin tool.
        const wchar_t* kHost = L"raw.githubusercontent.com";
        const wchar_t* kPath = L"/SnowRyze/Phantom-Dust-Rebirth/mod-catalog/tournament.txt";

        std::mutex g_lock;
        bool g_active = false;
        std::string g_name;

        // HTTP status (0: not reached) and body.
        DWORD Get(std::string& body)
        {
            DWORD status = 0;
            HINTERNET session = WinHttpOpen(L"pdnet/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
            if (session) WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
            HINTERNET connect = session ? WinHttpConnect(session, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
            HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", kPath, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
            if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr))
            {
                DWORD size = sizeof(status);
                WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
                char buf[2048];
                for (DWORD got = 0; body.size() < 16384 && WinHttpReadData(request, buf, sizeof(buf), &got) && got;) body.append(buf, got);
            }
            if (request) WinHttpCloseHandle(request);
            if (connect) WinHttpCloseHandle(connect);
            if (session) WinHttpCloseHandle(session);
            return status;
        }

        void Check()
        {
            std::string body;
            DWORD status = Get(body);
            bool active;
            std::string name;
            if (status == 200)
            {
                active = true;
                size_t at = 0;
                while (at < body.size())
                {
                    size_t end = body.find('\n', at);
                    std::string line = body.substr(at, end == std::string::npos ? std::string::npos : end - at);
                    at = end == std::string::npos ? body.size() : end + 1;
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                    if (line.rfind("name=", 0) == 0) name = line.substr(5, 48);
                }
            }
            else if (status == 404) active = false; // no tournament
            else
            {
                static int told = 0;
                if (told++ < 3) Log(L"tournament: tournament.txt not read (HTTP %lu) - kept as it was", status);
                return; // not reached: keep what was known
            }
            std::lock_guard guard(g_lock);
            if (active != g_active || name != g_name)
                Log(L"tournament: %s%S%s", active ? L"on - " : L"off (no tournament.txt)", active ? (name.empty() ? "(no name)" : name.c_str()) : "",
                    active ? L": the Rating option offers Tournament, the Scoreboard lists its board" : L"");
            g_active = active;
            g_name = active ? name : std::string();
        }
    }

    void Start()
    {
        static std::atomic<bool> started{ false };
        if (started.exchange(true)) return;
        std::thread([]
        {
            for (;;)
            {
                Check();
                Sleep(2 * 60 * 1000);
            }
        }).detach();
    }

    bool Active()
    {
        std::lock_guard guard(g_lock);
        return g_active;
    }

    std::string Name()
    {
        std::lock_guard guard(g_lock);
        return g_name;
    }
}
