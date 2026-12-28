// Crash reporting: on a fatal exception, log what happened before the process dies.
//
// Windows: an unhandled-exception filter logs the exception code, the faulting function (resolved
// from nfsc.pdb with DbgHelp, so recompiled functions show up as __imp__sub_XXXXXXXX), a short host
// backtrace, and for access violations the guest address that was touched.
// Elsewhere: a signal handler logs the signal and the faulting address.
#include "crash.h"
#include <ppc_config.h>
#include "log.h"
#include "kernel/threads.h"
#include "kernel/guest.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <thread>

#if defined(_WIN32)
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
#   include <dbghelp.h>
#   pragma comment(lib, "dbghelp.lib")
#else
#   include <csignal>
#   include <cstring>
#   include <unistd.h>
#endif

namespace nfsc
{
    namespace
    {
        uint8_t* gGuestBase = nullptr;

        // The crashing thread's guest registers: lr is the return address of the last guest call.
        void logGuestRegisters()
        {
            PPCContext* c = kernel::CurrentContext();
            if (!c) { log("crash: (not a guest thread)"); return; }
            log("crash: guest thread %u: lr 0x%08X ctr 0x%08X", kernel::CurrentThreadId(), uint32_t(c->lr), c->ctr.u32);
            const PPCRegister* r[32] = { &c->r0, &c->r1, &c->r2, &c->r3, &c->r4, &c->r5, &c->r6, &c->r7, &c->r8, &c->r9,
                &c->r10, &c->r11, &c->r12, &c->r13, &c->r14, &c->r15, &c->r16, &c->r17, &c->r18, &c->r19, &c->r20,
                &c->r21, &c->r22, &c->r23, &c->r24, &c->r25, &c->r26, &c->r27, &c->r28, &c->r29, &c->r30, &c->r31 };
            for (int i = 0; i < 32; i += 4)
                log("crash:   r%-2d %08X  r%-2d %08X  r%-2d %08X  r%-2d %08X", i, r[i]->u32, i + 1, r[i + 1]->u32,
                    i + 2, r[i + 2]->u32, i + 3, r[i + 3]->u32);
        }

        void describeAddress(const char* what, uint64_t address)
        {
            if (gGuestBase && address >= uint64_t(gGuestBase) && address < uint64_t(gGuestBase) + 0x100000000ull)
                log("crash: %s 0x%016llX = guest address 0x%08llX", what, (unsigned long long)address,
                    (unsigned long long)(address - uint64_t(gGuestBase)));
            else
            {
                log("crash: %s 0x%016llX (not guest memory; guest base 0x%016llX)", what, (unsigned long long)address,
                    (unsigned long long)uint64_t(gGuestBase));
                // The recompiler's indirect-call table sits after the image at 8 bytes per 4-byte instruction,
                // so a call to a non-code address reads far outside guest memory. Work out that address.
                uint64_t offset = address - uint64_t(gGuestBase);
                uint64_t table = uint64_t(PPC_IMAGE_BASE) + PPC_IMAGE_SIZE;
                int64_t delta = int64_t(offset - table);
                if ((delta & 1) == 0)
                    log("crash: if this is an indirect call, its target was guest address 0x%08X",
                        uint32_t(delta / 2 + int64_t(PPC_CODE_BASE)));
            }
        }

#if defined(_WIN32)
        void logSymbol(HANDLE process, DWORD64 address, int frame)
        {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = 255;
            DWORD64 displacement = 0;
            uint64_t module = uint64_t(GetModuleHandleW(nullptr));
            if (SymFromAddr(process, address, &displacement, symbol))
                log("crash:   #%d %s+0x%llX", frame, symbol->Name, (unsigned long long)displacement);
            else
                log("crash:   #%d nfsc.exe+0x%llX", frame, (unsigned long long)(address - module));
        }

