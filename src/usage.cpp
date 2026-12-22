#include "pch.h"
#include "usage.h"
#include "config.h"
#include "discord.h"
#include "eos.h"
#include "log.h"
#include "scores.h"
#include "tournament.h"
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>
#include <winrt/Windows.Data.Json.h>

namespace pdnet::usage
{
    namespace
    {
        constexpr const char* kHeader = "tournament,time_utc,player,mode,movement,character,schools,skill_id,skill,skill_school,in_arsenal,times_used\r\n";

        std::mutex g_fileLock; // one match at a time

        std::string Csv(const std::string& s)
        {
            // A leading = + - @ would be a formula in a spreadsheet (player and tournament names are free text).
            std::string out = !s.empty() && strchr("=+-@", s[0]) ? "'" : "";
            for (char c : s)
            {
                if (c == '"') out += '"';
                out += c == '\r' || c == '\n' ? ' ' : c;
            }
            return out.find_first_of(",\"") == std::string::npos ? out : "\"" + out + "\"";
        }

        std::string ReadAll(const std::wstring& path)
        {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }

        // Posts the file, or puts it in place of the one in this player's message. Returns the HTTP status.
        DWORD Send(const std::string& player, const std::string& csv, std::string& message)
        {
            const std::wstring& url = GetConfig().logWebhook;
            std::string text = "Tournament usage data: " + discord::Name(player);
            DWORD status = 0;
            if (!message.empty())
            {
                status = discord::PutFile(url, message, text, "tournament-usage.csv", csv, nullptr);
                if (status != 404) return status;
                message.clear(); // deleted on Discord: a new one
            }
            std::string response;
            status = discord::PutFile(url, "", text, "tournament-usage.csv", csv, &response);
            winrt::Windows::Data::Json::JsonObject posted{ nullptr };
            if (status >= 200 && status < 300 && winrt::Windows::Data::Json::JsonObject::TryParse(winrt::to_hstring(response), posted))
                message = winrt::to_string(posted.GetNamedString(L"id", L""));
            return status;
        }

        void Work(const Match& m, const std::string& tournamentName, const SYSTEMTIME& t)
        {
            std::lock_guard guard(g_fileLock);
            std::wstring dir = LocalStatePath() + L"\\pdnet";
            CreateDirectoryW(dir.c_str(), nullptr);
            std::wstring file = dir + L"\\tournament-usage.csv", idFile = dir + L"\\tournament-usage.id";

            std::set<std::string> schools;
            for (auto& s : m.skills) if (s.inArsenal > 0 && !s.school.empty()) schools.insert(s.school);
            std::string schoolList;
            for (auto& s : schools) schoolList += (schoolList.empty() ? "" : " + ") + s;
            char when[32];
            sprintf_s(when, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            std::string player = winrt::to_string(eos::DisplayName());
            std::string start = Csv(tournamentName) + "," + when + "," + Csv(player) + "," + Csv(m.mode) + "," + Csv(m.movement) + "," + Csv(m.character) + "," + Csv(schoolList) + ",";
            std::string csv = ReadAll(file);
            if (csv.empty()) csv = kHeader;
            for (auto& s : m.skills)
                csv += start + std::to_string(s.id) + "," + Csv(s.name) + "," + Csv(s.school) + "," + std::to_string(s.inArsenal) + "," + std::to_string(s.used) + "\r\n";
            {
                std::ofstream out(file, std::ios::binary | std::ios::trunc);
                out << csv;
                if (!out.flush()) Log(L"usage: tournament-usage.csv not written");
            }

            if (GetConfig().logWebhook.empty())
            {
                Log(L"usage: match kept in tournament-usage.csv, not sent (no log_webhook)");
                return;
            }
            std::string before = ReadAll(idFile), message = before;
            DWORD status = 0;
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                if (attempt) Sleep(15000);
                status = Send(player, csv, message);
                if (status >= 200 && status < 300) break;
            }
            bool ok = status >= 200 && status < 300 && !message.empty();
            Log(L"usage: tournament match (%zu skills) %s (HTTP %lu)", m.skills.size(), ok ? L"sent" : L"NOT sent - goes with the next one", status);
            if (!ok) return;
            if (message != before)
            {
                std::ofstream out(idFile, std::ios::binary | std::ios::trunc);
                out << message;
            }
            scores::SendUsageMessage(std::strtoull(message.c_str(), nullptr, 10)); // each time: an earlier one may have failed
        }
    }

    void Record(Match match)
    {
        SYSTEMTIME now;
        GetSystemTime(&now);
        std::thread([match = std::move(match), name = tournament::Name(), now]
        {
            try { Work(match, name, now); }
            catch (...) { Log(L"usage: tournament match not recorded (exception)"); }
        }).detach();
    }
}
