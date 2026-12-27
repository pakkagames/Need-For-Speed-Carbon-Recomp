// Our own stand-in for EA Nation, the EA online service the game talks to (EA's servers are gone).
//
// The game reaches it through XOnlineGetServiceInfo (xam_imports.cpp) and an ordinary TCP connection
// (net_sockets.cpp). It speaks EA's FESL protocol in plain text (on the console Xbox Live encrypted the
// link): each packet is a 12-byte header (4-letter type such as "fsys" or "acct"; a u32 whose top byte is
// flags and the rest the transaction number; a u32 length that includes the header) and then
// "key=value" lines, ending with a NUL.
//
// NFSC_EA_LOCAL_SERVER=<port> (18220, as the game uses) runs it inside the game on 127.0.0.1 (the first step; later it moves out
// so friends can share one). Every packet is logged; transactions it doesn't know yet are logged and
// left unanswered, which shows what the game wants next.
#include "../log.h"

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

namespace nfsc::ea
{
    namespace
    {
        using Fields = std::vector<std::pair<std::string, std::string>>;

        std::string get(const Fields& f, const std::string& key)
        {
            for (auto& [k, v] : f) if (k == key) return v;
            return {};
        }

        Fields parse(const char* p, size_t n)
        {
            Fields f;
            std::string line;
            for (size_t i = 0; i <= n; i++)
            {
                char c = i < n ? p[i] : '\n';
                if (c == '\n' || c == '\0')
                {
                    auto eq = line.find('=');
                    if (eq != std::string::npos) f.push_back({line.substr(0, eq), line.substr(eq + 1)});
                    line.clear();
                    if (c == '\0') break;
                }
                else line += c;
            }
            return f;
        }

        std::string text(const Fields& f)
        {
            std::string s;
            for (auto& [k, v] : f) s += k + "=" + v + " ";
            return s;
        }

        void sendPacket(SOCKET c, const char type[4], uint32_t flagsTxn, const Fields& f)
        {
            std::string body;
            for (auto& [k, v] : f)
            {
                // Values with spaces go in quotes (the client cuts an unquoted value at the first space).
                bool quote = v.find(' ') != std::string::npos && v.front() != '"';
                body += k + "=" + (quote ? "\"" + v + "\"" : v) + "\n";
            }
            body += '\0';
            uint32_t len = uint32_t(12 + body.size());
            std::vector<char> out(12);
            std::memcpy(out.data(), type, 4);
            for (int i = 0; i < 4; i++) out[4 + i] = char(flagsTxn >> (24 - 8 * i));
            for (int i = 0; i < 4; i++) out[8 + i] = char(len >> (24 - 8 * i));
            out.insert(out.end(), body.begin(), body.end());
            static std::mutex sendLock;  // whole packets, also from the delayed-send threads
            std::lock_guard l(sendLock);
            ::send(c, out.data(), int(out.size()), 0);
            log("ea: -> %.4s %08X %s", type, flagsTxn, text(f).c_str());
        }

        std::string now()
        {
            std::time_t t = std::time(nullptr);
            std::tm g{};
            gmtime_s(&g, &t);
            char b[64];
            std::strftime(b, sizeof b, "\"%b-%d-%Y %H:%M:%S UTC\"", &g);
            return b;
        }

        uint16_t theaterPort()
        {
            const char* e = std::getenv("NFSC_EA_LOCAL_SERVER");
            return uint16_t((e && *e ? std::atoi(e) : 18220) + 5);
        }

        std::string serverIp()
        {
            const char* e = std::getenv("NFSC_EA_SERVICE");
            std::string v = e && *e ? e : "127.0.0.1:20920";
            return v.substr(0, v.find(':'));
        }

        // Hosted games (Theater CGAM), by game id.
        struct Game { int gid = 0; SOCKET host = INVALID_SOCKET; std::string hostUser, name, maxPlayers = "8", hostXnaddr; Fields request; };
        std::map<SOCKET, std::string> gTheaterUser;   // Theater connection -> user id
        std::map<std::string, SOCKET> gTheaterSocket; // user id -> Theater connection
        std::map<int, std::vector<std::pair<SOCKET, Fields>>> gPendingJoins;  // game id -> joiners waiting for EGRS
        std::mutex gGamesLock;
        std::map<int, Game> gGames;
        int gNextGid = 1;

