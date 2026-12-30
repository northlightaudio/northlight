#pragma once

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#include <xmmintrin.h>
#define NORTHLIGHT_HAS_SSE_CSR 1
#elif defined(__aarch64__)
#include <cstdint>
#define NORTHLIGHT_HAS_ARM_FPCR 1
#endif

// Sets flush-to-zero and denormals-are-zero on the calling thread for the lifetime
// of the object and restores the previous state afterwards. JUCE-free equivalent of
// juce::ScopedNoDenormals for engine worker threads. On 64-bit ARM (GCC and Clang) one
// bit of the floating-point control register does both.

namespace northlight::rt
{

class ScopedFlushDenormals
{
public:
    ScopedFlushDenormals() noexcept
    {
#if defined(NORTHLIGHT_HAS_SSE_CSR)
        saved_ = _mm_getcsr();
        _mm_setcsr(saved_ | 0x8040u); // FTZ (bit 15) | DAZ (bit 6)
#elif defined(NORTHLIGHT_HAS_ARM_FPCR)
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(saved_));
        write(saved_ | (std::uint64_t{1} << 24)); // FZ
#endif
    }

    ~ScopedFlushDenormals() noexcept
    {
#if defined(NORTHLIGHT_HAS_SSE_CSR)
        _mm_setcsr(saved_);
#elif defined(NORTHLIGHT_HAS_ARM_FPCR)
        write(saved_);
#endif
    }

    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;

private:
#if defined(NORTHLIGHT_HAS_SSE_CSR)
    unsigned int saved_ = 0;
#elif defined(NORTHLIGHT_HAS_ARM_FPCR)
    static void write(std::uint64_t fpcr) noexcept { __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr)); }
    std::uint64_t saved_ = 0;
#endif
};

} // namespace northlight::rt
