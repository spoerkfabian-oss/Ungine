#include "Engine/Core/LoadMonitor.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Renderer/GpuProfiler.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace Engine {

namespace LoadRecording {

std::atomic<bool> g_Enabled{false};

struct Ring {
    static constexpr std::uint64_t kEvents = 1u << 13;

    explicit Ring(std::string_view threadName) : name(threadName) {}

    std::string                 name;
    std::array<Event, kEvents>  events{};
    std::atomic<std::uint64_t> head{0}; // written up to here
    std::uint64_t               open = 0;           // writer: recorded steps that have not ended
    std::atomic<std::uint64_t> tail{0}; // read up to here
    std::atomic<bool>           ended{false};
};

namespace {

struct Rings {
    std::mutex                         mutex;
    std::vector<std::shared_ptr<Ring>> all;
    std::atomic<std::uint64_t>         changes{1};
};

Rings& AllRings()
{
    static Rings& rings = *new Rings; // never destroyed: threads may end after main()
    return rings;
}

std::shared_ptr<Ring> AddRing(std::string_view name)
{
    auto  ring  = std::make_shared<Ring>(name);
    Rings& rings = AllRings();
    std::scoped_lock lock(rings.mutex);
    std::erase_if(rings.all, [](const std::shared_ptr<Ring>& r) { return r->ended.load() && r.use_count() == 1; });
    rings.all.push_back(ring);
    ++rings.changes;
    return ring;
}

thread_local Ring* t_Ring = nullptr;
struct Own { // a registered thread's ring
    std::shared_ptr<Ring> ring;
    Own() = default;
    Own(const Own&)            = delete;
    Own& operator=(const Own&) = delete;
    ~Own()
    {
        if (ring)
            ring->ended.store(true);
        t_Ring = nullptr;
    }
};
thread_local Own t_Own;

std::int64_t Now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }

} // namespace

void RegisterThread(std::string_view name)
{
    if (t_Own.ring && t_Own.ring->name == name && !t_Own.ring->ended.load())
        return;
    if (t_Own.ring)
        t_Own.ring->ended.store(true);
    t_Own.ring = AddRing(name);
    t_Ring     = t_Own.ring.get();
}

Ring* PrepareThread(std::string_view name) { return AddRing(name).get(); } // the list keeps it: it never ends

ThreadScope::ThreadScope(Ring* ring) : m_Previous(t_Ring) { t_Ring = ring; }
ThreadScope::~ThreadScope() { t_Ring = m_Previous; }

bool Begin(const char* name, bool wait)
{
    Ring* ring = t_Ring;
    if (!ring)
        return false;
    const std::uint64_t head = ring->head.load(std::memory_order_relaxed);
    // Room for this step, its end and the ends of all open ones, or not at all.
    if (head - ring->tail.load(std::memory_order_acquire) + ring->open + 2 > Ring::kEvents)
        return false;
    ring->events[head % Ring::kEvents] = {.name = name, .ticks = (Now() & ~std::int64_t{1}) | (wait ? 1 : 0)};
    ring->head.store(head + 1, std::memory_order_release);
    ++ring->open;
    return true;
}

void End()
{
    Ring*               ring = t_Ring;
    const std::uint64_t head = ring->head.load(std::memory_order_relaxed);
    ring->events[head % Ring::kEvents] = {.name = nullptr, .ticks = Now()};
    ring->head.store(head + 1, std::memory_order_release);
    --ring->open;
}

} // namespace LoadRecording