        LONG WINAPI onException(EXCEPTION_POINTERS* info)
        {
            auto* record = info->ExceptionRecord;
            // C++ exceptions (ExTerminateThread's thread exit) are handled normally; only report real faults.
            if (record->ExceptionCode == 0xE06D7363)
                return EXCEPTION_CONTINUE_SEARCH;

            LogSync();
            log("crash: exception 0x%08lX at 0x%016llX", record->ExceptionCode, (unsigned long long)record->ExceptionAddress);
            if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
            {
                const char* kind = record->ExceptionInformation[0] == 0 ? "reading" : record->ExceptionInformation[0] == 1 ? "writing" : "executing";
                log("crash: access violation %s", kind);
                describeAddress("target", record->ExceptionInformation[1]);
            }

            logGuestRegisters();
            HANDLE process = GetCurrentProcess();
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            SymInitialize(process, nullptr, TRUE);

            // Walk the host stack from the faulting context.
            CONTEXT context = *info->ContextRecord;
            STACKFRAME64 frame{};
            frame.AddrPC.Offset = context.Rip;   frame.AddrPC.Mode = AddrModeFlat;
            frame.AddrFrame.Offset = context.Rbp; frame.AddrFrame.Mode = AddrModeFlat;
            frame.AddrStack.Offset = context.Rsp; frame.AddrStack.Mode = AddrModeFlat;
            for (int i = 0; i < 16; i++)
            {
                if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &context, nullptr,
                                 SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || frame.AddrPC.Offset == 0)
                    break;
                logSymbol(process, frame.AddrPC.Offset, i);
            }
            std::fflush(stderr);
            return EXCEPTION_EXECUTE_HANDLER;  // let the process end
        }
        // ---- NFSC_WRITE_TRAP=address: finds which code writes a guest word. ----
        // The host page holding it is made read-only; each write fault there is let through by
        // single-stepping the writing instruction with the page writable, and writes that hit the
        // word itself are logged with the writing function's name.
        // NFSC_READ_TRAP=address works the same way for reads (the page is made inaccessible instead).
        uintptr_t gTrapAddress = 0, gTrapPage = 0;
        bool gTrapReads = false;
        std::atomic<int> gTrapReports{0};
        thread_local bool tTrapRearm = false;
        thread_local bool tTrapLogged = false;

        bool protectTrapPage(bool readOnly)
        {
            DWORD old;
            return VirtualProtect(reinterpret_cast<void*>(gTrapPage), 0x1000,
                                  readOnly ? (gTrapReads ? PAGE_NOACCESS : PAGE_READONLY) : PAGE_READWRITE, &old);
        }

        LONG WINAPI onTrap(EXCEPTION_POINTERS* info)
        {
            auto* record = info->ExceptionRecord;
            if (record->ExceptionCode == EXCEPTION_SINGLE_STEP && tTrapRearm)
            {
                tTrapRearm = false;
                if (tTrapLogged)
                {
                    tTrapLogged = false;
                    log("write-trap:   new value 0x%08X", _byteswap_ulong(*reinterpret_cast<uint32_t*>(gTrapAddress)));
                }
                if (gTrapReports.load() < 60) protectTrapPage(true);
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2 ||
                (record->ExceptionInformation[0] != 1 && !(gTrapReads && record->ExceptionInformation[0] == 0)))
                return EXCEPTION_CONTINUE_SEARCH;
            uintptr_t target = record->ExceptionInformation[1];
            if ((target & ~uintptr_t(0xFFF)) != gTrapPage)
                return EXCEPTION_CONTINUE_SEARCH;
            // (The handler reads the page itself below, so let it through first.)
            protectTrapPage(false);
            // Reads are logged once per guest caller (lr), so a word read every frame shows all its readers.
            bool fresh = true;
            if (gTrapReads)
            {
                static uint32_t seenLr[64];
                static int seenCount = 0;
                PPCContext* c = kernel::CurrentContext();
                uint32_t lr = c ? uint32_t(c->lr) : 0;
                for (int i = 0; i < seenCount; i++) fresh &= seenLr[i] != lr;
                if (fresh && seenCount < 64) seenLr[seenCount++] = lr;
            }
            if (fresh && target + 4 > gTrapAddress && target < gTrapAddress + 4 && gTrapReports++ < 60)
            {
                tTrapLogged = true;
                HANDLE process = GetCurrentProcess();
                static bool symbols = (SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS), SymInitialize(process, nullptr, TRUE));
                (void)symbols;
                alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
                auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
                symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                symbol->MaxNameLen = 255;
                DWORD64 displacement = 0;
                const char* name = SymFromAddr(process, info->ContextRecord->Rip, &displacement, symbol) ? symbol->Name : "?";
                PPCContext* ctx = kernel::CurrentContext();
                log("%s-trap: thread %u %s guest 0x%08llX from %s+0x%llX (guest lr 0x%08X, old value 0x%08X)",
                    gTrapReads ? "read" : "write", kernel::CurrentThreadId(),
                    record->ExceptionInformation[0] == 0 ? "reads" : "writes",
                    (unsigned long long)(target - uintptr_t(gGuestBase)), name,
                    (unsigned long long)displacement, ctx ? uint32_t(ctx->lr) : 0,
                    _byteswap_ulong(*reinterpret_cast<uint32_t*>(gTrapAddress)));
                if (ctx && (gTrapReads || gTrapReports.load() <= 12)) log("%s-trap:   guest stack %s", gTrapReads ? "read" : "write", guest::Backtrace(ctx->r1.u32, 10).c_str());
            }
            protectTrapPage(false);
            tTrapRearm = true;
            info->ContextRecord->EFlags |= 0x100;  // trap flag: fault again after this one instruction
            return EXCEPTION_CONTINUE_EXECUTION;
        }
