#include "pch.h"
#include "p2p.h"
#include "film.h"
#include "gamepatches.h"
#include "config.h"
#include "eos.h"
#include "log.h"
#include <algorithm>

#ifdef PDNET_NO_EOS

namespace pdnet::p2p
{
    bool Enabled() { return false; }
    void Start(std::function<void(const net::Message&)>) {}
    void SendControl(const std::string&, net::MsgType, uint32_t, const std::vector<uint8_t>&) {}
    bool Request(const std::string&, net::MsgType, const std::vector<uint8_t>&, uint32_t, net::Message&) { return false; }
    int Ping(const std::string&, uint32_t, std::vector<uint8_t>*) { return -1; }
    void ExpectMembers(const std::vector<std::string>&) {}
    uint16_t OpenLink(const std::string&, bool) { return 0; }
    void CloseLink(const std::string&) {}
    void SendLook(int, float) {}
    void SendCapsule(const std::vector<uint8_t>&) {}
    bool HasLink(const std::string&) { return false; }
    void DropAll(const char*) {}
}

#else

#include "eossdk.h"
#include "detour.h"
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")
#include <condition_variable>
#include <deque>
#include <thread>

namespace pdnet
{
    std::vector<uint8_t> PublishedPayload(); // sda.cpp: the QoS payload pongs carry
}

namespace pdnet::p2p
{
    namespace
    {
        using namespace eossdk;
        constexpr uint8_t kControl = 0, kGame = 1, kPing = 2, kLook = 3, kDetour = 4;

        struct Outgoing
        {
            std::string peer;
            uint8_t channel;
            std::vector<uint8_t> data;
        };

        struct Pending
        {
            winrt::handle event{ CreateEventW(nullptr, TRUE, FALSE, nullptr) };
            net::Message reply;
        };

        // A peer reached over EOS: the in-process UDP socket the game talks to, plus traffic and ping statistics.
        struct Link
        {
            std::string peer;
            SOCKET socket = INVALID_SOCKET;
            uint16_t port = 0;
            std::atomic<bool> closing{ false };
            std::atomic<uint64_t> outPackets{ 0 }, outBytes{ 0 }, inPackets{ 0 }, inBytes{ 0 }, oversize{ 0 };
            // ping window (monitor thread only)
            std::vector<int> rtts;
            int pingsSent = 0;
            int silentReports = 0; // reports in a row with game packets in but none out
            // Joining (OpenLink holdForGame): the host's game packets are held until this PC's game has sent its first
            // packet on the link, or kHoldMs have passed (see HoldOrDeliver).
            std::atomic<bool> holding{ false };
            ULONGLONG openedAt = 0;
            std::mutex heldLock;
            std::deque<std::vector<uint8_t>> held;

            // Detour (DetourLoop): when this player and I stop hearing each other, our game packets also go through a
            // third player.
            std::atomic<ULONGLONG> heardAt{ 0 };  // a packet came straight from this player
            std::atomic<ULONGLONG> helloAt{ 0 };  // their last hello: they take numbered packets, and pass detours on
            uint32_t epoch = net::NewNonce();     // of this link's numbers
            std::atomic<uint64_t> byDetour{ 0 };  // packets that came only through a third player
            std::mutex sendLock;                  // below
            uint32_t number = 0;
            std::deque<std::pair<ULONGLONG, std::vector<uint8_t>>> recent; // the last seconds' numbered packets
            std::vector<std::string> through;     // the players the detour goes through; empty: none
            std::mutex seenLock;
            detour::Seen seen;
            std::map<std::string, uint32_t> theirHeard; // their last hello: ms since they heard each player (under seenLock)
            // DetourLoop's own
            bool quiet = false;
            ULONGLONG quietSince = 0, fineSince = 0;
            bool noWayLogged = false;
        };
        constexpr ULONGLONG kQuietMs = 700, kFineMs = 3000, kRecentMs = 4000, kHelloFreshMs = 3000;
        constexpr ULONGLONG kHoldMs = 1500;
        constexpr size_t kHeldMax = 256;

        std::function<void(const net::Message&)> g_onControl;

        std::mutex g_lock; // links, pending, path types
        std::map<std::string, std::shared_ptr<Link>> g_links;
        std::map<uint32_t, std::shared_ptr<Pending>> g_pending;
        std::map<std::string, std::wstring> g_paths; // peer -> "direct" / "relayed"
        // Connections the other side closed or lost, for AwaitPlayer. `renewed`: a new one has been asked for or made since.
        struct Closed
        {
            ULONGLONG at;
            bool renewed;
        };
        std::map<std::string, Closed> g_closed;
        // Game packets from a peer whose link isn't open yet: the other side's game can start sending as soon as it
        // accepts the connection, before our CONNECT answer arrives (over a relay, unreliable packets can overtake it).
        // Kept a few seconds and handed to the game when the link opens.
        struct Early
        {
            ULONGLONG at;
            std::vector<uint8_t> data;
        };
        std::map<std::string, std::deque<Early>> g_early;
        constexpr size_t kEarlyMax = 64;
        constexpr ULONGLONG kEarlyMs = 3000;

        std::mutex g_outLock;
        std::deque<Outgoing> g_out;
        std::vector<std::string> g_accept; // players to accept connections from ahead of their request (Expect; under g_outLock)
        // Players whose direct connection gets no answer, to reconnect over Epic's relays (NoAnswer; under g_outLock).
        std::vector<std::string> g_reroute;
        bool g_relayWanted = false; // relays on without remaking a connection (NoAnswer, the higher-id PC; under g_outLock)
        std::vector<std::string> g_drop; // peers whose EOS connection DropAll closes (under g_outLock)
        bool g_relayForced = false; // EOS thread only
        // DropAll (a lobby left or a new search): relays go back to p2p_relay=allow once the old connections are closed
        // (under g_outLock). Until 2026-11-29 a forced relay stayed for the rest of the game run, and in Experimental 215
        // runs every later connection to some players was relayed and carried nothing until both games restarted.
        bool g_relayReset = false;

        std::mutex g_dispatchLock;
        std::condition_variable g_dispatchWake;
        std::deque<net::Message> g_dispatch;

        std::string Narrow(const Api& api, EOS_ProductUserId id)
        {
            char buf[EOS_PRODUCTUSERID_MAX_LENGTH + 1] = {};
            int32_t len = sizeof(buf);
            return id && api.EOS_ProductUserId_ToString(id, buf, &len) == EOS_EResult::EOS_Success ? std::string(buf) : std::string();
        }

        const EOS_P2P_SocketId* Socket()
        {
            static EOS_P2P_SocketId id = []
            {
                EOS_P2P_SocketId s{};
                s.ApiVersion = EOS_P2P_SOCKETID_API_LATEST;
                strcpy_s(s.SocketName, "PDNET");
                return s;
            }();
            return &id;
        }

        void Queue(Outgoing out)
        {
            {
                std::lock_guard guard(g_outLock);
                g_out.push_back(std::move(out));
            }
            eos::Wake();
        }

        sockaddr_in6 GameAddress()
        {
            return net::GameSockAddr(net::InterfaceIp(), GetConfig().gamePort);
        }