namespace {

constexpr std::size_t kUsualFrames   = 60; // what a hitch is compared with
constexpr int         kGpuFrames     = 6;  // later GPU times do not come any more
constexpr double      kSampleSeconds = 0.5;

float Milliseconds(std::int64_t nanoseconds) { return static_cast<float>(static_cast<double>(nanoseconds) * 1e-6); }

struct Item {
    const char*   name;
    float         ms;
    std::uint16_t depth;
    bool          wait;
};

// Adds up the items of several frames by their place in the tree.
class Summary {
public:
    void Begin() { m_Frame.assign(m_Rows.size(), 0.0f), ++m_Frames; }
    void Add(const Item& item)
    {
        m_Path.resize(std::min<std::size_t>(m_Path.size(), item.depth));
        const int parent = m_Path.empty() ? -1 : m_Path.back();
        // Mostly the same literal: compared as text only when it is not (the same name in another file).
        auto found = std::ranges::find_if(m_Rows, [&](const LoadSummaryRow& row) { return row.parent == parent && row.name == item.name; });
        if (found == m_Rows.end())
            found = std::ranges::find_if(m_Rows, [&](const LoadSummaryRow& row) { return row.parent == parent && std::string_view(row.name) == item.name; });
        if (found == m_Rows.end()) {
            m_Rows.push_back({.name = item.name, .parent = parent, .depth = item.depth, .wait = item.wait});
            m_Frame.push_back(0.0f);
            found = m_Rows.end() - 1;
        }
        const auto index = static_cast<std::size_t>(found - m_Rows.begin());
        m_Frame[index] += item.ms;
        found->average += item.ms;
        found->calls += 1.0f;
        m_Path.push_back(static_cast<int>(index));
    }
    void EndFrame()
    {
        m_Path.clear();
        for (std::size_t i = 0; i < m_Rows.size(); ++i)
            m_Rows[i].highest = std::max(m_Rows[i].highest, m_Frame[i]);
    }
    // Parents directly before their children.
    [[nodiscard]] std::vector<LoadSummaryRow> Rows() const
    {
        std::vector<LoadSummaryRow> out;
        const auto                  add = [&](const auto& self, int parent, int outParent) -> void {
            for (std::size_t i = 0; i < m_Rows.size(); ++i) {
                if (m_Rows[i].parent != parent)
                    continue;
                LoadSummaryRow row = m_Rows[i];
                row.parent         = outParent;
                row.average /= static_cast<float>(m_Frames);
                row.calls /= static_cast<float>(m_Frames);
                out.push_back(row);
                self(self, static_cast<int>(i), static_cast<int>(out.size()) - 1);
            }
        };
        if (m_Frames > 0)
            add(add, -1, -1);
        return out;
    }

private:
    std::vector<LoadSummaryRow> m_Rows;
    std::vector<float>          m_Frame; // this frame's ms of each row
    std::vector<int>            m_Path;  // rows of the open parents
    std::uint32_t               m_Frames = 0;
};

const LoadThread* FindThread(const LoadFrame& frame, std::string_view name)
{
    const auto it = std::ranges::find(frame.threads, name, &LoadThread::name);
    return it == frame.threads.end() ? nullptr : &*it;
}

void AddThread(Summary& summary, const LoadThread& thread)
{
    summary.Begin();
    for (const LoadStep& s : thread.steps)
        summary.Add({s.name, s.ms, s.depth, s.wait});
    summary.EndFrame();
}

void AddPasses(Summary& summary, const LoadFrame& frame)
{
    summary.Begin();
    for (const LoadPass& p : frame.passes)
        summary.Add({p.name, p.ms, p.depth, false});
    summary.EndFrame();
}

// The step that explains most of the extra time: down the tree as long as one child has most of it.
struct Extra {
    const LoadSummaryRow* row = nullptr;
    float                 ms  = 0.0f;
};
Extra Largest(const std::vector<LoadSummaryRow>& now, const std::vector<LoadSummaryRow>& usual, bool waits)
{
    const auto path = [](const std::vector<LoadSummaryRow>& rows, int i) {
        std::string text;
        for (; i >= 0; i = rows[static_cast<std::size_t>(i)].parent)
            text += std::string(rows[static_cast<std::size_t>(i)].name) + '\n';
        return text;
    };
    std::map<std::string, float> before;
    for (std::size_t i = 0; i < usual.size(); ++i)
        before[path(usual, static_cast<int>(i))] = usual[i].average;
    Extra best;
    int   parent = -1;
    for (bool deeper = true; deeper;) {
        deeper = false;
        Extra largest;
        int   index = -1;
        for (std::size_t i = 0; i < now.size(); ++i) {
            if (now[i].parent != parent || (now[i].wait && !waits))
                continue;
            const auto  it    = before.find(path(now, static_cast<int>(i)));
            const float extra = now[i].average - (it == before.end() ? 0.0f : it->second);
            if (extra > largest.ms) {
                largest = {&now[i], extra};
                index   = static_cast<int>(i);
            }
        }
        if (largest.row && (!best.row || largest.ms > 0.6f * best.ms)) {
            best   = largest;
            parent = index;
            deeper = true;
        }
    }
    return best;
}

} // namespace

LoadMonitor::~LoadMonitor() { SetRecording(false); }

void LoadMonitor::SetRecording(bool recording)
{
    if (recording == m_Recording)
        return;
    m_Recording = recording;
    if (recording && !LoadRecording::t_Ring)
        LoadRecording::RegisterThread("Main");
    LoadRecording::g_Enabled.store(recording);
    m_FrameStart = 0; // the first EndFrame only begins
}

