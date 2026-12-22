#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nfsc
{
    // Logging is asynchronous: log() formats the line and queues it; a background thread writes and
    // flushes in batches. stderr is a pipe on the PC (captured to a file), and a write there could
    // block a thread for hundreds of ms, while it held a lock others waited on (race hitches).
    // LogSync() switches to direct writes (the crash handler calls it so nothing is lost).
    namespace logdetail
    {
        struct Queue
        {
            std::mutex lock;
            std::condition_variable ready;
            std::vector<std::string> lines;
            std::atomic<bool> sync{ false };
            std::atomic<uint64_t> dropped{ 0 };
        };
        inline Queue& queue()
        {
            static Queue* q = [] {
                auto* q = new Queue();  // never destroyed: threads may log during exit
                std::thread([q] {
                    std::vector<std::string> batch;
                    for (;;)
                    {
                        {
                            std::unique_lock lock(q->lock);
                            q->ready.wait(lock, [q] { return !q->lines.empty(); });
                            batch.swap(q->lines);
                        }
                        for (auto& line : batch) std::fwrite(line.data(), 1, line.size(), stderr);
                        std::fflush(stderr);
                        batch.clear();
                    }
                }).detach();
                return q;
            }();
            return *q;
        }
    }

    inline void LogSync()
    {
        auto& q = logdetail::queue();
        q.sync = true;
        std::vector<std::string> pending;
        {
            std::lock_guard lock(q.lock);
            pending.swap(q.lines);
        }
        for (auto& line : pending) std::fwrite(line.data(), 1, line.size(), stderr);
        std::fflush(stderr);
    }

    inline void log(const char* format, ...)
    {
        char stackBuffer[1024];
        va_list args;
        va_start(args, format);
        va_list copy;
        va_copy(copy, args);
        int n = std::vsnprintf(stackBuffer, sizeof stackBuffer, format, args);
        va_end(args);
        std::string line = "[nfsc] ";
        if (n >= 0 && size_t(n) < sizeof stackBuffer)
            line += stackBuffer;
        else if (n >= 0)
        {
            std::string big(size_t(n) + 1, '\0');
            std::vsnprintf(big.data(), big.size(), format, copy);
            big.resize(size_t(n));
            line += big;
        }
        va_end(copy);
        line += '\n';
        auto& q = logdetail::queue();
        if (q.sync.load(std::memory_order_relaxed))
        {
            std::fwrite(line.data(), 1, line.size(), stderr);
            std::fflush(stderr);
            return;
        }
        {
            std::lock_guard lock(q.lock);
            if (q.lines.size() >= 200000) { q.dropped++; return; }
            q.lines.push_back(std::move(line));
        }
        q.ready.notify_one();
    }

    // True when an environment variable is set to something other than empty or "0".
    inline bool EnvFlag(const char* name)
    {
        const char* v = std::getenv(name);
        return v && *v && !(v[0] == '0' && v[1] == 0);
    }
}