        // Link socket -> the game's own socket.
        void ToGame(Link& link, const uint8_t* data, uint32_t bytes)
        {
            auto to = GameAddress();
            if (sendto(link.socket, reinterpret_cast<const char*>(data), static_cast<int>(bytes), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == SOCKET_ERROR)
            {
                static std::atomic<int> failures{ 0 };
                if (failures++ < 10) Log(L"p2p: handing a packet from %S to the game failed (%d)", link.peer.substr(0, 8).c_str(), WSAGetLastError());
            }
        }

        // Joins between two PCs on one network (a Windows PC and the Flatpak on Fedora, 2026-11-13) failed on every
        // direct EOS link and worked through Epic's relay: the host's game packets went through (69 in) but the joiner's
        // game hardly answered (9 out) and gave up after 5 s (menus 84 / 53). The game's receive loop (FUN_140029330)
        // stops for good when a packet comes from a peer whose connection it knows but hasn't set up yet (state 0/1;
        // early history, 6a), and on a fast direct link the host's first packets - and those kept from before the
        // link opened - reached the joiner's game in that moment. So on a joiner's link they wait for the game's own
        // first packet on it (by then its side is set up), or kHoldMs.
        void ReleaseHeld(Link& link, const wchar_t* why)
        {
            std::deque<std::vector<uint8_t>> held;
            {
                std::lock_guard guard(link.heldLock);
                if (!link.holding.exchange(false)) return;
                held.swap(link.held);
            }
            for (auto& data : held) ToGame(link, data.data(), static_cast<uint32_t>(data.size()));
            Log(L"p2p: %S's game packets go to the game now (%s; %zu held)", link.peer.substr(0, 8).c_str(), why, held.size());
        }

        void HoldOrDeliver(Link& link, const uint8_t* data, uint32_t bytes)
        {
            if (link.holding)
            {
                if (GetTickCount64() - link.openedAt > kHoldMs) ReleaseHeld(link, L"waited 1.5 s");
                else
                {
                    std::lock_guard guard(link.heldLock);
                    if (link.holding)
                    {
                        if (link.held.size() >= kHeldMax) link.held.pop_front();
                        link.held.emplace_back(data, data + bytes);
                        return;
                    }
                }
            }
            ToGame(link, data, bytes);
        }

        // A game packet to this link's player: numbered when the player's pdnet knows detours (their hello has come), and
        // also through the detour while there is one.
        void SendGame(Link& link, const uint8_t* data, size_t size)
        {
            if (!link.helloAt || size + detour::kDetourHeader > EOS_P2P_MAX_PACKET_SIZE)
            {
                Queue({ link.peer, kGame, std::vector<uint8_t>(data, data + size) });
                return;
            }
            std::vector<uint8_t> packet;
            std::vector<std::string> through;
            {
                std::lock_guard guard(link.sendLock);
                packet = detour::MakeDirect(link.epoch, ++link.number, data, size);
                ULONGLONG now = GetTickCount64();
                link.recent.push_back({ now, packet });
                while (!link.recent.empty() && now - link.recent.front().first > kRecentMs) link.recent.pop_front();
                through = link.through;
            }
            if (!through.empty())
            {
                static const detour::Id me = detour::ToId(winrt::to_string(eos::LocalUserId()));
                detour::Id to = detour::ToId(link.peer);
                if (me.size() == 16 && to.size() == 16)
                    for (auto& helper : through) Queue({ helper, kDetour, detour::MakeDetour(to, me, packet) });
            }
            Queue({ link.peer, kDetour, std::move(packet) });
        }

        // Cross lag and lag for everyone (2026-11-23, relic0 / Snow / Nui / SnowRyze): Snow's connections to relic0 and to
        // Nui broke down for half a minute while both had a perfect one to the host all along. Each game needs every
        // other player's packets, so one broken pair stalled all four players, and after 20 s the two dropped each
        // other and played on apart. Now every PC says hello to its links four times a second, with how long ago it
        // heard each of the others. A player not heard straight for kQuietMs - or who says they haven't heard this PC -
        // gets every game packet a second time through the players that both hear (and the last seconds' packets once
        // more); the packets are numbered, so each reaches the game once. Both PCs and the one between need this build.
        void DetourLoop()
        {
            for (;;)
            {
                Sleep(250);
                std::vector<std::shared_ptr<Link>> links;
                {
                    std::lock_guard guard(g_lock);
                    for (auto& [peer, link] : g_links) links.push_back(link);
                }
                if (links.empty()) continue;
                std::string meText = winrt::to_string(eos::LocalUserId());
                detour::Id me = detour::ToId(meText);
                if (me.size() != 16) continue;
                for (auto& c : meText) c = static_cast<char>(tolower(c));
                ULONGLONG now = GetTickCount64();
                auto age = [&](Link& link) { ULONGLONG at = (std::max)(link.heardAt.load(), link.openedAt); return at < now ? now - at : 0; };

                std::vector<std::pair<detour::Id, uint32_t>> heard;
                for (auto& link : links) heard.push_back({ detour::ToId(link->peer), static_cast<uint32_t>((std::min)(age(*link), ULONGLONG(65535))) });
                auto hello = detour::MakeHello(heard);
                for (auto& link : links) Queue({ link->peer, kDetour, hello });

                for (auto& link : links)
                {
                    bool known = link->helloAt != 0;
                    bool quiet = age(*link) > kQuietMs;
                    if (known && !quiet && now - link->helloAt < 2000)
                    {
                        std::lock_guard guard(link->seenLock);
                        if (auto it = link->theirHeard.find(meText); it != link->theirHeard.end() && it->second > kQuietMs) quiet = true; // they don't hear me
                    }
                    if (!known) quiet = false; // an older pdnet, or still connecting
                    if (quiet) link->fineSince = 0;
                    else if (!link->fineSince) link->fineSince = now;
                    bool ended = link->quiet && !quiet && now - link->fineSince >= kFineMs;

                    std::vector<std::string> through;
                    if (quiet || (link->quiet && !ended))
                        for (auto& helper : links)
                        {
                            if (helper == link || !helper->helloAt || now - helper->helloAt > kHelloFreshMs || age(*helper) > kQuietMs) continue;
                            std::lock_guard guard(helper->seenLock);
                            auto them = helper->theirHeard.find(link->peer);
                            auto mine = helper->theirHeard.find(meText);
                            if (them == helper->theirHeard.end() || them->second > kQuietMs) continue; // the helper doesn't hear them
                            if (mine != helper->theirHeard.end() && mine->second > kQuietMs) continue; // or me
                            through.push_back(helper->peer);
                        }

                    size_t again = 0;
                    bool began = quiet && !link->quiet, newWay = false;
                    {
                        std::lock_guard guard(link->sendLock);
                        for (auto& helper : through)
                            if (std::find(link->through.begin(), link->through.end(), helper) == link->through.end())
                            {
                                newWay = true;
                                detour::Id to = detour::ToId(link->peer);
                                if (to.size() != 16) continue;
                                for (auto& [at, packet] : link->recent)
                                    if (now - at <= kRecentMs) { Queue({ helper, kDetour, detour::MakeDetour(to, me, packet) }); ++again; }
                            }
                        link->through = through;
                    }
                    if (began)
                    {
                        link->quiet = true;
                        link->quietSince = now;
                        link->noWayLogged = false;
                        link->byDetour = 0;
                    }
                    if (newWay)
                    {
                        std::string names;
                        for (auto& helper : through) names += (names.empty() ? "" : ", ") + helper.substr(0, 8);
                        Log(L"p2p: %S and this PC don't hear each other (%llu ms) - game packets also go through %S (%zu sent again)", link->peer.substr(0, 8).c_str(), age(*link), names.c_str(), again);
                    }
                    else if (link->quiet && !ended && through.empty() && !link->noWayLogged && now - link->quietSince > 1000)
                    {
                        link->noWayLogged = true;
                        Log(L"p2p: %S and this PC don't hear each other, and no other player hears both - waiting for EOS", link->peer.substr(0, 8).c_str());
                    }
                    if (ended)
                    {
                        Log(L"p2p: %S is heard straight again after %.1f s; %llu of their packets came only through another player", link->peer.substr(0, 8).c_str(),
                            (link->fineSince - link->quietSince) / 1000.0, link->byDetour.exchange(0));
                        link->quiet = false;
                    }
                }
            }
        }

        // Game -> link socket -> EOS.
        void LinkReader(std::shared_ptr<Link> link)
        {
            std::vector<uint8_t> buf(64 * 1024);
            while (!link->closing)
            {
                sockaddr_in6 from{};
                int fromLen = sizeof(from);
                int n = recvfrom(link->socket, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
                if (n == SOCKET_ERROR)
                {
                    int err = WSAGetLastError();
                    if (err == WSAETIMEDOUT || err == WSAECONNRESET)
                    {
                        if (link->holding && GetTickCount64() - link->openedAt > kHoldMs) ReleaseHeld(*link, L"waited 1.5 s");
                        continue;
                    }
                    if (!link->closing) Log(L"p2p: link to %S stopped receiving (%d)", link->peer.substr(0, 8).c_str(), err);
                    return;
                }
                if (n > EOS_P2P_MAX_PACKET_SIZE)
                {
                    if (link->oversize++ < 5) Log(L"p2p: game datagram of %d bytes is over the EOS limit (%d), dropped", n, EOS_P2P_MAX_PACKET_SIZE);
                    continue;
                }
                link->outPackets++;
                link->outBytes += n;
                film::Packet(true, link->peer, buf.data(), static_cast<size_t>(n)); // Theatre films
                SendGame(*link, buf.data(), static_cast<size_t>(n));
                if (link->holding) ReleaseHeld(*link, L"this PC's game sent its first packet");
            }
        }

        // A player didn't answer. EOS can report a "direct" connection that carries nothing (2026-10-29: one pair of PCs
        // never got a packet through, while forcing the relay on works). With p2p_relay=allow, this switches EOS to
        // relays only until the lobby is left (DropAll; for the rest of the game run until 2026-11-29) and reconnects that player through them (done on the EOS thread,
        // in Pump: relay settings only reach a connection when it is made again). Once per player per minute.
        //
        // Only one of the two PCs remakes the connection: the one with the lower EOS product user id. Both used to do it
        // at about the same time (each side's own check fires within seconds of the other's), the two remakes collided
        // (EOS: "connection candidate address for unknown session id"), and both sides then showed a relayed connection
        // that carried nothing, for good (2026-11-10, Risryn joining Bosharoo: every later join failed). The other PC
        // switches to relays and waits for the new connection; if a minute later it is still asked to (the lower one
        // may run an older pdnet), it remakes the connection itself.
        // `deadRelay`: the connection is already relayed but answers nothing (Monitor): it is remade the same way. Before,
        // a relayed connection was never remade, so a dead one stayed dead.
        // A new player's first connection counts too (Expect's ping, a join request): when both PCs open it at once,
        // EOS can end up with a relayed connection that carries nothing ("Ignoring IncomingAnswer due to being in the
        // incorrect local state"). It used to stay that way until the other PC's 20 s ping check remade it, and the
        // joiner had given up by then (2026-12-20, Stable 17.0.17: 3 players answered a join after 5, 21 and 35 s).
        //
        // The other PC is left to remake it once per incident: a later call (the rate limit lets one through a minute
        // on) remakes it from this side. Before, this PC deferred only the first time in the whole game run, so later
        // lobbies had both PCs remaking at once again.
        void NoAnswer(const std::string& peer, const wchar_t* what, bool deadRelay = false)
        {
            if (_wcsicmp(GetConfig().p2pRelay.c_str(), L"allow") != 0) return;
            if (!deadRelay)
            {
                std::lock_guard guard(g_lock);
                if (auto it = g_paths.find(peer); it != g_paths.end() && it->second.rfind(L"relayed", 0) == 0) return;
            }
            static std::mutex lock;
            static std::map<std::string, ULONGLONG> last;
            static std::map<std::string, ULONGLONG> deferred; // when this PC last left the remake to the other one
            bool remake = true;
            {
                std::lock_guard guard(lock);
                ULONGLONG& at = last[peer];
                if (at && GetTickCount64() - at < 60000) return;
                at = GetTickCount64();
                std::string me = winrt::to_string(eos::LocalUserId());
                ULONGLONG& left = deferred[peer];
                if (!me.empty() && _stricmp(me.c_str(), peer.c_str()) > 0 && (!left || at - left > 120000))
                {
                    left = at;
                    remake = false;
                }
            }
            if (!remake)
            {
                // Nothing is changed here, not even this PC's relay setting: switching it while the other PC remade the
                // connection made EOS drop that connection on this side ("Modifying the configuration in an unsupported
                // way", closed, then "dropping ... from unknown peer"), and EOS's signalling only recovered after its own
                // 30 s timeout: the joiner's game had given up by then (2026-11-10, Experimental 139, Bosharoo / Risryn).
                Log(L"p2p: %S %s - leaving it to the other PC (lower id), which remakes the connection through the relay", peer.substr(0, 8).c_str(), what);
                return;
            }
            Log(L"p2p: %S %s - reconnecting through Epic's relay", peer.substr(0, 8).c_str(), what);
            {
                std::lock_guard guard(g_outLock);
                g_reroute.push_back(peer);
            }
            eos::Wake();
        }

        void Complete(net::Message&& m)
        {
            std::shared_ptr<Pending> pending;
            {
                std::lock_guard guard(g_lock);
                if (auto it = g_pending.find(m.nonce); it != g_pending.end()) pending = it->second;
                if (pending) pending->reply = std::move(m);
            }
            if (pending) SetEvent(pending->event.get());
            else if (m.type == net::MsgType::Ack) Log(L"p2p: answer %u from %S matches no waiting request (late or repeated)", m.nonce, m.peer.substr(0, 8).c_str());
        }

        void Dispatch(net::Message&& m)
        {
            {
                std::lock_guard guard(g_dispatchLock);
                g_dispatch.push_back(std::move(m));
            }
            g_dispatchWake.notify_one();
        }

        void Dispatcher()
        {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            for (;;)
            {
                net::Message m;
                {
                    std::unique_lock guard(g_dispatchLock);
                    g_dispatchWake.wait(guard, [] { return !g_dispatch.empty(); });
                    m = std::move(g_dispatch.front());
                    g_dispatch.pop_front();
                }
                size_t waiting = 0;
                {
                    std::lock_guard guard(g_dispatchLock);
                    waiting = g_dispatch.size();
                }
                if (waiting > 4) Log(L"p2p: %zu control message(s) still waiting to be handled", waiting);
                auto start = GetTickCount64();
                try { if (g_onControl) g_onControl(m); }
                catch (...) { Log(L"p2p: control handler threw 0x%08X", winrt::to_hresult()); }
                if (auto took = GetTickCount64() - start; took > 1000)
                    Log(L"p2p: handling a type %d message from %S took %llu ms", static_cast<int>(m.type), m.peer.substr(0, 8).c_str(), took);
            }
        }

        // ---- EOS thread ----

        void EOS_CALL OnRequest(const EOS_P2P_OnIncomingConnectionRequestInfo* info)
        {
            const Api& api = *Load(ModuleDir());
            EOS_P2P_AcceptConnectionOptions o{ EOS_P2P_ACCEPTCONNECTION_API_LATEST, info->LocalUserId, info->RemoteUserId, Socket() };
            EOS_EResult r = api.EOS_P2P_AcceptConnection(api.EOS_Platform_GetP2PInterface(static_cast<EOS_HPlatform>(info->ClientData)), &o);
            Log(L"p2p: connection request from %S -> %s", Narrow(api, info->RemoteUserId).substr(0, 8).c_str(), r == EOS_EResult::EOS_Success ? L"accepted" : Result(api, r).c_str());
            std::lock_guard guard(g_lock);
            if (auto it = g_closed.find(Narrow(api, info->RemoteUserId)); it != g_closed.end()) it->second.renewed = true;
        }

        void EOS_CALL OnEstablished(const EOS_P2P_OnPeerConnectionEstablishedInfo* info)
        {
            const Api& api = *Load(ModuleDir());
            std::string peer = Narrow(api, info->RemoteUserId);
            const wchar_t* path = info->NetworkType == EOS_ENetworkConnectionType::EOS_NCT_DirectConnection ? L"direct"
                                : info->NetworkType == EOS_ENetworkConnectionType::EOS_NCT_RelayedConnection ? L"relayed (Epic relay)" : L"none";
            {
                std::lock_guard guard(g_lock);
                g_paths[peer] = path;
                if (auto it = g_closed.find(peer); it != g_closed.end()) it->second.renewed = true;
            }
            Log(L"p2p: %s to %S: %s", info->ConnectionType == EOS_EConnectionEstablishedType::EOS_CET_Reconnection ? L"reconnected" : L"connected", peer.substr(0, 8).c_str(), path);
        }

        void EOS_CALL OnInterrupted(const EOS_P2P_OnPeerConnectionInterruptedInfo* info)
        {
            Log(L"p2p: connection to %S interrupted (EOS is trying to restore it)", Narrow(*Load(ModuleDir()), info->RemoteUserId).substr(0, 8).c_str());
        }

        void EOS_CALL OnClosed(const EOS_P2P_OnRemoteConnectionClosedInfo* info)
        {
            const Api& api = *Load(ModuleDir());
            std::string peer = Narrow(api, info->RemoteUserId);
            {
                std::lock_guard guard(g_lock);
                g_paths.erase(peer);
                if (info->Reason != EOS_EConnectionClosedReason::EOS_CCR_ClosedByLocalUser) g_closed[peer] = { GetTickCount64(), false };
            }
            Log(L"p2p: connection to %S closed (reason %d)", peer.substr(0, 8).c_str(), static_cast<int>(info->Reason));
        }

        void Init(const Api& api, EOS_HPlatform platform, EOS_HP2P p2p, EOS_ProductUserId me)
        {
            EOS_P2P_AddNotifyPeerConnectionRequestOptions req{ EOS_P2P_ADDNOTIFYPEERCONNECTIONREQUEST_API_LATEST, me, Socket() };
            api.EOS_P2P_AddNotifyPeerConnectionRequest(p2p, &req, platform, OnRequest);
            EOS_P2P_AddNotifyPeerConnectionEstablishedOptions est{ EOS_P2P_ADDNOTIFYPEERCONNECTIONESTABLISHED_API_LATEST, me, Socket() };
            api.EOS_P2P_AddNotifyPeerConnectionEstablished(p2p, &est, nullptr, OnEstablished);
            EOS_P2P_AddNotifyPeerConnectionInterruptedOptions intr{ EOS_P2P_ADDNOTIFYPEERCONNECTIONINTERRUPTED_API_LATEST, me, Socket() };
            api.EOS_P2P_AddNotifyPeerConnectionInterrupted(p2p, &intr, nullptr, OnInterrupted);
            EOS_P2P_AddNotifyPeerConnectionClosedOptions closed{ EOS_P2P_ADDNOTIFYPEERCONNECTIONCLOSED_API_LATEST, me, Socket() };
            api.EOS_P2P_AddNotifyPeerConnectionClosed(p2p, &closed, nullptr, OnClosed);

            const std::wstring& relay = GetConfig().p2pRelay;
            EOS_P2P_SetRelayControlOptions rc{ EOS_P2P_SETRELAYCONTROL_API_LATEST,
                _wcsicmp(relay.c_str(), L"force") == 0 ? EOS_ERelayControl::EOS_RC_ForceRelays
                : _wcsicmp(relay.c_str(), L"off") == 0 ? EOS_ERelayControl::EOS_RC_NoRelays : EOS_ERelayControl::EOS_RC_AllowRelays };
            api.EOS_P2P_SetRelayControl(p2p, &rc);

            EOS_P2P_GetNATTypeOptions nat{ EOS_P2P_GETNATTYPE_API_LATEST };
            EOS_ENATType type = EOS_ENATType::EOS_NAT_Unknown;
            api.EOS_P2P_GetNATType(p2p, &nat, &type);
            static const wchar_t* names[] = { L"unknown (not queried yet)", L"open", L"moderate", L"strict" };
            Log(L"p2p: ready (relays %s, NAT %s, game packets %s)", relay.c_str(), names[static_cast<int>(type) & 3],
                GetConfig().p2pGameReliable ? L"reliable" : L"unreliable");
        }

        void Pump(void* platformPtr)
        {
            if (!eos::SignedIn()) return;
            const Api* sdk = Load(ModuleDir());
            if (!sdk) return;
            const Api& api = *sdk;
            auto platform = static_cast<EOS_HPlatform>(platformPtr);
            EOS_HP2P p2p = api.EOS_Platform_GetP2PInterface(platform);

            static std::string meText;
            static EOS_ProductUserId me = nullptr;
            static bool initialized = false;
            std::string current = winrt::to_string(eos::LocalUserId());
            if (current != meText)
            {
                meText = current;
                me = api.EOS_ProductUserId_FromString(meText.c_str());
                initialized = false;
            }
            if (!me) return;
            if (!initialized)
            {
                Init(api, platform, p2p, me);
                initialized = true;
            }

            // Send everything queued (after accepting the players Expect named).
            std::deque<Outgoing> out;
            std::vector<std::string> accept, reroute, drop;
            bool relayWanted = false, relayReset = false;
            {
                std::lock_guard guard(g_outLock);
                std::swap(relayReset, g_relayReset);
                drop.swap(g_drop);
                out.swap(g_out);
                accept.swap(g_accept);
                reroute.swap(g_reroute);
                std::swap(relayWanted, g_relayWanted);
            }
            if ((!reroute.empty() || relayWanted) && !g_relayForced)
            {
                EOS_P2P_SetRelayControlOptions rc{ EOS_P2P_SETRELAYCONTROL_API_LATEST, EOS_ERelayControl::EOS_RC_ForceRelays };
                EOS_EResult r = api.EOS_P2P_SetRelayControl(p2p, &rc);
                g_relayForced = r == EOS_EResult::EOS_Success;
                Log(L"p2p: relays forced until this lobby is left%s", g_relayForced ? L"" : (L" - failed: " + Result(api, r)).c_str());
            }
            for (auto& peer : drop)
            {
                EOS_P2P_CloseConnectionOptions c{ EOS_P2P_CLOSECONNECTION_API_LATEST, me, api.EOS_ProductUserId_FromString(peer.c_str()), Socket() };
                EOS_EResult r = api.EOS_P2P_CloseConnection(p2p, &c);
                {
                    std::lock_guard guard(g_lock);
                    g_paths.erase(peer);
                }
                Log(L"p2p: connection to %S closed (%s)", peer.substr(0, 8).c_str(), r == EOS_EResult::EOS_Success ? L"looking for a lobby" : Result(api, r).c_str());
            }
            // After the closes above, so no open connection sees the switch (EOS: "Modifying the configuration in an
            // unsupported way" when relays were forced on open connections).
            if (relayReset && g_relayForced && reroute.empty() && !relayWanted)
            {
                EOS_P2P_SetRelayControlOptions rc{ EOS_P2P_SETRELAYCONTROL_API_LATEST, EOS_ERelayControl::EOS_RC_AllowRelays };
                EOS_EResult r = api.EOS_P2P_SetRelayControl(p2p, &rc);
                if (r == EOS_EResult::EOS_Success) g_relayForced = false;
                Log(L"p2p: relays no longer forced (out of the lobby: the next connections may be direct again)%s", r == EOS_EResult::EOS_Success ? L"" : (L" - failed: " + Result(api, r)).c_str());
            }
            for (auto& peer : reroute)
            {
                EOS_ProductUserId id = api.EOS_ProductUserId_FromString(peer.c_str());
                EOS_P2P_CloseConnectionOptions c{ EOS_P2P_CLOSECONNECTION_API_LATEST, me, id, Socket() };
                api.EOS_P2P_CloseConnection(p2p, &c);
                {
                    std::lock_guard guard(g_lock);
                    g_paths.erase(peer);
                }
                EOS_P2P_AcceptConnectionOptions a{ EOS_P2P_ACCEPTCONNECTION_API_LATEST, me, id, Socket() };
                api.EOS_P2P_AcceptConnection(p2p, &a); // the next packet either way makes the connection anew
                Log(L"p2p: connection to %S closed and accepted again, to be made through the relay", peer.substr(0, 8).c_str());
            }
            for (auto& peer : accept)
            {
                EOS_P2P_AcceptConnectionOptions a{ EOS_P2P_ACCEPTCONNECTION_API_LATEST, me, api.EOS_ProductUserId_FromString(peer.c_str()), Socket() };
                EOS_EResult r = api.EOS_P2P_AcceptConnection(p2p, &a);
                Log(L"p2p: %S is in the lobby - connection accepted ahead of its request%s", peer.substr(0, 8).c_str(), r == EOS_EResult::EOS_Success ? L"" : (L" (" + Result(api, r) + L")").c_str());
            }
            for (auto& o : out)
            {
                EOS_P2P_SendPacketOptions s{};
                s.ApiVersion = EOS_P2P_SENDPACKET_API_LATEST;
                s.LocalUserId = me;
                s.RemoteUserId = api.EOS_ProductUserId_FromString(o.peer.c_str());
                s.SocketId = Socket();
                s.Channel = o.channel;
                s.DataLengthBytes = static_cast<uint32_t>(o.data.size());
                s.Data = o.data.data();
                s.bAllowDelayedDelivery = EOS_TRUE; // queue while the connection is being made
                // Game packets reliable but unordered (p2p_game_reliable, on by default): when EOS's connection is
                // interrupted for a few seconds and restored, unreliable game packets sent meanwhile were simply lost,
                // and the match (all players advance together) waited for them forever. 2026-10-31: a 4-player Tag
                // Team match froze for everyone after "connection to <peer> interrupted" on one link. Reliable, EOS
                // resends them once the connection is back: a short pause instead of a freeze. Unordered, as plain UDP
                // was for the game: no packet waits behind a lost one. Pings stay unreliable, to measure loss.
                bool capsule = o.channel == kLook && o.data.size() > 4 && memcmp(o.data.data(), "PDCC", 4) == 0; // numbered, so order doesn't matter
                s.Reliability = capsule ? EOS_EPacketReliability::EOS_PR_ReliableUnordered
                              : o.channel == kControl ? EOS_EPacketReliability::EOS_PR_ReliableOrdered
                              : (o.channel == kGame || (o.channel == kDetour && o.data.size() > 4 && o.data[4] != detour::kHello)) && GetConfig().p2pGameReliable ? EOS_EPacketReliability::EOS_PR_ReliableUnordered
                                                                                  : EOS_EPacketReliability::EOS_PR_UnreliableUnordered;
                s.bDisableAutoAcceptConnection = EOS_FALSE;
                EOS_EResult r = api.EOS_P2P_SendPacket(p2p, &s);
                static int failures = 0;
                if (r != EOS_EResult::EOS_Success && failures++ < 20) Log(L"p2p: send to %S failed: %s", o.peer.substr(0, 8).c_str(), Result(api, r).c_str());
                net::Message sent;
                if (GetConfig().p2pDebug && o.channel == kControl && net::Decode(o.data.data(), o.data.size(), sent))
                    Log(L"p2p-debug: sent type %d nonce %u (%zu bytes) to %S: %s", static_cast<int>(sent.type), sent.nonce, o.data.size(), o.peer.substr(0, 8).c_str(), Result(api, r).c_str());
            }

            // Receive everything waiting.
            uint8_t buf[EOS_P2P_MAX_PACKET_SIZE];
            for (int i = 0; i < 512; ++i)
            {
                EOS_P2P_GetNextReceivedPacketSizeOptions so{ EOS_P2P_GETNEXTRECEIVEDPACKETSIZE_API_LATEST, me, nullptr };
                uint32_t size = 0;
                if (api.EOS_P2P_GetNextReceivedPacketSize(p2p, &so, &size) != EOS_EResult::EOS_Success) break;
                EOS_P2P_ReceivePacketOptions ro{ EOS_P2P_RECEIVEPACKET_API_LATEST, me, sizeof(buf), nullptr };
                EOS_ProductUserId from = nullptr;
                EOS_P2P_SocketId socket{};
                uint8_t channel = 0;
                uint32_t bytes = 0;
                if (api.EOS_P2P_ReceivePacket(p2p, &ro, &from, &socket, &channel, buf, &bytes) != EOS_EResult::EOS_Success) break;
                std::string peer = Narrow(api, from);

                {
                    std::lock_guard guard(g_lock);
                    if (auto it = g_links.find(peer); it != g_links.end()) it->second->heardAt = GetTickCount64();
                }

                const uint8_t* game = channel == kGame ? buf : nullptr;
                uint32_t gameBytes = channel == kGame ? bytes : 0;
                if (channel == kDetour)
                {
                    detour::Packet p;
                    if (!detour::Read(buf, bytes, p)) continue;
                    if (p.type == detour::kHello)
                    {
                        std::lock_guard guard(g_lock);
                        if (auto it = g_links.find(peer); it != g_links.end())
                        {
                            it->second->helloAt = GetTickCount64();
                            std::lock_guard seen(it->second->seenLock);
                            it->second->theirHeard = std::move(p.heard);
                        }
                        continue;
                    }
                    std::shared_ptr<Link> origin;
                    if (p.type == detour::kDetour)
                    {
                        std::string self = meText;
                        for (auto& c : self) c = static_cast<char>(tolower(c));
                        std::lock_guard guard(g_lock);
                        if (p.to != self)
                        {
                            // Passed on once, and only between two players this PC is linked to.
                            if (p.from == peer && p.to != peer && g_links.count(p.from) && g_links.count(p.to))
                            {
                                std::lock_guard outGuard(g_outLock);
                                g_out.push_back({ p.to, kDetour, std::vector<uint8_t>(buf, buf + bytes) });
                            }
                            continue;
                        }
                        // For this PC: from a player it is linked to, through one it is linked to.
                        if (!g_links.count(peer)) continue;
                        auto it = g_links.find(p.from);
                        if (it == g_links.end()) continue;
                        origin = it->second;
                        peer = p.from;
                    }
                    else
                    {
                        std::lock_guard guard(g_lock);
                        if (auto it = g_links.find(peer); it != g_links.end()) origin = it->second;
                    }
                    if (origin)
                    {
                        std::lock_guard guard(origin->seenLock);
                        if (!origin->seen.First(p.epoch, p.number)) continue;
                        if (p.type == detour::kDetour) origin->byDetour++;
                    }
                    game = p.data;
                    gameBytes = static_cast<uint32_t>(p.size);
                }

                if (game)
                {
                    film::Packet(false, peer, game, gameBytes); // Theatre films
                    std::shared_ptr<Link> link;
                    {
                        std::lock_guard guard(g_lock);
                        if (auto it = g_links.find(peer); it != g_links.end()) link = it->second;
                        else
                        {
                            auto& early = g_early[peer]; // no endpoint pair for this peer yet: keep it for when there is
                            if (early.size() >= kEarlyMax) early.pop_front();
                            early.push_back({ GetTickCount64(), std::vector<uint8_t>(game, game + gameBytes) });
                        }
                    }
                    if (!link) continue;
                    link->inPackets++;
                    link->inBytes += gameBytes;
                    HoldOrDeliver(*link, game, gameBytes);
                    continue;
                }

                if (channel == kLook)
                {
                    if (bytes == 7 && memcmp(buf, "PDLK", 4) == 0 && buf[4] < 4)
                    {
                        int16_t v;
                        memcpy(&v, buf + 5, 2);
                        film::Look(buf[4], v / 30000.0f);
                    }
                    else if (bytes > 4 && memcmp(buf, "PDCC", 4) == 0) gamepatches::CapsulePacket(buf, bytes);
                    continue;
                }

                net::Message m;
                if (!net::Decode(buf, bytes, m))
                {
                    if (GetConfig().p2pDebug) Log(L"p2p-debug: %u bytes on channel %u from %S did not decode", bytes, channel, peer.substr(0, 8).c_str());
                    continue;
                }
                m.peer = peer;
                if (GetConfig().p2pDebug && channel == kControl)
                    Log(L"p2p-debug: received type %d nonce %u (%u bytes) from %S", static_cast<int>(m.type), m.nonce, bytes, peer.substr(0, 8).c_str());
                if (channel == kPing && m.type == net::MsgType::Ping)
                {
                    auto payload = PublishedPayload();
                    std::vector<uint8_t> body{ static_cast<uint8_t>(payload.size() >> 8), static_cast<uint8_t>(payload.size() & 0xff) };
                    body.insert(body.end(), payload.begin(), payload.end());
                    Queue({ peer, kPing, net::Encode(net::MsgType::Pong, m.nonce, body) });
                }
                else if (m.type == net::MsgType::Ack || m.type == net::MsgType::Pong)
                {
                    if (m.type == net::MsgType::Ack) Log(L"p2p: answer %u from %S received", m.nonce, peer.substr(0, 8).c_str());
                    Complete(std::move(m));
                }
                else
                {
                    // Join steps are logged on both sides, so a join that hangs shows where it stopped.
                    if (m.type == net::MsgType::Connect || m.type == net::MsgType::Delete)
                        Log(L"p2p: %s %u from %S received", m.type == net::MsgType::Connect ? L"join request" : L"leave notice", m.nonce, peer.substr(0, 8).c_str());
                    Dispatch(std::move(m));
                }
            }
        }

        std::shared_ptr<Pending> AddPending(uint32_t nonce)
        {
            auto p = std::make_shared<Pending>();
            std::lock_guard guard(g_lock);
            g_pending[nonce] = p;
            return p;
        }

        void RemovePending(uint32_t nonce)
        {
            std::lock_guard guard(g_lock);
            g_pending.erase(nonce);
        }

        // Pings every link every 2 s and logs its quality every 10 s.
        void Monitor()
        {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            for (int tick = 1;; ++tick)
            {
                Sleep(2000);
                std::vector<std::shared_ptr<Link>> links;
                {
                    std::lock_guard guard(g_lock);
                    for (auto& [peer, link] : g_links) links.push_back(link);
                }
                for (auto& link : links)
                {
                    link->pingsSent++;
                    int rtt = Ping(link->peer, 1500);
                    if (rtt >= 0) link->rtts.push_back(rtt);
                }
                if (tick % 5) continue;
                // The game and the links talk over this PC's network address, found once at start. If it changes (a
                // network reconnect), packets between them stop arriving; say so, since only a game restart fixes it.
                static bool addressChangeLogged = false;
                if (!addressChangeLogged && !links.empty())
                    if (auto now = net::CurrentInterfaceIp(); now != net::InterfaceIp())
                    {
                        addressChangeLogged = true;
                        Log(L"p2p: this PC's network address changed from %s to %s - game packets through the links can't reach the game any more; restart the game", net::IpToString(net::InterfaceIp()).c_str(), net::IpToString(now).c_str());
                    }
                for (auto& link : links)
                {
                    std::wstring path;
                    {
                        std::lock_guard guard(g_lock);
                        auto it = g_paths.find(link->peer);
                        path = it == g_paths.end() ? L"not connected" : it->second;
                    }
                    int lo = 0, hi = 0, avg = 0, jitter = 0;
                    if (!link->rtts.empty())
                    {
                        lo = *std::min_element(link->rtts.begin(), link->rtts.end());
                        hi = *std::max_element(link->rtts.begin(), link->rtts.end());
                        long long sum = 0;
                        for (int r : link->rtts) sum += r;
                        avg = static_cast<int>(sum / link->rtts.size());
                        for (size_t i = 1; i < link->rtts.size(); ++i) jitter += abs(link->rtts[i] - link->rtts[i - 1]);
                        if (link->rtts.size() > 1) jitter /= static_cast<int>(link->rtts.size() - 1);
                    }
                    int lost = link->pingsSent - static_cast<int>(link->rtts.size());
                    // The other PC's game packets arrive but this game sends none into the link (Risryn, 2026-11-10).
                    if (link->outPackets == 0 && link->inPackets > 0 && link->silentReports++ == 1)
                        Log(L"p2p: %S's game packets arrive, but this game has sent none into the link for 20 s - see the self-test lines (own address, game port)", link->peer.substr(0, 8).c_str());
                    if (link->outPackets > 0) link->silentReports = 0;
                    if (link->pingsSent >= 4 && lost == link->pingsSent)
                        NoAnswer(link->peer, path.rfind(L"relayed", 0) == 0 ? L"answered none of the last pings over the relay" : L"answered none of the last pings",
                                 path.rfind(L"relayed", 0) == 0);
                    Log(L"p2p: link %S %s | ping %d ms (%d-%d) jitter %d ms, %d/%d pings lost | game out %llu pkt %llu KB, in %llu pkt %llu KB",
                        link->peer.substr(0, 8).c_str(), path.c_str(), avg, lo, hi, jitter, lost, link->pingsSent,
                        link->outPackets.exchange(0), link->outBytes.exchange(0) / 1024, link->inPackets.exchange(0), link->inBytes.exchange(0) / 1024);
                    link->rtts.clear();
                    link->pingsSent = 0;
                }
            }
        }
    }

    bool Enabled() { return GetConfig().p2p && eos::SignedIn(); }

    namespace
    {
        // Self-test at start: the game's packets reach a link by UDP to this PC's own address, from inside the game
        // (a Store-style app: Windows blocks that without Setup's loopback exemption, and firewalls can too). A player
        // (Risryn, 2026-11-10) never sent a single game packet into a link, though the links were up and answered
        // pings, and the other players' packets came in; running Setup.bat again didn't help. So this logs (1) whether
        // UDP to this PC's own address gets through, from a socket like the links' to another one, and (2) which
        // process holds the game's port (another program on it would leave the game unable to send).
        void SelfTest()
        {
            auto open = []
            {
                SOCKET s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
                DWORD off = 0, timeout = 1500;
                setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof(off));
                setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                sockaddr_in6 any{};
                any.sin6_family = AF_INET6;
                if (s != INVALID_SOCKET && bind(s, reinterpret_cast<sockaddr*>(&any), sizeof(any)) != 0) { closesocket(s); s = INVALID_SOCKET; }
                return s;
            };
            // UDP from one socket to another at `ip` (16 bytes, IPv4 as ::ffff:a.b.c.d): "ok", or why not.
            auto probeTo = [&](const std::array<uint8_t, 16>& ip) -> std::wstring
            {
                SOCKET a = open(), b = open();
                std::wstring result;
                if (a == INVALID_SOCKET || b == INVALID_SOCKET) result = L"no test sockets (" + std::to_wstring(WSAGetLastError()) + L")";
                else
                {
                    sockaddr_in6 bound{};
                    int len = sizeof(bound);
                    getsockname(b, reinterpret_cast<sockaddr*>(&bound), &len);
                    auto to = net::GameSockAddr(ip, ntohs(bound.sin6_port));
                    const char probe[] = "pdnet-selftest";
                    char buf[64];
                    if (sendto(a, probe, sizeof(probe), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == SOCKET_ERROR)
                        result = L"send error " + std::to_wstring(WSAGetLastError());
                    else if (recv(b, buf, sizeof(buf), 0) == sizeof(probe)) result = L"ok";
                    else result = L"nothing arrived (" + std::to_wstring(WSAGetLastError()) + L")";
                }
                if (a != INVALID_SOCKET) closesocket(a);
                if (b != INVALID_SOCKET) closesocket(b);
                return result;
            };
            std::array<uint8_t, 16> loopback{};
            loopback[10] = loopback[11] = 0xff;
            loopback[12] = 127;
            loopback[15] = 1;
            std::wstring own = probeTo(net::InterfaceIp()), local = probeTo(loopback);
            if (own == L"ok") Log(L"p2p: self-test: UDP to this PC's own address (%s) gets through (127.0.0.1: %s)", net::IpToString(net::InterfaceIp()).c_str(), local.c_str());
            else Log(L"p2p: self-test: UDP to this PC's own address (%s) does NOT get through (%s; 127.0.0.1: %s) - the game can't reach its links: run Setup.bat again and allow the administrator prompt, and check firewall / antivirus / VPN",
                     net::IpToString(net::InterfaceIp()).c_str(), own.c_str(), local.c_str());

            // This PC's network adapters (a VPN or virtual adapter can take the traffic to its own address elsewhere).
            {
                ULONG size = 32 * 1024;
                std::vector<uint8_t> buffer(size);
                auto adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
                if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size) == NO_ERROR)
                    for (auto a = adapters; a; a = a->Next)
                    {
                        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
                        std::wstring addresses;
                        for (auto u = a->FirstUnicastAddress; u; u = u->Next)
                        {
                            wchar_t text[64] = {};
                            DWORD textLen = 64;
                            if (WSAAddressToStringW(u->Address.lpSockaddr, u->Address.iSockaddrLength, nullptr, text, &textLen) == 0) addresses += L" " + std::wstring(text);
                        }
                        Log(L"p2p: self-test: adapter '%s' (%s, type %lu):%s", a->FriendlyName, a->Description, a->IfType, addresses.c_str());
                    }
            }

            // Who holds the game's UDP port.
            uint16_t port = GetConfig().gamePort;
            DWORD self = GetCurrentProcessId();
            std::wstring holders;
            for (ULONG family : { AF_INET, AF_INET6 })
            {
                ULONG size = 0;
                GetExtendedUdpTable(nullptr, &size, FALSE, family, UDP_TABLE_OWNER_PID, 0);
                std::vector<uint8_t> table(size + 256);
                size = static_cast<ULONG>(table.size());
                if (GetExtendedUdpTable(table.data(), &size, FALSE, family, UDP_TABLE_OWNER_PID, 0) != NO_ERROR) continue;
                if (family == AF_INET)
                {
                    auto t = reinterpret_cast<MIB_UDPTABLE_OWNER_PID*>(table.data());
                    for (DWORD i = 0; i < t->dwNumEntries; ++i)
                        if (ntohs(static_cast<u_short>(t->table[i].dwLocalPort)) == port)
                        {
                            in_addr address{};
                            address.S_un.S_addr = t->table[i].dwLocalAddr;
                            wchar_t text[32] = {};
                            InetNtopW(AF_INET, &address, text, 32);
                            holders += (t->table[i].dwOwningPid == self ? L" IPv4 " + std::wstring(text) + L": the game" : L" IPv4: OTHER process " + std::to_wstring(t->table[i].dwOwningPid));
                        }
                }
                else
                {
                    auto t = reinterpret_cast<MIB_UDP6TABLE_OWNER_PID*>(table.data());
                    for (DWORD i = 0; i < t->dwNumEntries; ++i)
                        if (ntohs(static_cast<u_short>(t->table[i].dwLocalPort)) == port)
                            holders += (t->table[i].dwOwningPid == self ? L" IPv6: the game" : L" IPv6: OTHER process " + std::to_wstring(t->table[i].dwOwningPid));
                }
            }
            Log(L"p2p: self-test: UDP port %u held by:%s", port, holders.empty() ? L" nobody yet (the game opens it when it joins)" : holders.c_str());
        }
    }