void LoadMonitor::SkipTime() { m_FrameStart = 0; }

void LoadMonitor::UpdateReaders()
{
    LoadRecording::Rings& rings = LoadRecording::AllRings();
    // Ended threads go once they are read to the end.
    std::erase_if(m_Readers, [](const Reader& r) {
        return r.ring->ended.load() && r.ring->tail.load() == r.ring->head.load();
    });
    if (const std::uint64_t changes = rings.changes.load(); changes != m_RingsSeen) {
        std::scoped_lock lock(rings.mutex);
        m_RingsSeen = rings.changes.load();
        for (const auto& ring : rings.all)
            if (!ring->ended.load() && std::ranges::none_of(m_Readers, [&](const Reader& r) { return r.ring == ring; }))
                m_Readers.push_back({.ring = ring, .open = {}});
    }
    // The main thread first, then by name.
    const LoadRecording::Ring* main = LoadRecording::t_Ring;
    std::ranges::stable_sort(m_Readers, [&](const Reader& a, const Reader& b) {
        return std::pair(a.ring.get() != main, std::string_view(a.ring->name)) < std::pair(b.ring.get() != main, std::string_view(b.ring->name));
    });
}

void LoadMonitor::Read(Reader& reader, std::int64_t begin, std::int64_t end, LoadThread& out) const
{
    using LoadRecording::Event;
    using LoadRecording::Ring;
    Ring& ring = *reader.ring;
    out.name   = ring.name;
    std::vector<std::size_t> steps; // of the open ones
    const auto               add = [&](const Reader::Open& o) {
        steps.push_back(out.steps.size());
        out.steps.push_back({.name  = o.name,
                             .start = Milliseconds(std::max(o.start, begin) - begin),
                             .ms    = 0.0f,
                             .depth = static_cast<std::uint16_t>(steps.size() - 1),
                             .wait  = o.wait});
    };
    const auto finish = [&](std::int64_t at) {
        LoadStep& step = out.steps[steps.back()];
        step.ms        = std::max(Milliseconds(at - std::max(reader.open.back().start, begin)), 0.0f);
    };
    for (const Reader::Open& o : reader.open)
        add(o);
    const std::uint64_t head = ring.head.load(std::memory_order_acquire);
    std::uint64_t       tail = ring.tail.load(std::memory_order_relaxed);
    for (; tail != head; ++tail) {
        const Event& event = ring.events[tail % Ring::kEvents];
        if (event.ticks > end)
            break; // belongs to the next frame
        if (event.name) {
            reader.open.push_back({event.name, event.ticks, (event.ticks & 1) != 0});
            add(reader.open.back());
        } else {
            finish(event.ticks);
            steps.pop_back();
            reader.open.pop_back();
        }
    }
    ring.tail.store(tail, std::memory_order_release);
    for (std::size_t i = reader.open.size(); i-- > 0;) { // still running
        LoadStep& step = out.steps[steps[i]];
        step.ms        = std::max(Milliseconds(end - std::max(reader.open[i].start, begin)), 0.0f);
    }
    int waiting = -1; // depth of the wait the next steps are in
    for (const LoadStep& step : out.steps) {
        if (waiting >= 0 && step.depth <= waiting)
            waiting = -1;
        if (step.depth == 0)
            out.busyMs += step.ms;
        if (step.wait && waiting < 0) {
            out.busyMs -= step.ms;
            waiting = step.depth;
        }
    }
    out.busyMs = std::max(out.busyMs, 0.0f);
}

void LoadMonitor::SampleProcess(std::int64_t now)
{
    const double since = static_cast<double>(now - m_SampleTime) * 1e-9;
    if (m_SampleTime != 0 && since < kSampleSeconds)
        return;
    const ProcessUsage usage = QueryProcessUsage();
    if (m_SampleTime != 0) {
        const double cores = std::max(std::thread::hardware_concurrency(), 1u);
        m_CpuPercent       = static_cast<float>(std::clamp((usage.cpuSeconds - m_SampleCpu) / since / cores, 0.0, 1.0) * 100.0);
    }
    m_SampleTime = now;
    m_SampleCpu  = usage.cpuSeconds;
    m_Memory     = usage.memory;
}

