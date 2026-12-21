// Lower the calling thread's CPU priority. Used by the decoder threads (WSPR, FT8/FT4, FST4, CW): their work comes in
// bursts (every WSPR slot, every FT8 cycle) and can fill every core for a few seconds. At a lower priority they
// still use all the idle CPU, but SmartSDR's audio and OctoSkim's own audio receiving go first (VE6KDX 21-Dec:
// SmartSDR's audio broke up while OctoSkim decoded on the same PC).
#pragma once
#ifdef _WIN32
#include <windows.h>
static inline void decoder_thread_priority(void) { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
static inline void decoder_thread_priority(void) { setpriority(PRIO_PROCESS, (id_t) syscall(SYS_gettid), 10); }
#else
static inline void decoder_thread_priority(void) {}
#endif