    void Start(std::function<void(const net::Message&)> onControl)
    {
        static std::once_flag once;
        std::call_once(once, [&]
        {
            g_onControl = std::move(onControl);
            net::InterfaceIp(); // WSAStartup
            std::thread(Dispatcher).detach();
            std::thread(Monitor).detach();
            std::thread(DetourLoop).detach();
            eos::SetPump(Pump);
            Log(L"p2p: starting (game datagrams via EOS P2P; links on %s)", net::IpToString(net::InterfaceIp()).c_str());
            std::thread([] { Sleep(3000); SelfTest(); }).detach(); // after the game has opened its port
        });
    }

    bool HasLink(const std::string& peer)
    {
        std::lock_guard guard(g_lock);
        for (auto& [id, link] : g_links)
            if (_stricmp(id.c_str(), peer.c_str()) == 0) return true;
        return false;
    }

    void DropAll(const char* why)
    {
        ExpectMembers({});
        std::vector<std::string> links, peers;
        {
            std::lock_guard guard(g_lock);
            for (auto& [peer, link] : g_links) links.push_back(peer);
            for (auto& [peer, path] : g_paths) peers.push_back(peer);
            for (auto& [peer, list] : g_early) peers.push_back(peer);
            g_early.clear(); // else every later search closed the same connections again
        }
        for (auto& peer : links)
        {
            CloseLink(peer);
            peers.push_back(peer);
        }
        std::sort(peers.begin(), peers.end());
        peers.erase(std::unique(peers.begin(), peers.end()), peers.end());
        {
            std::lock_guard guard(g_outLock);
            g_relayReset = true; // a forced relay ends with the lobby
            g_relayWanted = false;
            g_reroute.clear();
            if (peers.empty()) return;
            g_drop.insert(g_drop.end(), peers.begin(), peers.end());
            g_accept.clear();
        }
        Log(L"p2p: %zu old connection(s) closed (%S)", peers.size(), why);
    }

