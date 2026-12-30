#pragma once
// The netplay relay: a meeting point for players who share a join code, and a forwarder for when their
// routers won't let them reach each other directly. Used by tools/nfsc-relay (the server) and by the game
// for tests (NFSC_NET_TEST_RELAY_PORT). Our own protocol, UDP:
//   "NFSR" code[8]            a player in room `code` says it's there (every 2 s). Answer:
//   "NFSL" u8 count, then (u32 ip, u16 port) for the asker itself and for each other player in the room
//                             (network byte order), so each side can try sending to the others directly.
//   "NFSF" code[8] payload    forward payload to the other players in the room; sent on as it came.
// Only players who said NFSR recently get anything forwarded, rooms hold 8, and each player may have
// 64 KB a second forwarded (a 2-player game uses about 5), so the relay can't be used to flood anyone.
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace nfsc::relay
{
    constexpr size_t kCodeLen = 8;

    struct Endpoint
    {
        uint32_t ip = 0;    // network byte order
        uint16_t port = 0;  // network byte order
        bool operator==(const Endpoint& o) const { return ip == o.ip && port == o.port; }
    };

    class Core
    {
    public:
        using Clock = std::chrono::steady_clock;
        using Send = std::function<void(const Endpoint&, const uint8_t*, size_t)>;

        // One packet that arrived from `from`; answers and forwards through `send`.
        void Handle(const uint8_t* data, size_t n, const Endpoint& from, const Send& send)
        {
            auto now = Clock::now();
            expire(now);
            if (n < 4 + kCodeLen || n > 1500) return;
            std::string code(reinterpret_cast<const char*>(data + 4), kCodeLen);
            if (!std::memcmp(data, "NFSR", 4) && n == 4 + kCodeLen)
            {
                auto it = mRooms.find(code);
                if (it == mRooms.end())
                {
                    if (mRooms.size() >= 4096) return;
                    it = mRooms.emplace(code, std::vector<Member>{}).first;
                }
                Member* me = find(it->second, from);
                if (!me)
                {
                    if (it->second.size() >= 8) return;
                    it->second.push_back({ from, now, now, 0 });
                    me = &it->second.back();
                    joined++;
                }
                me->seen = now;
                uint8_t out[5 + 6 * 8];
                std::memcpy(out, "NFSL", 4);
                size_t at = 5;
                auto put = [&](const Endpoint& e) { std::memcpy(out + at, &e.ip, 4); std::memcpy(out + at + 4, &e.port, 2); at += 6; };
                put(from);
                for (auto& m : it->second)
                    if (!(m.ep == from)) put(m.ep);
                out[4] = uint8_t((at - 5) / 6);
                send(from, out, at);
                return;
            }
            if (!std::memcmp(data, "NFSF", 4))
            {
                auto it = mRooms.find(code);
                if (it == mRooms.end()) return;
                Member* me = find(it->second, from);
                if (!me) return;
                if (now - me->windowStart >= std::chrono::seconds(1)) { me->windowStart = now; me->windowBytes = 0; }
                me->windowBytes += n * (it->second.size() - 1);
                if (me->windowBytes > 64 * 1024) return;
                for (auto& m : it->second)
                    if (!(m.ep == from)) { send(m.ep, data, n); forwarded += n; }
            }
        }

        size_t Rooms() const { return mRooms.size(); }
        uint64_t joined = 0, forwarded = 0;

    private:
        struct Member
        {
            Endpoint ep;
            Clock::time_point seen, windowStart;
            size_t windowBytes;
        };
        std::map<std::string, std::vector<Member>> mRooms;
        Clock::time_point mLastExpire{};

        static Member* find(std::vector<Member>& room, const Endpoint& e)
        {
            for (auto& m : room)
                if (m.ep == e) return &m;
            return nullptr;
        }

        void expire(Clock::time_point now)
        {
            if (now - mLastExpire < std::chrono::seconds(1)) return;
            mLastExpire = now;
            for (auto it = mRooms.begin(); it != mRooms.end();)
            {
                auto& room = it->second;
                for (size_t i = room.size(); i-- > 0;)
                    if (now - room[i].seen > std::chrono::seconds(20)) room.erase(room.begin() + i);
                it = room.empty() ? mRooms.erase(it) : std::next(it);
            }
        }
    };
}
