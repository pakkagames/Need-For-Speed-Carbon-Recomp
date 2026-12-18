#pragma once
#include <cstdlib>
#include <cstdarg>
#include <cstdio>

namespace nfsc
{
    inline void log(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::fputs("[nfsc] ", stderr);
        std::vfprintf(stderr, format, args);
        std::fputc('\n', stderr);
        va_end(args);
    }

    // True when an environment variable is set to something other than empty or "0".
    inline bool EnvFlag(const char* name)
    {
        const char* v = std::getenv(name);
        return v && *v && !(v[0] == '0' && v[1] == 0);
    }
}