    void SendLook(int slot, float tilt)
    {
        int16_t v = static_cast<int16_t>((std::max)(-1.0f, (std::min)(1.0f, tilt)) * 30000.0f);
        std::vector<uint8_t> data{ 'P', 'D', 'L', 'K', static_cast<uint8_t>(slot), static_cast<uint8_t>(v & 0xff), static_cast<uint8_t>((v >> 8) & 0xff) };
        std::vector<std::string> peers;
        {
            std::lock_guard guard(g_lock);
            for (auto& [peer, link] : g_links) peers.push_back(peer);
        }
        for (auto& peer : peers) Queue({ peer, kLook, data });
    }

    void SendCapsule(const std::vector<uint8_t>& data)
    {
        std::vector<std::string> peers;
        {
            std::lock_guard guard(g_lock);
            for (auto& [peer, link] : g_links) peers.push_back(peer);
        }
        for (auto& peer : peers) Queue({ peer, kLook, data });
    }

    void SendControl(const std::string& peer, net::MsgType type, uint32_t nonce, const std::vector<uint8_t>& body)
    {
        Queue({ peer, kControl, net::Encode(type, nonce, body) });
    }

    bool Request(const std::string& peer, net::MsgType type, const std::vector<uint8_t>& body, uint32_t timeoutMs, net::Message& reply)
    {
        uint32_t nonce = net::NewNonce();
        auto pending = AddPending(nonce);
        // Sent again every 2 s until answered: a request sent while EOS is still setting up the connection can be
        // lost (joins then hung on "joining"). The other side answers each copy; the extra answers are ignored.
        constexpr DWORD kResendMs = 2000;
        bool ok = false;
        Log(L"p2p: sending %s %u to %S", type == net::MsgType::Connect ? L"join request" : L"request", nonce, peer.substr(0, 8).c_str());
        for (DWORD waited = 0, sends = 1; !ok && waited < timeoutMs; ++sends)
        {
            SendControl(peer, type, nonce, body);
            DWORD slice = (std::min)(kResendMs, timeoutMs - waited);
            ok = WaitForSingleObject(pending->event.get(), slice) == WAIT_OBJECT_0;
            waited += slice;
            if (!ok && waited < timeoutMs && sends == 1) Log(L"p2p: no answer from %S yet - sending the request again every %lu s", peer.substr(0, 8).c_str(), kResendMs / 1000);
            if (!ok && waited < timeoutMs && sends == 3) NoAnswer(peer, L"didn't answer a request in 6 s", type == net::MsgType::Connect);
        }
        RemovePending(nonce);
        if (ok)
        {
            std::lock_guard guard(g_lock);
            reply = pending->reply;
        }
        return ok;
    }