#else
        void onSignal(int signal, siginfo_t* info, void*)
        {
            log("crash: signal %d (%s)", signal, strsignal(signal));
            describeAddress("faulting address", uint64_t(info->si_addr));
            logGuestRegisters();
            std::fflush(stderr);
            _exit(128 + signal);
        }
#endif
    }

    void ArmReadTrap(uint32_t guestAddress)
    {
#if defined(_WIN32)
        static bool added = false;
        if (gTrapAddress) return;  // one trap per run
        gTrapReads = true;
        gTrapAddress = uintptr_t(gGuestBase) + guestAddress;
        gTrapPage = gTrapAddress & ~uintptr_t(0xFFF);
        if (!added) { added = true; AddVectoredExceptionHandler(1, onTrap); }
        protectTrapPage(true);
        log("read-trap: armed on guest 0x%08X", guestAddress);
#else
        (void)guestAddress;
#endif
    }

    void InstallCrashHandler(uint8_t* guestBase)
    {
        gGuestBase = guestBase;
#if defined(_WIN32)
        SetUnhandledExceptionFilter(onException);
        const char* trap = std::getenv("NFSC_WRITE_TRAP");
        if (!trap && (trap = std::getenv("NFSC_READ_TRAP"))) gTrapReads = true;
        if (trap)
        {
            uint32_t guest = uint32_t(std::strtoul(trap, nullptr, 16));
            gTrapAddress = uintptr_t(guestBase) + guest;
            gTrapPage = gTrapAddress & ~uintptr_t(0xFFF);
            AddVectoredExceptionHandler(1, onTrap);
            // Arm it once the game has had time to allocate the memory.
            std::thread([] {
                // NFSC_TRAP_AFTER=seconds: arm only then (e.g. after the data has loaded).
                if (const char* after = std::getenv("NFSC_TRAP_AFTER"))
                    std::this_thread::sleep_for(std::chrono::seconds(std::atoi(after)));
                // Arm as soon as the game has committed the memory (protecting reserved memory fails).
                while (!protectTrapPage(true))
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                log("%s-trap: armed on guest 0x%08llX", gTrapReads ? "read" : "write",
                    (unsigned long long)(gTrapAddress - uintptr_t(gGuestBase)));
            }).detach();
        }
#else
        struct sigaction action{};
        action.sa_sigaction = onSignal;
        action.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &action, nullptr);
        sigaction(SIGBUS, &action, nullptr);
        sigaction(SIGFPE, &action, nullptr);
        sigaction(SIGILL, &action, nullptr);
#endif
    }
}