void LoadMonitor::EndFrame(const GpuProfiler* gpu, std::uint64_t videoMemory)
{
    if (!m_Recording)
        return;
    const std::int64_t now = LoadRecording::Now();
    UpdateReaders();
    const bool first = m_FrameStart == 0;
    LoadFrame  frame;
    frame.threads.reserve(m_Readers.size());
    const std::int64_t begin = first ? now : m_FrameStart;
    for (Reader& reader : m_Readers) {
        LoadThread thread;
        Read(reader, begin, now, thread);
        frame.threads.push_back(std::move(thread));
    }
    m_FrameStart = now;
    SampleProcess(now);
    if (first) {
        if (m_Start == 0)
            m_Start = now;
        return;
    }
    frame.number      = ++m_Number;
    frame.seconds     = static_cast<double>(now - m_Start) * 1e-9;
    frame.frameMs     = Milliseconds(now - begin);
    frame.cpuMs       = frame.threads.empty() ? 0.0f : frame.threads.front().busyMs;
    frame.cpuPercent  = m_CpuPercent;
    frame.memory      = m_Memory;
    frame.videoMemory = videoMemory;
    frame.gpuSerial   = gpu ? gpu->FrameSerial() : 0;
    m_Frames.push_back(std::move(frame));
    if (m_Frames.size() > kHistory)
        m_Frames.pop_front();

    // The GPU times that came with this frame belong to one some frames ago.
    if (gpu && gpu->ResultsSerial() != 0) {
        for (std::size_t i = m_Frames.size(); i-- > 0 && m_Frames.size() - i <= static_cast<std::size_t>(kGpuFrames);) {
            LoadFrame& of = m_Frames[i];
            if (of.gpuSerial != gpu->ResultsSerial() || of.gpuMs >= 0.0f)
                continue;
            of.gpuMs = 0.0f;
            for (const GpuTiming& t : gpu->Results()) {
                of.passes.push_back({.name = t.name, .ms = static_cast<float>(t.milliseconds), .depth = static_cast<std::uint16_t>(t.depth)});
                of.gpuMs += t.depth == 0 ? static_cast<float>(t.milliseconds) : 0.0f;
            }
            break;
        }
    }
    FindHitches();
}

void LoadMonitor::FindHitches()
{
    while (m_Checked < m_Number) {
        const std::uint64_t oldest = m_Frames.front().number;
        m_Checked                  = std::max(m_Checked, oldest - 1);
        const std::size_t index    = static_cast<std::size_t>(m_Checked + 1 - oldest);
        const LoadFrame&  frame    = m_Frames[index];
        if (frame.gpuSerial != 0 && frame.gpuMs < 0.0f && m_Number - frame.number < static_cast<std::uint64_t>(kGpuFrames))
            return; // its GPU times are still to come
        ++m_Checked;
        if (index < kUsualFrames)
            continue;
        std::array<float, kUsualFrames> times{};
        for (std::size_t i = 0; i < kUsualFrames; ++i)
            times[i] = m_Frames[index - 1 - i].frameMs;
        std::ranges::nth_element(times, times.begin() + kUsualFrames / 2);
        const float usual = times[kUsualFrames / 2];
        if (frame.frameMs < std::max(1.5f * usual, usual + 4.0f))
            continue;

        const float extra = frame.frameMs - usual;
        Summary     cpuNow, cpuUsual, gpuNow, gpuUsual;
        float       gpuUsualMs = 0.0f;
        int         gpuFrames  = 0;
        for (std::size_t i = index - kUsualFrames; i < index; ++i) {
            if (!m_Frames[i].threads.empty())
                AddThread(cpuUsual, m_Frames[i].threads.front());
            if (m_Frames[i].gpuMs >= 0.0f) {
                AddPasses(gpuUsual, m_Frames[i]);
                gpuUsualMs += m_Frames[i].gpuMs;
                ++gpuFrames;
            }
        }
        if (!frame.threads.empty())
            AddThread(cpuNow, frame.threads.front());
        if (frame.gpuMs >= 0.0f)
            AddPasses(gpuNow, frame);
        const auto  cpuRows = cpuNow.Rows(), cpuBefore = cpuUsual.Rows(), gpuRows = gpuNow.Rows(), gpuBefore = gpuUsual.Rows();
        const Extra cpu      = Largest(cpuRows, cpuBefore, false);
        const Extra pass     = Largest(gpuRows, gpuBefore, false);
        const float gpuExtra = frame.gpuMs >= 0.0f && gpuFrames > 0 ? frame.gpuMs - gpuUsualMs / static_cast<float>(gpuFrames) : 0.0f;

        LoadHitch hitch{.frame = frame, .usualMs = usual, .cause = {}};
        if (cpu.row && cpu.ms > 0.4f * extra && cpu.ms >= gpuExtra)
            hitch.cause = std::format("Processor: {} +{:.1f} ms", cpu.row->name, cpu.ms);
        else if (pass.row && gpuExtra > 0.4f * extra)
            hitch.cause = std::format("Graphics card: {} +{:.1f} ms", pass.row->name, pass.ms);
        else if (std::max(frame.gpuMs, frame.cpuMs) > 0.85f * usual && frame.frameMs < 3.5f * usual) // missed a picture or two of it
            hitch.cause = std::format("Just too late for the screen: {} {:.1f} ms", frame.gpuMs > frame.cpuMs ? "graphics card" : "processor",
                                      std::max(frame.gpuMs, frame.cpuMs));
        else
            hitch.cause = "Not by Ungine: waited for the screen, the system or another program";
        m_Hitches.push_back(std::move(hitch));
        if (m_Hitches.size() > kHitches)
            m_Hitches.pop_front();
    }
}

