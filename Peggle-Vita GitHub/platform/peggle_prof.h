#pragma once
// Loading-time profiler. Every line it writes starts with "[prof]". Debug builds only (PEGGLE_DEBUG=ON sh vita/build.sh): in a release build PPROF compiles to nothing.
#include <cstdio>
#include <atomic>
#include <chrono>
#ifdef __vita__
#include <psp2/kernel/processmgr.h>
inline unsigned long long peggle_prof_us() { return (unsigned long long)sceKernelGetProcessTimeWide(); }   // microseconds since the process started
#else
inline unsigned long long peggle_prof_us()
{
    static const auto t0 = std::chrono::steady_clock::now();
    return (unsigned long long)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
}
#endif
inline unsigned peggle_prof_ms() { return (unsigned)(peggle_prof_us() / 1000ULL); }
#ifdef PEGGLE_RELEASE
#define PPROF(...) do { if (0) std::fprintf(stderr, __VA_ARGS__); } while (0)   // release build: loading-time profile lines are compiled out (still type-checked)
#else
#define PPROF(...) do { std::fprintf(stderr, "[prof] "); std::fprintf(stderr, __VA_ARGS__); std::fflush(stderr); } while (0)
#endif

// running totals (all threads)
inline std::atomic<unsigned long long> g_prof_read_us{0}, g_prof_decode_us{0}, g_prof_gap_us{0}, g_prof_images{0};
inline std::atomic<unsigned long long> g_prof_pump_us{0}, g_prof_pump_jobs{0}, g_prof_pumps{0}, g_prof_backlog_max{0};
inline std::atomic<unsigned long long> g_prof_wait_us{0}, g_prof_waits{0};
