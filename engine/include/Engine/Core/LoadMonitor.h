#pragma once
// What the program spends its time on, for the editor's Load window and the display in games: every measured step of
// every thread and every pass on the graphics card, frame by frame. Works in every build and needs no other program.
//
// The measuring points are the PROFILE_* macros (Profiling.h), which Timesaver shares. While nobody records they cost
// one check; while recording two clock reads and two writes into the thread's own ring. They never lock, allocate or
// wait, so they are fine on the audio thread, too.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

class GpuProfiler;

namespace LoadRecording {

using Clock = std::chrono::steady_clock;

struct Event { // name: a step begins; null: the last one that began ends
    const char*  name  = nullptr;
    std::int64_t ticks = 0; // nanoseconds of the clock; begin of a waiting step: bit 0 set
};

struct Ring; // one thread writes, the monitor reads

extern std::atomic<bool> g_Enabled;

/// Setup, not on the audio thread: gives the calling thread a ring; it goes when the thread ends.
void RegisterThread(std::string_view name);
/// Setup for a thread that a library runs: the library's callback holds a ThreadScope with it. Lives as long as the program.
[[nodiscard]] Ring* PrepareThread(std::string_view name);

class ThreadScope {
public:
    explicit ThreadScope(Ring* ring);
    ~ThreadScope();
    ThreadScope(const ThreadScope&)            = delete;
    ThreadScope& operator=(const ThreadScope&) = delete;

private:
    Ring* m_Previous;
};

[[nodiscard]] bool Begin(const char* name, bool wait); // false: not recorded, no End
void               End();

// Measures to the end of the block. `name`: a string literal.
class Zone {
public:
    explicit Zone(const char* name, bool wait = false)
        : m_Recorded(g_Enabled.load(std::memory_order_relaxed) && Begin(name, wait))
    {
    }
    ~Zone()
    {
        if (m_Recorded)
            End();
    }
    Zone(const Zone&)            = delete;
    Zone& operator=(const Zone&) = delete;

private:
    bool m_Recorded;
};

} // namespace LoadRecording

struct LoadStep {
    const char*   name  = nullptr;
    float         start = 0.0f; // ms after the start of the frame
    float         ms    = 0.0f; // within this frame
    std::uint16_t depth = 0;    // 0: not inside another step
    bool          wait  = false; // for the graphics card or the screen, not work
};

struct LoadThread {
    std::string           name;
    float                 busyMs = 0.0f; // in steps, without waiting
    std::vector<LoadStep> steps;         // in the order they began: parents before their children
};

struct LoadPass { // on the graphics card
    const char*   name  = nullptr;
    float         ms    = 0.0f;
    std::uint16_t depth = 0;
};

struct LoadFrame {
    std::uint64_t           number     = 0;
    double                  seconds    = 0.0;  // since recording began
    float                   frameMs    = 0.0f; // from the end of the frame before to the end of this one
    float                   cpuMs      = 0.0f; // busyMs of the main thread
    float                   gpuMs      = -1.0f; // < 0: not known (yet: it arrives some frames later)
    float                   cpuPercent = 0.0f; // of all processor cores, by this program
    std::uint64_t           memory     = 0;    // bytes, of this program
    std::uint64_t           videoMemory = 0;   // bytes, of this program
    std::uint64_t           gpuSerial  = 0;
    std::vector<LoadThread> threads; // the main thread first
    std::vector<LoadPass>   passes;
};

// One line of the steps or passes of several frames, with its place among the others.
struct LoadSummaryRow {
    const char*   name    = nullptr;
    int           parent  = -1;
    std::uint16_t depth   = 0;
    bool          wait    = false;
    float         average = 0.0f; // ms per frame
    float         highest = 0.0f; // ms in one frame
    float         calls   = 0.0f; // per frame
};

struct LoadHitch {
    LoadFrame   frame;
    float       usualMs = 0.0f; // frames before it
    std::string cause;
};

class LoadMonitor {
public:
    static constexpr std::size_t kHistory = 1200; // frames: 20 s at 60 FPS
    static constexpr std::size_t kHitches = 50;

    LoadMonitor() = default;
    ~LoadMonitor();
    LoadMonitor(const LoadMonitor&)            = delete;
    LoadMonitor& operator=(const LoadMonitor&) = delete;

    /// Records from the next frame on. One monitor records at a time. Keeps what it has when switched off.
    void               SetRecording(bool recording);
    [[nodiscard]] bool Recording() const { return m_Recording; }

    /// The calling thread is the main thread. `gpu` may be null.
    void EndFrame(const GpuProfiler* gpu, std::uint64_t videoMemory = 0);
    /// What was between the last EndFrame and now is not a frame (the window was minimized).
    void SkipTime();

    [[nodiscard]] const std::deque<LoadFrame>& Frames() const { return m_Frames; } // oldest first
    [[nodiscard]] const std::deque<LoadHitch>& Hitches() const { return m_Hitches; }
    void                                       ClearHitches() { m_Hitches.clear(); }

    /// Averages over the newest `count` frames. Steps with the same name in the same place are one row.
    [[nodiscard]] std::vector<LoadSummaryRow> SummarizeThread(std::string_view thread, std::size_t count) const;
    [[nodiscard]] std::vector<LoadSummaryRow> SummarizePasses(std::size_t count) const; // of frames with GPU times

    [[nodiscard]] static std::vector<LoadSummaryRow> SummarizeThread(const LoadFrame& frame, std::string_view thread);
    [[nodiscard]] static std::vector<LoadSummaryRow> SummarizePasses(const LoadFrame& frame);

    /// All frames as a table: one line per frame, one column per step and pass.
    [[nodiscard]] std::string Csv() const;
    [[nodiscard]] bool        SaveCsv(const std::filesystem::path& file, std::string* error = nullptr) const;

private:
    struct Reader { // the open steps of a thread, from frame to frame
        std::shared_ptr<LoadRecording::Ring> ring;
        struct Open {
            const char*  name;
            std::int64_t start;
            bool         wait;
        };
        std::vector<Open> open;
    };

    void Read(Reader& reader, std::int64_t begin, std::int64_t end, LoadThread& out) const;
    void UpdateReaders();
    void SampleProcess(std::int64_t now);
    void FindHitches();

    bool                  m_Recording = false;
    std::vector<Reader>   m_Readers;
    std::uint64_t         m_RingsSeen = 0; // changes of the list of threads
    std::deque<LoadFrame> m_Frames;
    std::deque<LoadHitch> m_Hitches;
    std::int64_t          m_Start = 0, m_FrameStart = 0; // 0: none
    std::uint64_t         m_Number = 0;
    std::uint64_t         m_Checked = 0; // frames up to this number were looked at for hitches
    std::int64_t          m_SampleTime = 0;
    double                m_SampleCpu  = 0.0;
    float                 m_CpuPercent = 0.0f;
    std::uint64_t         m_Memory     = 0;
};

} // namespace Engine
