#pragma once
#include <cstdint>

namespace nfsc
{
    // Logs fatal exceptions (with the faulting function and guest address) before the process ends.
    void InstallCrashHandler(uint8_t* guestBase);
    // Logs the code that reads this guest word from now on (the first 60 reads).
    void ArmReadTrap(uint32_t guestAddress);
}