    namespace
    {
        // The players in this PC's lobby (ExpectMembers), each with when it was last waited for and a number that is new
        // every time the player comes in, so a wait ends when they leave.
        struct Expected
        {
            ULONGLONG at = 0;
            uint64_t visit = 0;
        };
        std::mutex g_expectLock;
        std::map<std::string, Expected> g_expected;

        bool StillExpected(const std::string& peer, uint64_t visit)
        {
            std::lock_guard guard(g_expectLock);
            auto it = g_expected.find(peer);
            return it != g_expected.end() && it->second.visit == visit;
        }

        // Ping, given up early once `stop` says so (asked every 100 ms).
        int PingUntil(const std::string& peer, uint32_t timeoutMs, std::vector<uint8_t>* payload, const std::function<bool()>& stop)
        {
            uint32_t nonce = net::NewNonce();
            auto pending = AddPending(nonce);
            auto start = std::chrono::steady_clock::now();
            Queue({ peer, kPing, net::Encode(net::MsgType::Ping, nonce, {}) });
            bool ok = false;
            if (!stop) ok = WaitForSingleObject(pending->event.get(), timeoutMs) == WAIT_OBJECT_0;
            else
                for (ULONGLONG until = GetTickCount64() + timeoutMs; !ok && GetTickCount64() < until && !stop();)
                    ok = WaitForSingleObject(pending->event.get(), 100) == WAIT_OBJECT_0;
            RemovePending(nonce);
            if (!ok) return -1;
            if (payload)
            {
                std::lock_guard guard(g_lock);
                auto& body = pending->reply.body;
                if (body.size() >= 2)
                {
                    size_t len = (std::min)(static_cast<size_t>(body[0] << 8 | body[1]), body.size() - 2);
                    payload->assign(body.begin() + 2, body.begin() + 2 + len);
                }
            }
            return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
        }

