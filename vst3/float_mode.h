// Numbers too small for a float's normal form taken for zero, as the plug-in plays: on x86-64 SSE's "flush to zero"
// and "denormals are zero" (MXCSR), on ARM64 - Apple's processors - the FZ bit of FPCR, which does both. The same
// arithmetic on both, so that the plug-in gives the same bits wherever it runs.
#pragma once

#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <xmmintrin.h>
#endif

namespace float_mode {

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
using Word = unsigned int;
constexpr Word kFlush = 0x8040u;                    // FTZ (bit 15) and DAZ (bit 6)
inline Word Read() { return _mm_getcsr(); }
inline void Write(Word word) { _mm_setcsr(word); }
#elif defined(__aarch64__)
using Word = std::uint64_t;
constexpr Word kFlush = Word{1} << 24;             // FPCR.FZ: denormal inputs and results are zero
inline Word Read() {
    Word word;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(word));
    return word;
}
inline void Write(Word word) { __asm__ __volatile__("msr fpcr, %0" : : "r"(word)); }
#else
#error "float_mode.h: a processor whose float mode is not known here"
#endif

/// While it lives, small numbers are zero (`flushed`) or kept (not); the mode before comes back after.
class Scope {
  public:
    explicit Scope(bool flushed) : before_(Read()) { Write(flushed ? (before_ | kFlush) : (before_ & ~kFlush)); }
    ~Scope() { Write(before_); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    Word before_;
};

}  // namespace float_mode
