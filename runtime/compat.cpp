// C library functions the recompiled code uses that some platforms' C libraries don't have.
#include <cmath>

#if defined(_WIN32)
// roundevenf (C23): round to the nearest integer, ties to even, whatever the current rounding mode.
// glibc has it; Microsoft's C runtime doesn't. XenonRecomp emits it for vector rounding instructions.
extern "C" float roundevenf(float x)
{
    float t = std::trunc(x);
    float d = x - t;
    if (std::fabs(d) == 0.5f)
        return std::fmod(t, 2.0f) == 0.0f ? t : t + std::copysign(1.0f, x);
    return std::round(x);  // also passes NaN and infinity through
}

extern "C" double roundeven(double x)
{
    double t = std::trunc(x);
    double d = x - t;
    if (std::fabs(d) == 0.5)
        return std::fmod(t, 2.0) == 0.0 ? t : t + std::copysign(1.0, x);
    return std::round(x);
}
#endif