        // Pings a player who came into the lobby until they answer. When the other PC remakes the connection meanwhile
        // (NoAnswer there), EOS closes it here and drops the other side's new one ("Dropping peer session signal message
        // from unknown peer ... accept_connection"): this PC had accepted the player only once. Nothing more came through
        // until EOS's own timeout, 22 to 24 s later, and the joiner's game had given up by then (2026-12-21, Stable
        // 17.0.18: SnowRyze's lobby, Snow's first join). Logs show it connects within about a second when this PC sends
        // something after the close, as a joiner does with its repeated request, but a host only waits. So the player is
        // accepted and pinged again. When their own new request came first (usually within 50 ms) only the ping is
        // repeated: the first one was lost with the old connection, and NoAnswer would remake the new one.
        int AwaitPlayer(const std::string& peer, uint64_t visit, uint32_t timeoutMs)
        {
            constexpr ULONGLONG kSettleMs = 300;
            constexpr int kReopenMax = 4; // with no network, EOS closes a connection about every 0.7 s
            ULONGLONG until = GetTickCount64() + timeoutMs;
            for (int reopened = 0;;)
            {
                bool closed = false, renewed = false;
                auto stop = [&]
                {
                    if (!StillExpected(peer, visit)) return true;
                    if (reopened >= kReopenMax) return false;
                    std::lock_guard guard(g_lock);
                    auto it = g_closed.find(peer);
                    if (it == g_closed.end() || GetTickCount64() - it->second.at < kSettleMs) return false;
                    renewed = it->second.renewed;
                    g_closed.erase(it);
                    return closed = true;
                };
                ULONGLONG now = GetTickCount64();
                if (now >= until) return -1;
                int ms = PingUntil(peer, static_cast<uint32_t>(until - now), nullptr, stop);
                if (ms >= 0 || !closed) return ms;
                ++reopened;
                if (renewed) continue;
                Log(L"p2p: %S closed the connection before answering - opening it again from this side", peer.substr(0, 8).c_str());
                std::lock_guard guard(g_outLock);
                g_accept.push_back(peer); // the ping of the next round goes out after it
            }
        }

