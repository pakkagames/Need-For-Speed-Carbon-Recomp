#pragma once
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
}
