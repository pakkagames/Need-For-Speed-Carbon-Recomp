#pragma once
#include <cstdint>

namespace nfsc
{
    // Logs fatal exceptions (with the faulting function and guest address) before the process ends.
    void InstallCrashHandler(uint8_t* guestBase);
}
