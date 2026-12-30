// nfsc-relay: the netplay relay server (see runtime/net/relay_core.h). Runs on any small server with a
// public address, Linux or Windows: `nfsc-relay [port]` (default 40000, UDP). Players put
// "relay=<server>:<port>" in nfsc-data\netplay.ini; the host gets a join code to give to friends.
// Build on Linux: g++ -O2 -std=c++17 -I../../runtime main.cpp -o nfsc-relay
#include "net/relay_core.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using socket_t = SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#endif

int main(int argc, char** argv)
{
    int port = argc > 1 ? std::atoi(argv[1]) : 40000;
#if defined(_WIN32)
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    socket_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_port = htons(uint16_t(port));
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<sockaddr*>(&me), sizeof me) != 0)
    {
        std::fprintf(stderr, "nfsc-relay: can't use UDP port %d\n", port);
        return 1;
    }
    std::printf("nfsc-relay: listening on UDP port %d\n", port);
    std::fflush(stdout);
    nfsc::relay::Core core;
    auto send = [&](const nfsc::relay::Endpoint& to, const uint8_t* d, size_t n) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = to.ip;
        a.sin_port = to.port;
        sendto(s, reinterpret_cast<const char*>(d), int(n), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
    };
    uint8_t buf[2048];
    std::time_t lastReport = std::time(nullptr);
    for (;;)
    {
        sockaddr_in from{};
        socklen_t len = sizeof from;
        int n = int(recvfrom(s, reinterpret_cast<char*>(buf), sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len));
        if (n <= 0) continue;
        core.Handle(buf, size_t(n), { from.sin_addr.s_addr, from.sin_port }, send);
        if (std::time(nullptr) - lastReport >= 600)
        {
            lastReport = std::time(nullptr);
            std::printf("nfsc-relay: %zu rooms open, %llu joins, %llu KB forwarded\n", core.Rooms(),
                        (unsigned long long)core.joined, (unsigned long long)(core.forwarded / 1024));
            std::fflush(stdout);
        }
    }
}