std::vector<LoadSummaryRow> LoadMonitor::SummarizeThread(std::string_view thread, std::size_t count) const
{
    Summary summary;
    for (std::size_t i = m_Frames.size() - std::min(count, m_Frames.size()); i < m_Frames.size(); ++i)
        if (const LoadThread* t = FindThread(m_Frames[i], thread))
            AddThread(summary, *t);
    return summary.Rows();
}

std::vector<LoadSummaryRow> LoadMonitor::SummarizePasses(std::size_t count) const
{
    Summary summary;
    for (std::size_t i = m_Frames.size() - std::min(count, m_Frames.size()); i < m_Frames.size(); ++i)
        if (m_Frames[i].gpuMs >= 0.0f)
            AddPasses(summary, m_Frames[i]);
    return summary.Rows();
}

std::vector<LoadSummaryRow> LoadMonitor::SummarizeThread(const LoadFrame& frame, std::string_view thread)
{
    Summary summary;
    if (const LoadThread* t = FindThread(frame, thread))
        AddThread(summary, *t);
    return summary.Rows();
}

std::vector<LoadSummaryRow> LoadMonitor::SummarizePasses(const LoadFrame& frame)
{
    Summary summary;
    AddPasses(summary, frame);
    return summary.Rows();
}

std::string LoadMonitor::Csv() const
{
    // Columns in the order they first appear; the path tells equal names apart.
    std::vector<std::string>           columns;
    std::map<std::string, std::size_t> known;
    std::vector<std::map<std::size_t, float>> lines;
    for (const LoadFrame& frame : m_Frames) {
        std::map<std::size_t, float>& line = lines.emplace_back();
        std::vector<std::string>      path;
        const auto                    add = [&](std::string_view root, const char* name, std::size_t depth, float ms) {
            path.resize(std::min(path.size(), depth));
            path.push_back((path.empty() ? std::string(root) : path.back()) + " > " + name);
            const auto [it, added] = known.try_emplace(path.back(), columns.size());
            if (added)
                columns.push_back(path.back());
            line[it->second] += ms;
        };
        for (const LoadThread& t : frame.threads) {
            path.clear();
            for (const LoadStep& s : t.steps)
                add(t.name, s.name, s.depth, s.ms);
        }
        path.clear();
        for (const LoadPass& p : frame.passes)
            add("Graphics card", p.name, p.depth, p.ms);
    }
    std::string out = "frame,seconds,frame ms,processor ms,graphics card ms,processor %,memory MB,video memory MB";
    for (const std::string& c : columns)
        out += ",\"" + c + '"';
    out += '\n';
    for (std::size_t i = 0; i < m_Frames.size(); ++i) {
        const LoadFrame& f = m_Frames[i];
        out += std::format("{},{:.3f},{:.3f},{:.3f},{},{:.1f},{:.1f},{:.1f}", f.number, f.seconds, f.frameMs, f.cpuMs,
                           f.gpuMs >= 0.0f ? std::format("{:.3f}", f.gpuMs) : std::string(), f.cpuPercent,
                           static_cast<double>(f.memory) / 1048576.0, static_cast<double>(f.videoMemory) / 1048576.0);
        for (std::size_t c = 0; c < columns.size(); ++c) {
            const auto it = lines[i].find(c);
            out += it == lines[i].end() ? std::string(",") : std::format(",{:.3f}", it->second);
        }
        out += '\n';
    }
    return out;
}

bool LoadMonitor::SaveCsv(const std::filesystem::path& file, std::string* error) const { return WriteFileAtomic(file, Csv(), error); }

} // namespace Engine