        // A player now in this PC's lobby: EOS only connects once the other side's "wants to connect" notice arrives
        // through Epic, and when that is late or lost a join hangs (2026-10-28, joins between some PCs took 50 s or never
        // came). So the connection is accepted ahead of the notice, and opened from this side too (a ping): either side's
        // notice is then enough. Once per player per minute, and again when they left the lobby and came back.
        void Expect(const std::string& peer)
        {
            uint64_t visit;
            {
                std::lock_guard guard(g_expectLock);
                static uint64_t visits = 0;
                Expected& e = g_expected[peer];
                if (e.at && GetTickCount64() - e.at < 60000) return;
                e.at = GetTickCount64();
                e.visit = visit = ++visits;
            }
            {
                std::lock_guard guard(g_lock);
                g_closed.erase(peer); // an earlier connection's
            }
            {
                std::lock_guard guard(g_outLock);
                g_accept.push_back(peer);
            }
            std::thread([peer, visit]
            {
                int ms = AwaitPlayer(peer, visit, 8000);
                if (ms < 0 && StillExpected(peer, visit))
                {
                    NoAnswer(peer, L"gave no answer in 8 s", true); // a new connection, relayed or not (see NoAnswer)
                    ms = AwaitPlayer(peer, visit, 20000);
                }
                bool left = ms < 0 && !StillExpected(peer, visit);
                Log(L"p2p: %S reached from this side %s", peer.substr(0, 8).c_str(),
                    ms >= 0 ? (L"(ping " + std::to_wstring(ms) + L" ms)").c_str() : left ? L"- not waited for any more" : L"- no answer");
            }).detach();
        }
    }

