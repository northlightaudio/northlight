#pragma once

// Scheduling for the engine's own threads. The audio callback thread belongs to the
// device driver and is left alone.
//
// Windows: render workers join the Multimedia Class Scheduler Service (MMCSS) "Pro
// Audio" task. That moves them into the real-time priority band, above anything an
// ordinary process can reach. Windows boosts a busy normal thread (after I/O, or
// when its window is in front) as high as THREAD_PRIORITY_TIME_CRITICAL, so a
// compiler could otherwise tie with a worker and delay the block every other worker
// is waiting on. If MMCSS is unavailable the thread falls back to time-critical.
// The disk thread runs at THREAD_PRIORITY_HIGHEST: above normal work so a busy
// machine cannot starve the streaming windows, below the render workers so reading
// files never takes a core from rendering.
//
// Linux: render workers run SCHED_FIFO at realtimePriority, set directly when the
// user may (RLIMIT_RTPRIO, as the audio group usually grants, or CAP_SYS_NICE) and
// otherwise asked of rtkit (RtKit.h), which grants SCHED_RR (with
// SCHED_RESET_ON_FORK) and caps the priority at its own maximum.
// Without either they stay normal threads. The disk thread gets nice level
// diskThreadNice the same two ways: above normal work, below the real-time workers.
//
// macOS: render workers get the Mach time-constraint policy, the class Core Audio's own
// callback thread runs in, with the numbers below. It needs no permission. They do
// not join the device's audio workgroup, so the system does not yet schedule them
// against the callback's deadline. The disk thread runs at the user-initiated quality
// of service: above default work, below the time-constraint band.
//
// Elsewhere both are no-ops.

namespace northlight::rt
{

// The render workers' SCHED_FIFO priority on Linux (1 to 99): in the range audio
// servers give their own and their clients' threads, so a worker sits near the
// callback thread it renders for and far above normal work. rtkit lowers it to
// its own maximum.
inline constexpr int realtimePriority = 70;
// The disk thread's nice level on Linux.
inline constexpr int diskThreadNice = -10;
// The render workers' time constraint on macOS: in each period a worker needs up to
// `computation` of a core and must have had it within `constraint`. The pool starts
// before a device's block size is known and outlives changes to it, so these suit a
// common block (512 samples at 48 kHz) rather than follow the device.
inline constexpr double workerPeriodMs = 10.0;
inline constexpr double workerComputationMs = 5.0;
inline constexpr double workerConstraintMs = 10.0;

class ScopedProAudioThread
{
public:
    ScopedProAudioThread() noexcept;
    ~ScopedProAudioThread() noexcept;

    ScopedProAudioThread(const ScopedProAudioThread&) = delete;
    ScopedProAudioThread& operator=(const ScopedProAudioThread&) = delete;

    // True when the thread got real-time scheduling: it joined MMCSS on Windows,
    // runs SCHED_FIFO or SCHED_RR on Linux, or has the time-constraint policy on
    // macOS. False when it fell back.
    bool isRealtime() const noexcept { return realtime_; }

private:
    bool realtime_ = false;
#if defined(_WIN32)
    void* task_ = nullptr; // the AVRT task handle
#endif
};

// What a real-time worker is called in diagnostics: "MMCSS" on Windows, where
// joining it is what the count means, else "real-time".
const char* realtimeSchedulingName() noexcept;

void raiseDiskThreadPriority() noexcept;

} // namespace northlight::rt