        // Accounts: one per XUID, user id from the XUID's low bits, name as the game last gave it.
        std::map<std::string, std::string> gNames;
        uint32_t userIdFor(const std::string& xuid)
        {
            uint64_t x = std::strtoull(xuid.c_str(), nullptr, 10);
            return uint32_t(100000 + (x ^ (x >> 32)) % 900000000);
        }
        std::string nameFor(const std::string& xuid)
        {
            auto it = gNames.find(xuid);
            return it != gNames.end() ? it->second : "Player";
        }

        void handle(SOCKET c, const char* type, uint32_t flagsTxn, const Fields& f)
        {
            std::string t(type, 4), txn = get(f, "TXN");
            if (t == "fsys" && txn == "Hello")
            {
                sendPacket(c, "fsys", flagsTxn, {
                    {"TXN", "Hello"},
                    {"domainPartition.domain", "eagames"},
                    {"domainPartition.subDomain", "NFS-2007"},
                    {"curTime", now()},
                    {"activityTimeoutSecs", "3600"},
                    {"messengerIp", serverIp()},
                    {"messengerPort", std::to_string(theaterPort() + 5)},
                    {"theaterIp", serverIp()},
                    {"theaterPort", std::to_string(theaterPort())},
                });
                // EA's servers followed Hello with a memory check (server-initiated: flags 0xC0, no number).
                sendPacket(c, "fsys", 0xC0000000, {{"TXN", "MemCheck"}, {"memcheck.[]", "0"}, {"type", "0"}, {"salt", "5"}});
                return;
            }
            if (t == "acct" && txn == "GetUserIdsByXuids")
            {
                // Every Xbox user has an EA account here: the user id is made from the XUID.
                Fields r{{"TXN", txn}};
                int n = std::atoi(get(f, "xuids.[]").c_str());
                r.push_back({"userInfo.[]", std::to_string(n)});
                for (int i = 0; i < n; i++)
                {
                    std::string xuid = get(f, "xuids." + std::to_string(i)), p = "userInfo." + std::to_string(i) + ".";
                    r.push_back({p + "xuid", xuid});
                    r.push_back({p + "userId", std::to_string(userIdFor(xuid))});
                    r.push_back({p + "userName", nameFor(xuid)});
                    // The SDK reads the answer as a map keyed by XUID ("userIds.{%s}.userId" in the game).
                    r.push_back({"userIds.{" + xuid + "}.userId", std::to_string(userIdFor(xuid))});
                }
                sendPacket(c, "acct", flagsTxn, r);
                return;
            }
            if (t == "acct" && txn == "GetTos")
            {
                sendPacket(c, "acct", flagsTxn, {{"TXN", txn}, {"tos", "\"This is a fan-run stand-in for EA Nation. Play nice.\""}});
                return;
            }
            if (t == "acct" && (txn == "XBL360Login" || txn == "XBLLogin" || txn == "Login" || txn == "XBL360AddAccount" || txn == "AddAccount"))
            {
                std::string xuid = get(f, "xuid");
                if (!get(f, "gamertag").empty()) gNames[xuid] = get(f, "gamertag");
                else if (!get(f, "name").empty()) gNames[xuid] = get(f, "name");
                std::string id = std::to_string(userIdFor(xuid));
                sendPacket(c, "acct", flagsTxn, {{"TXN", txn}, {"lkey", "NFSC" + id + "Lkey"}, {"userId", id},
                    {"profileId", id}, {"displayName", nameFor(xuid)}, {"name", nameFor(xuid)}, {"entitledGameFeatureWrappers.[]", "0"}});
                return;
            }
            if (t == "fsys" && txn == "GetPingSites")
            {
                sendPacket(c, "fsys", flagsTxn, {{"TXN", txn}, {"minPingSitesToPing", "0"}, {"pingSites.[]", "0"}});
                return;
            }
            // ---- Theater (the game lobby service): uppercase types, TID numbers each request. ----
            std::string tid = get(f, "TID");
            if (t == "CONN")
            {
                sendPacket(c, "CONN", 0, {{"TID", tid}, {"TIME", std::to_string(std::time(nullptr))},
                    {"activityTimeoutSecs", "240"}, {"PROT", get(f, "PROT")}});
                return;
            }
            if (t == "USER")
            {
                {
                    // Which account this Theater connection is: the user id is inside the login key.
                    std::string lkey = get(f, "LKEY");
                    std::string uid;
                    for (char ch : lkey) if (std::isdigit(uint8_t(ch))) uid += ch;
                    std::lock_guard l(gGamesLock);
                    gTheaterUser[c] = uid;
                    gTheaterSocket[uid] = c;
                }
                std::string name = get(f, "NAME");
                if (name.empty()) name = "Player";
                sendPacket(c, "USER", 0, {{"TID", tid}, {"NAME", name}, {"CID", ""}});
                return;
            }
            if (t == "PING") { sendPacket(c, "PING", 0, {{"TID", tid}}); return; }
            if (t == "CGAM")
            {
                // A player hosts a game: keep it so PlayNow and game lists can offer it.
                Game g;
                {
                    std::lock_guard l(gGamesLock);
                    g.gid = gNextGid++;
                    g.host = c;
                    g.request = f;
                    gGames[g.gid] = g;
                }
                std::string max = get(f, "MAX-PLAYERS").empty() ? "8" : get(f, "MAX-PLAYERS");
                sendPacket(c, "CGAM", 0, {{"TID", tid}, {"LID", get(f, "LID").empty() ? "1" : get(f, "LID")},
                    {"GID", std::to_string(g.gid)}, {"MAX-PLAYERS", max}, {"EKEY", "NFSCRecompEKey"},
                    {"UGID", get(f, "UGID")}, {"JOIN", get(f, "JOIN").empty() ? "O" : get(f, "JOIN")},
                    {"SECRET", "NFSCRecompSecret"}, {"J", get(f, "JOIN").empty() ? "O" : get(f, "JOIN")}});
                return;
            }
            if (t == "EGAM")
            {
                // Enter a game. The host is asked (EGRQ) and answers (EGRS); then the joiner is told where the
                // host is (EGEG). A host entering its own game is told at once.
                int gid = std::atoi(get(f, "GID").c_str());
                std::string lid = get(f, "LID").empty() ? "1" : get(f, "LID");
                Game g;
                std::string user;
                SOCKET hostTheater = INVALID_SOCKET;
                bool found = false;
                {
                    std::lock_guard l(gGamesLock);
                    user = gTheaterUser[c];
                    auto it = gGames.find(gid);
                    if (it != gGames.end())
                    {
                        found = true;
                        if (user == it->second.hostUser && it->second.hostXnaddr.empty())
                            it->second.hostXnaddr = get(f, "R-XNADDR");
                        g = it->second;
                        auto h = gTheaterSocket.find(g.hostUser);
                        if (h != gTheaterSocket.end()) hostTheater = h->second;
                    }
                }
                sendPacket(c, "EGAM", 0, {{"TID", tid}, {"LID", lid}, {"GID", std::to_string(gid)}});
                if (!found) return;
                sockaddr_in peer{};
                int len = sizeof peer;
                ::getpeername(hostTheater != INVALID_SOCKET ? hostTheater : c, reinterpret_cast<sockaddr*>(&peer), &len);
                char ip[32];
                inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
                Fields egeg{{"PL", "xbox360"}, {"TICKET", "1"}, {"PID", "1"}, {"I", ip}, {"P", "1000"},
                    {"HUID", g.hostUser}, {"INT-PORT", "1000"}, {"EKEY", "NFSCRecompEKey"}, {"INT-IP", ip},
                    {"UGID", std::to_string(gid)}, {"LID", lid}, {"GID", std::to_string(gid)},
                    {"XNADDR", g.hostXnaddr}, {"H-XNADDR", g.hostXnaddr}};
                if (user == g.hostUser || hostTheater == INVALID_SOCKET)
                {
                    egeg.push_back({"HOST", "1"});
                    sendPacket(c, "EGEG", 0, egeg);
                    return;
                }
                {
                    std::lock_guard l(gGamesLock);
                    gPendingJoins[gid].push_back({c, egeg});
                }
                sendPacket(hostTheater, "EGRQ", 0, {{"R-USER", "Player"}, {"R-UID", user}, {"R-U-accid", user},
                    {"R-XNADDR", get(f, "R-XNADDR")}, {"PORT", get(f, "PORT")}, {"PTYPE", "P"}, {"TICKET", "1"},
                    {"PID", "2"}, {"UID", user}, {"LID", lid}, {"GID", std::to_string(gid)}});
                return;
            }
            if (t == "EGRS")
            {
                // The host let a player in: tell the waiting joiners where it is.
                int gid = std::atoi(get(f, "GID").c_str());
                std::vector<std::pair<SOCKET, Fields>> joins;
                {
                    std::lock_guard l(gGamesLock);
                    joins.swap(gPendingJoins[gid]);
                }
                sendPacket(c, "EGRS", 0, {{"TID", tid}});
                for (auto& [j, egeg] : joins) sendPacket(j, "EGEG", 0, egeg);
                return;
            }
            if (t == "GDAT")
            {
                // Game details for a game id.
                int gid = std::atoi(get(f, "GID").c_str());
                Game g;
                bool found = false;
                {
                    std::lock_guard l(gGamesLock);
                    auto it = gGames.find(gid);
                    if (it != gGames.end()) { g = it->second; found = true; }
                }
                if (!found) { sendPacket(c, "GDAT", 0, {{"TID", tid}}); return; }
                sockaddr_in peer{};
                int len = sizeof peer;
                ::getpeername(g.host, reinterpret_cast<sockaddr*>(&peer), &len);
                char ip[32];
                inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
                sendPacket(c, "GDAT", 0, {{"TID", tid}, {"LID", "1"}, {"GID", std::to_string(gid)}, {"HN", g.name},
                    {"HU", g.hostUser}, {"N", g.name}, {"I", ip}, {"P", "1000"}, {"MP", g.maxPlayers}, {"AP", "0"},
                    {"JP", "0"}, {"QP", "0"}, {"J", "O"}, {"TYPE", "G"}, {"PL", "XBOX360"}, {"PW", "0"}, {"V", "1.0"}});
                return;
            }
            if (t == "PCNT") { sendPacket(c, "PCNT", 0, {{"TID", tid}, {"LID", get(f, "LID")}, {"COUNT", "0"}}); return; }
            // ---- Messenger (friends and presence): ID numbers each request. Nobody has friends yet. ----
            std::string id = get(f, "ID");
            if (t == "AUTH")
            {
                sendPacket(c, "AUTH", 0, {{"ID", id}, {"TITL", "Need for Speed Carbon"}, {"USER", "Player"}});
                return;
            }
            if (t == "RGET") { sendPacket(c, "RGET", 0, {{"ID", id}, {"LIST", get(f, "LIST")}, {"SIZE", "0"}}); return; }
            if (t == "PSET" || t == "PADD" || t == "RADD") { sendPacket(c, type, 0, {{"ID", id}}); return; }
            if (t == "LLST")
            {
                // One lobby that holds every game.
                sendPacket(c, "LLST", 0, {{"TID", tid}, {"NUM-LOBBIES", "1"}});
                sendPacket(c, "LDAT", 0, {{"TID", tid}, {"FAVORITE-GAMES", "0"}, {"FAVORITE-PLAYERS", "0"}, {"LID", "1"},
                    {"LOCALE", "en_US"}, {"MAX-GAMES", "1000"}, {"NAME", "nfs360"}, {"NUM-GAMES", "0"}, {"PASSING", "0"}});
                return;
            }
            if (t == "GLST")
            {
                sendPacket(c, "GLST", 0, {{"TID", tid}, {"LID", get(f, "LID").empty() ? "1" : get(f, "LID")},
                    {"LOBBY-NUM-GAMES", "0"}, {"LOBBY-MAX-GAMES", "1000"}, {"FAVORITE-GAMES", "0"},
                    {"FAVORITE-PLAYERS", "0"}, {"NUM-GAMES", "0"}});
                return;
            }
            // ---- PlayNow (Quick Match): Start, then a Status saying whether to join a hosted game or create
            // one. ----
            if (t == "pnow" && txn == "Start")
            {
                static int nextId = 1;
                std::string partition = get(f, "partition.partition");
                if (partition.empty()) partition = "/XBL2/NFS-2007";
                std::string id = std::to_string(nextId++);
                sendPacket(c, "pnow", flagsTxn, {{"TXN", "Start"}, {"id.id", id}, {"id.partition", partition}});
                Fields st{{"TXN", "Status"}, {"id.id", id}, {"id.partition", partition}, {"sessionState", "COMPLETE"}};
                {
                    std::lock_guard l(gGamesLock);
                    // sessionType findServer: look for a game; resetServer: this player hosts one.
                    bool hosting = get(f, "players.0.props.{sessionType}") == "resetServer";
                    if (hosting)
                    {
                        // This player hosts: make its game here (as EA's server did for a console that
                        // "resets" a server slot) and send it to it, as a JOIN, like any other match.
                        Game g;
                        g.gid = gNextGid++;
                        g.host = c;
                        g.hostUser = get(f, "players.0.ownerId");
                        g.name = get(f, "players.0.props.{name}");
                        // poolMaxPlayers is how many players PlayNow matches at once (1), not the game's size;
                        // a game of 1 leaves the host's GameManager no slot for a joiner (it crashed on EGRQ).
                        g.maxPlayers = "8";
                        g.request = f;
                        gGames[g.gid] = g;
                        log("ea: game %d for host %s", g.gid, g.name.c_str());
                        {
                            // The host's GameManager only knows games it created through Theater (CGAM). Tell
                            // it about this one with a CGAM of its own, as if it had asked (NFSC_EA_PUSH_CGAM=0
                            // turns this off).
                            const char* e = std::getenv("NFSC_EA_PUSH_CGAM");
                            if (!(e && *e == '0'))
                            {
                                std::string user = g.hostUser, gid = std::to_string(g.gid), maxp = g.maxPlayers;
                                std::thread([user, gid, maxp] {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                                    SOCKET t = INVALID_SOCKET;
                                    {
                                        std::lock_guard l(gGamesLock);
                                        auto it = gTheaterSocket.find(user);
                                        if (it != gTheaterSocket.end()) t = it->second;
                                    }
                                    if (t == INVALID_SOCKET) { log("ea: no Theater connection for host %s", user.c_str()); return; }
                                    sendPacket(t, "CGAM", 0, {{"TID", "0"}, {"LID", "1"}, {"GID", gid}, {"UGID", gid},
                                        {"MAX-PLAYERS", maxp}, {"EKEY", "NFSCRecompEKey"}, {"SECRET", "NFSCRecompSecret"},
                                        {"JOIN", "O"}, {"J", "O"}, {"HUID", user}});
                                    log("ea: told host %s about game %s (CGAM)", user.c_str(), gid.c_str());
                                }).detach();
                            }
                        }
                        st.push_back({"props.{}", "3"});
                        {
                            // NFSC_EA_HOST_RESULT: the result type a hosting player gets (JOIN by default).
                            const char* r = std::getenv("NFSC_EA_HOST_RESULT");
                            st.push_back({"props.{resultType}", r && *r ? r : "JOIN"});
                        }
                        st.push_back({"props.{avgFit}", "1000"});
                        st.push_back({"props.{games}.[]", "1"});
                        st.push_back({"props.{games}.0.lid", "1"});
                        st.push_back({"props.{games}.0.fit", "1000"});
                        st.push_back({"props.{games}.0.gid", std::to_string(g.gid)});
                    }
                    else if (gGames.empty())
                    {
                        // No game to join: NOMATCH (the game's PlayNow listeners do nothing with CREATE; a
                        // console hosts its own game instead).
                        st.push_back({"props.{}", "2"});
                        st.push_back({"props.{resultType}", "NOMATCH"});
                        st.push_back({"props.{games}.[]", "0"});
                    }
                    else
                    {
                        auto& g = gGames.begin()->second;
                        st.push_back({"props.{}", "3"});
                        st.push_back({"props.{resultType}", "JOIN"});
                        st.push_back({"props.{avgFit}", "1000"});
                        st.push_back({"props.{games}.[]", "1"});
                        st.push_back({"props.{games}.0.lid", "1"});
                        st.push_back({"props.{games}.0.fit", "1000"});
                        st.push_back({"props.{games}.0.gid", std::to_string(g.gid)});
                    }
                }
                // Server-initiated (0xC0, like MemCheck), and a little later: the client ignores a Status whose
                // id doesn't match the session it learned from the Start answer, which it may not have read yet.
                std::thread([c, st] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(750));
                    sendPacket(c, "pnow", 0xC0000000, st);
                }).detach();
                return;
            }
            if (t == "rank" || t == "mtrx")
            {
                // Stats and metrics: accepted (nothing is kept yet).
                sendPacket(c, type, flagsTxn, {{"TXN", txn}});
                return;
            }
            if (t == "fsys" && (txn == "Ping" || txn == "MemCheck")) return;  // keep-alives
            if (t == "fsys" && txn == "Goodbye") return;
            if (std::isupper(uint8_t(type[0])))
            {
                // Theater / messenger request not known yet: an empty answer with its number.
                Fields r;
                if (!tid.empty()) r.push_back({"TID", tid});
                if (!get(f, "ID").empty()) r.push_back({"ID", get(f, "ID")});
                log("ea: (guessing an empty answer for %.4s)", type);
                sendPacket(c, type, 0, r);
                return;
            }
            // Not known yet: answer with the transaction alone (success, no data), so the game shows what it
            // asks for next. Each one is logged and then filled in properly.
            log("ea: (guessing an empty answer for %.4s %s)", type, txn.c_str());
            sendPacket(c, type, flagsTxn, {{"TXN", txn}});
        }

        std::string base64(const std::string& in)
        {
            std::string out;
            int val = 0, bits = -8;
            for (char ch : in)
            {
                const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                const char* p = std::strchr(tbl, ch);
                if (!p || !ch) continue;
                val = (val << 6) + int(p - tbl);
                bits += 6;
                if (bits >= 0) { out += char((val >> bits) & 0xFF); bits -= 8; }
            }
            return out;
        }

        void client(SOCKET c)
        {
            std::vector<char> buf;
            std::string big;
            char chunk[4096];
            int n;
            while ((n = ::recv(c, chunk, sizeof chunk, 0)) > 0)
            {
                buf.insert(buf.end(), chunk, chunk + n);
                while (buf.size() >= 12)
                {
                    uint32_t len = uint32_t(uint8_t(buf[8])) << 24 | uint32_t(uint8_t(buf[9])) << 16 |
                                   uint32_t(uint8_t(buf[10])) << 8 | uint8_t(buf[11]);
                    if (len < 12 || len > 1 << 20) { log("ea: bad packet length %u", len); buf.clear(); break; }
                    if (buf.size() < len) break;
                    uint32_t flagsTxn = uint32_t(uint8_t(buf[4])) << 24 | uint32_t(uint8_t(buf[5])) << 16 |
                                        uint32_t(uint8_t(buf[6])) << 8 | uint8_t(buf[7]);
                    Fields f = parse(buf.data() + 12, len - 12);
                    if ((flagsTxn >> 24) == 0xB0 && !get(f, "data").empty())
                    {
                        // A message too big for one packet: base64 pieces of the whole ("size" = length of the base64 text).
                        // The pieces are cut from one base64 text, so join them before decoding; '=' may come
                        // escaped as %3d.
                        std::string piece = get(f, "data");
                        for (size_t q; (q = piece.find("%3d")) != std::string::npos;) piece.replace(q, 3, "=");
                        big += piece;
                        size_t total = std::strtoul(get(f, "size").c_str(), nullptr, 10);
                        if (big.size() < total) { buf.erase(buf.begin(), buf.begin() + len); continue; }
                        std::string whole = base64(big);
                        big.clear();
                        f = parse(whole.data(), whole.size());
                        flagsTxn = 0x80000000u | (flagsTxn & 0xFFFFFF);
                    }
                    std::string shown = text(f);
                    if (shown.size() > 600) shown = shown.substr(0, 600) + "...";
                    log("ea: <- %.4s %08X %s", buf.data(), flagsTxn, shown.c_str());
                    // NFSC_EA_DELAY=<TYPE>:<ms> (tests): wait before answering that type, to see what the game does meanwhile.
                    if (const char* d = std::getenv("NFSC_EA_DELAY"); d && std::strncmp(d, buf.data(), 4) == 0 && d[4] == ':')
                    {
                        log("ea: holding the %.4s answer for %s ms", buf.data(), d + 5);
                        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(d + 5)));
                    }
                    handle(c, buf.data(), flagsTxn, f);
                    buf.erase(buf.begin(), buf.begin() + len);
                }
            }
            log("ea: client left");
            {
                std::lock_guard l(gGamesLock);
                for (auto it = gGames.begin(); it != gGames.end();)
                    if (it->second.host == c) it = gGames.erase(it); else ++it;
            }
            ::closesocket(c);
        }

        void listener(uint16_t port)
        {
            SOCKET l = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            if (::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) || ::listen(l, 8))
            {
                log("ea: can't listen on port %u (%d)", port, WSAGetLastError());
                return;
            }
            log("ea: EA Nation stand-in listening on port %u", port);
            for (;;)
            {
                SOCKET c = ::accept(l, nullptr, nullptr);
                if (c == INVALID_SOCKET) return;
                log("ea: client connected");
                std::thread(client, c).detach();
            }
        }
    }

    // Started once by the socket layer when NFSC_EA_LOCAL_SERVER is set.
    void StartLocalServer()
    {
        const char* e = std::getenv("NFSC_EA_LOCAL_SERVER");
        if (!e || !*e) return;
        // FESL on the given port (the game's own is 18220), the Theater (game lobby) service 5 above it.
        std::thread(listener, uint16_t(std::atoi(e))).detach();
        std::thread(listener, uint16_t(std::atoi(e) + 5)).detach();
        std::thread(listener, uint16_t(std::atoi(e) + 10)).detach();  // messenger
    }
}
#else
namespace nfsc::ea { void StartLocalServer() {} }
#endif