    void ExpectMembers(const std::vector<std::string>& members)
    {
        if (!Enabled()) return;
        std::string me = winrt::to_string(eos::LocalUserId());
        {
            std::lock_guard guard(g_expectLock);
            std::erase_if(g_expected, [&](const auto& e) { return std::find(members.begin(), members.end(), e.first) == members.end(); });
        }
        for (auto& peer : members)
            if (!peer.empty() && peer != me) Expect(peer);
    }

    int Ping(const std::string& peer, uint32_t timeoutMs, std::vector<uint8_t>* payload)
    {
        return PingUntil(peer, timeoutMs, payload, nullptr);
    }

    uint16_t OpenLink(const std::string& peer, bool holdForGame)
    {
        std::lock_guard guard(g_lock);
        if (auto it = g_links.find(peer); it != g_links.end()) return it->second->port;

        auto link = std::make_shared<Link>();
        link->peer = peer;
        link->socket = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        DWORD off = 0, timeout = 1000;
        setsockopt(link->socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof(off));
        setsockopt(link->socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        sockaddr_in6 any{};
        any.sin6_family = AF_INET6; // port 0: Windows picks a free one
        sockaddr_in6 bound{};
        int len = sizeof(bound);
        if (link->socket == INVALID_SOCKET || bind(link->socket, reinterpret_cast<sockaddr*>(&any), sizeof(any)) != 0 ||
            getsockname(link->socket, reinterpret_cast<sockaddr*>(&bound), &len) != 0)
        {
            Log(L"p2p: could not open a link socket for %S (%d)", peer.substr(0, 8).c_str(), WSAGetLastError());
            if (link->socket != INVALID_SOCKET) closesocket(link->socket);
            return 0;
        }
        link->port = ntohs(bound.sin6_port);
        link->openedAt = GetTickCount64();
        link->holding = holdForGame;
        g_links[peer] = link;
        static std::once_flag again;
        std::call_once(again, [] { std::thread(SelfTest).detach(); }); // again, now that the game holds its port
        std::thread(LinkReader, link).detach();
        Log(L"p2p: link to %S on local port %u", peer.substr(0, 8).c_str(), link->port);
        if (auto early = g_early.find(peer); early != g_early.end())
        {
            int handed = 0;
            for (auto& e : early->second)
                if (GetTickCount64() - e.at <= kEarlyMs)
                {
                    link->inPackets++;
                    link->inBytes += e.data.size();
                    HoldOrDeliver(*link, e.data.data(), static_cast<uint32_t>(e.data.size()));
                    ++handed;
                }
            g_early.erase(early);
            if (handed) Log(L"p2p: %d game packet(s) from %S arrived before the link opened - %s", handed, peer.substr(0, 8).c_str(),
                            holdForGame ? L"held until this PC's game sends" : L"handed to the game now");
        }
        return link->port;
    }

    void CloseLink(const std::string& peer)
    {
        std::shared_ptr<Link> link;
        {
            std::lock_guard guard(g_lock);
            if (auto it = g_links.find(peer); it != g_links.end())
            {
                link = it->second;
                g_links.erase(it);
            }
            g_early.erase(peer); // what is still on its way belongs to the connection being closed
        }
        if (!link) return;
        link->closing = true;
        closesocket(link->socket);
        Log(L"p2p: link to %S closed", peer.substr(0, 8).c_str());
    }
}

#endif
