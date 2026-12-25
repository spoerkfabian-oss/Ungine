// trace_client.hpp: records zones, frame marks and counters from C++ programs into Timesaver's
// `.trace` format, into a file or live to `trace-app live` on 127.0.0.1.
//
// One header, no dependencies, C++17. In exactly one .cpp file of the program write
//
//     #define TIMESAVER_IMPLEMENTATION
//     #include "trace_client.hpp"
//
// Everything is compiled only if ENABLE_TIMESAVER is defined (for example with
// `-DENABLE_TIMESAVER` or the CMake option TIMESAVER_ENABLE). Without it the macros expand to
// nothing and the functions are empty inline stubs: a normal build has zero overhead and needs
// no #ifdef at the call sites.
//
//     timesaver::set_program("My game", "1.4"); // name and build for the viewer (optional)
//     timesaver::start_live();                 // or timesaver::start_file("run.trace")
//     timesaver::register_thread("Main");      // setup: once per thread, before its loop
//     while (running) {
//         TS_ZONE("Update");
//         { TS_ZONE_COLOR("Render", 80, 160, 255); render(); }
//         TS_COUNTER("Draw calls", drawCalls);
//         TS_FRAME();
//     }
//     timesaver::finish();
//
// Real-time threads: TS_ZONE, TS_ZONE_COLOR, TS_FRAME, TS_FRAME_NAMED and TS_COUNTER never
// allocate, lock, wait, do I/O or throw. On a thread that is not registered they do nothing.
// When a thread records faster than the background thread writes, events are dropped and
// counted; zones always stay balanced. start_*, register_thread, intern and finish are setup
// calls: they allocate and may wait.
//
// Live: start_live never fails because no viewer is there. A background thread tries to connect
// once a second; threads record only while a viewer is connected. A viewer that goes away costs
// the program nothing; a new one gets a complete trace from then on.
//
// The format is described in docs/FORMAT.md of the Timesaver repository.

#ifndef TIMESAVER_TRACE_CLIENT_HPP
#define TIMESAVER_TRACE_CLIENT_HPP

#include <cstddef>
#include <cstdint>

namespace timesaver {

/// The port `trace-app live` listens on unless told otherwise.
inline constexpr std::uint16_t kDefaultPort = 47800;

/// A name of a zone, frame series or counter. The text must live as long as the program
/// (a string literal); use intern() for texts made at run time.
class Name {
public:
    constexpr explicit Name(const char* text) noexcept : m_text(text), m_color(0) {}
    constexpr Name(const char* text, std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept
        : m_text(text),
          m_color(0x01000000u | (static_cast<std::uint32_t>(r) << 16) |
                  (static_cast<std::uint32_t>(g) << 8) | static_cast<std::uint32_t>(b))
    {
    }
    constexpr const char* text() const noexcept { return m_text; }
    /// 0 without a colour, else 0x01RRGGBB.
    constexpr std::uint32_t color_bits() const noexcept { return m_color; }

private:
    const char*   m_text;
    std::uint32_t m_color;
};

/// Settings of a session.
struct Config {
    /// How many events each thread can buffer, rounded up to a power of two between 16 and
    /// 16,777,216. One event takes 32 bytes. Raise it if events are dropped.
    std::size_t events_per_thread = 65536;
};

#ifdef ENABLE_TIMESAVER

namespace detail {
struct Ring;
}

/// Tells the viewer which program this is and which build, such as "1.4.2". Both are UTF-8.
/// Setup only: call it once, before start_file or start_live; later calls count for later
/// sessions. Without it the viewer shows the name of the executable file.
void set_program(const char* name, const char* build = "");
/// Starts recording into the file at `path` (replaced if it exists). False if the file cannot be
/// created or a session is already running.
/// `path` is UTF-8 on every system.
bool start_file(const char* path, const Config& config = Config{});
/// Streams to a viewer at 127.0.0.1:`port`. False only if a session is already running or the
/// network cannot be used at all.
bool start_live(std::uint16_t port = kDefaultPort, const Config& config = Config{});
/// Stops recording on all threads and writes the rest. Waits for the background thread, never
/// for the measured threads: for a live session up to 1 s for a viewer that stopped taking data.
/// False if a file could not be written completely. A program that ends without calling it
/// keeps what was written so far (the trace ends cut off but can be read).
bool finish();
/// Whether a live session has a viewer now (a file session: whether it is running).
bool is_connected() noexcept;

/// Makes the current thread record under `name`, replacing an earlier registration.
/// Setup only: allocates the thread's buffer. Does nothing without a running session.
void register_thread(const char* name);
/// For threads the program does not start itself, such as an audio callback: prepare the
/// buffer during setup on any thread, then put a ThreadScope at the start of every callback.
/// The buffer of a token lives until the program ends; a new session needs a new token.
class ThreadToken;
/// Setup only: allocates. Null without a running session.
ThreadToken* prepare_thread(const char* name);
/// Hot path: until the end of the block the current thread records into the token's buffer, then
/// again as before. Null does nothing. Only one thread at a time may be in a scope of one token.
/// Do not call register_thread inside a scope: open zones of the token would never end.
class ThreadScope {
public:
    explicit ThreadScope(ThreadToken* token) noexcept;
    ~ThreadScope();
    ThreadScope(const ThreadScope&)            = delete;
    ThreadScope& operator=(const ThreadScope&) = delete;

private:
    /// What the thread recorded into before.
    detail::Ring* m_ring         = nullptr;
    std::uint64_t m_before       = 0;
    /// The token's registration, or 0 without a token.
    std::uint64_t m_registration = 0;
};

/// A name for a text made at run time. Setup only. Equal texts and colours give the same name.
const Name* intern(const char* text);
const Name* intern(const char* text, std::uint8_t r, std::uint8_t g, std::uint8_t b);

/// Hot path. Prefer the macros.
void mark_frame(const Name* name) noexcept;
void record_counter(const Name* name, double value) noexcept;

/// Ends its zone when it goes out of scope. Prefer TS_ZONE.
class ZoneGuard {
public:
    explicit ZoneGuard(const Name* name) noexcept;
    ~ZoneGuard();
    ZoneGuard(const ZoneGuard&)            = delete;
    ZoneGuard& operator=(const ZoneGuard&) = delete;

private:
    /// Registration of the thread, or 0 if the begin was not stored.
    std::uint64_t m_registration;
    /// The session state the begin was stored under: an end is stored for the same connection.
    std::uint32_t m_state;
};

#    define TIMESAVER_CONCAT2(a, b) a##b
#    define TIMESAVER_CONCAT(a, b) TIMESAVER_CONCAT2(a, b)
// Two declarations: a zone needs a block, also after `if (...)` and under a `case` label.
#    define TIMESAVER_ZONE_IMPL(id, ...)                                                       \
        static constexpr ::timesaver::Name TIMESAVER_CONCAT(timesaver_name_, id){__VA_ARGS__}; \
        const ::timesaver::ZoneGuard TIMESAVER_CONCAT(timesaver_zone_, id){&TIMESAVER_CONCAT(timesaver_name_, id)}

/// Measures from here to the end of the surrounding block.
#    define TS_ZONE(text) TIMESAVER_ZONE_IMPL(__COUNTER__, text)
#    define TS_ZONE_COLOR(text, r, g, b) TIMESAVER_ZONE_IMPL(__COUNTER__, text, r, g, b)
/// Marks the end of a frame of the series "Frame". Call it once per frame on the same thread.
#    define TS_FRAME() TS_FRAME_NAMED("Frame")
#    define TS_FRAME_NAMED(text)                                     \
        do {                                                         \
            static constexpr ::timesaver::Name timesaver_name_{text}; \
            ::timesaver::mark_frame(&timesaver_name_);               \
        } while (false)
/// Records a value, converted to double.
#    define TS_COUNTER(text, value)                                              \
        do {                                                                     \
            static constexpr ::timesaver::Name timesaver_name_{text};             \
            ::timesaver::record_counter(&timesaver_name_, static_cast<double>(value)); \
        } while (false)

#else // ENABLE_TIMESAVER: zero overhead

inline void        set_program(const char*, const char* = "") {}
inline bool        start_file(const char*, const Config& = Config{}) { return false; }
inline bool        start_live(std::uint16_t = kDefaultPort, const Config& = Config{}) { return false; }
inline bool        finish() { return true; }
inline bool        is_connected() noexcept { return false; }
inline void        register_thread(const char*) {}
class ThreadToken;
inline ThreadToken* prepare_thread(const char*) { return nullptr; }
class [[maybe_unused]] ThreadScope {
public:
    explicit ThreadScope(ThreadToken*) noexcept {}
};
inline const Name* intern(const char*) { return nullptr; }
inline const Name* intern(const char*, std::uint8_t, std::uint8_t, std::uint8_t) { return nullptr; }
inline void        mark_frame(const Name*) noexcept {}
inline void        record_counter(const Name*, double) noexcept {}
class ZoneGuard {
public:
    explicit ZoneGuard(const Name*) noexcept {}
};

// The arguments are not evaluated, only looked at, so that names kept in variables count as used.
#    define TS_ZONE(text) static_cast<void>(sizeof(text))
#    define TS_ZONE_COLOR(text, r, g, b) static_cast<void>(sizeof(text) + sizeof(static_cast<std::uint8_t>(r)) + \
                                                        sizeof(static_cast<std::uint8_t>(g)) + \
                                                        sizeof(static_cast<std::uint8_t>(b)))
#    define TS_FRAME() static_cast<void>(0)
#    define TS_FRAME_NAMED(text) static_cast<void>(sizeof(text))
// The value is not evaluated either. Not `sizeof`, because C++17 allows no lambda in it.
#    define TS_COUNTER(text, value) \
        (true ? static_cast<void>(sizeof(text)) : static_cast<void>(static_cast<double>(value)))

#endif // ENABLE_TIMESAVER

} // namespace timesaver

#endif // TIMESAVER_TRACE_CLIENT_HPP

// ------------------------------------------------------------------------------------------------
// Implementation
// ------------------------------------------------------------------------------------------------

#if defined(TIMESAVER_IMPLEMENTATION) && defined(ENABLE_TIMESAVER) && !defined(TIMESAVER_IMPLEMENTED)
#    define TIMESAVER_IMPLEMENTED

#    include <algorithm>
#    include <atomic>
#    include <chrono>
#    include <condition_variable>
#    include <cstdio>
#    include <cstdlib>
#    include <cstring>
#    include <deque>
#    include <map>
#    include <memory>
#    include <mutex>
#    include <string>
#    include <thread>
#    include <unordered_map>
#    include <utility>
#    include <vector>

#    if defined(_WIN32)
#        ifndef WIN32_LEAN_AND_MEAN
#            define WIN32_LEAN_AND_MEAN
#        endif
#        ifndef NOMINMAX
#            define NOMINMAX
#        endif
#        include <winsock2.h>
#        include <ws2tcpip.h>
#        if defined(_MSC_VER)
#            pragma comment(lib, "ws2_32.lib")
#        endif
#    else
#        include <arpa/inet.h>
#        include <cerrno>
#        include <fcntl.h>
#        include <netinet/in.h>
#        include <netinet/tcp.h>
#        include <poll.h>
#        include <sys/socket.h>
#        include <unistd.h>
#    endif

namespace timesaver {
namespace detail {

// ---- Format ------------------------------------------------------------------------------------

constexpr std::uint8_t  kMagic[8]          = {0x89, 'T', 'R', 'C', '\r', '\n', 0x1a, '\n'};
constexpr std::uint16_t kFormatMajor       = 1;
constexpr std::uint16_t kFormatMinor       = 1;
constexpr std::uint32_t kHeaderLen         = 16;
constexpr std::uint16_t kTagStrings        = 1;
constexpr std::uint16_t kTagThreads        = 2;
constexpr std::uint16_t kTagEvents         = 3;
constexpr std::uint16_t kTagEnd            = 4;
constexpr std::uint16_t kTagProgram        = 5;
constexpr std::uint8_t  kKindZoneBegin     = 1;
constexpr std::uint8_t  kKindZoneEnd       = 2;
constexpr std::uint8_t  kKindFrameMark     = 3;
constexpr std::uint8_t  kKindCounter       = 4;
constexpr std::size_t   kMaxTextBytes      = 4096;
constexpr std::size_t   kMaxEventsPerChunk = 100000;
constexpr std::size_t   kDefinitionsChunk  = 1024 * 1024;

inline std::uint32_t Crc32(std::uint32_t crc, const std::uint8_t* data, std::size_t size) noexcept
{
    static const auto table = [] {
        struct Table {
            std::uint32_t entries[256];
        } t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t.entries[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (std::size_t i = 0; i < size; ++i)
        crc = table.entries[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

inline void PutVarint(std::vector<std::uint8_t>& out, std::uint64_t value)
{
    while (value >= 0x80) {
        out.push_back(static_cast<std::uint8_t>(value | 0x80));
        value >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

template <typename T>
void PutLe(std::vector<std::uint8_t>& out, T value)
{
    for (std::size_t i = 0; i < sizeof(T); ++i)
        out.push_back(static_cast<std::uint8_t>((static_cast<std::uint64_t>(value) >> (8 * i)) & 0xFFu));
}

/// At most kMaxTextBytes, never cutting a UTF-8 character.
inline std::size_t ShortenedLength(const std::string& text) noexcept
{
    std::size_t length = std::min(text.size(), kMaxTextBytes);
    while (length > 0 && length < text.size() &&
           (static_cast<unsigned char>(text[length]) & 0xC0u) == 0x80u)
        --length;
    return length;
}

inline void PutText(std::vector<std::uint8_t>& out, const std::string& text)
{
    const std::size_t length = ShortenedLength(text);
    PutVarint(out, length);
    out.insert(out.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(length));
}

/// Where the bytes go: a file or one connection. False once it fails.
class Output {
public:
    virtual ~Output()                                          = default;
    virtual bool Write(const std::uint8_t* data, std::size_t size) = 0;
    virtual bool Flush() { return true; }
};

struct Program {
    std::string name;
    std::string build;
};

struct StringDef {
    std::uint32_t id;
    std::string   text;
    std::uint32_t color; // 0 or 0x01RRGGBB
};

struct ThreadDef {
    std::uint32_t id;
    std::string   name;
};

struct Event {
    std::uint64_t time;
    std::uint8_t  kind;
    std::uint32_t name; // unused for zone ends
    double        value;
};

/// Turns definitions and events into chunks. Writes chunks uncompressed; equal input gives the
/// same bytes as Rust's `TraceWriter` with `Compression::None`.
class Encoder {
public:
    /// Writes the header. Check ok() afterwards.
    explicit Encoder(Output& out) : m_out(out)
    {
        std::vector<std::uint8_t> header(kMagic, kMagic + sizeof(kMagic));
        PutLe(header, kFormatMajor);
        PutLe(header, kFormatMinor);
        PutLe(header, kHeaderLen);
        m_ok = m_out.Write(header.data(), header.size());
    }

    bool ok() const noexcept { return m_ok; }

    /// Says which program is measured. Belongs at the start.
    bool WriteProgram(const Program& program)
    {
        m_raw.clear();
        PutText(m_raw, program.name);
        PutText(m_raw, program.build);
        FlushChunk(kTagProgram);
        return m_ok;
    }

    bool WriteStrings(const StringDef* defs, std::size_t count)
    {
        return WriteDefinitions(kTagStrings, count, [&](std::vector<std::uint8_t>& record, std::size_t i) {
            PutVarint(record, defs[i].id);
            PutText(record, defs[i].text);
            PutLe(record, defs[i].color);
        });
    }

    bool WriteThreads(const ThreadDef* defs, std::size_t count)
    {
        return WriteDefinitions(kTagThreads, count, [&](std::vector<std::uint8_t>& record, std::size_t i) {
            PutVarint(record, defs[i].id);
            PutText(record, defs[i].name);
        });
    }

    /// Consecutive events of one thread; `dropped` were lost since the previous call for it.
    bool WriteEvents(std::uint32_t thread, std::uint64_t dropped, const Event* events, std::size_t count)
    {
        std::size_t done = 0;
        while (m_ok && (dropped > 0 || done < count)) {
            const std::size_t now = std::min(count - done, kMaxEventsPerChunk);
            m_raw.clear();
            const std::uint64_t base = now > 0 ? events[done].time : 0;
            PutVarint(m_raw, thread);
            PutVarint(m_raw, base);
            PutVarint(m_raw, dropped);
            dropped            = 0;
            std::uint64_t last = base;
            for (std::size_t i = done; i < done + now; ++i) {
                PutEvent(last, events[i]);
                last = std::max(last, events[i].time);
            }
            done += now;
            FlushChunk(kTagEvents);
        }
        return m_ok;
    }

    /// Marks the trace as properly finished at `end`.
    bool Finish(std::uint64_t end)
    {
        m_raw.clear();
        PutVarint(m_raw, end);
        FlushChunk(kTagEnd);
        if (m_ok)
            m_ok = m_out.Flush();
        return m_ok;
    }

private:
    template <typename Encode>
    bool WriteDefinitions(std::uint16_t tag, std::size_t count, Encode encode)
    {
        m_raw.clear();
        for (std::size_t i = 0; i < count && m_ok; ++i) {
            m_record.clear();
            encode(m_record, i);
            PutVarint(m_raw, m_record.size());
            m_raw.insert(m_raw.end(), m_record.begin(), m_record.end());
            if (m_raw.size() >= kDefinitionsChunk)
                FlushChunk(tag);
        }
        if (!m_raw.empty())
            FlushChunk(tag);
        return m_ok;
    }

    void PutEvent(std::uint64_t last, const Event& event)
    {
        m_payload.clear();
        // An event out of order gets the time of the one before it.
        PutVarint(m_payload, event.time > last ? event.time - last : 0);
        if (event.kind != kKindZoneEnd)
            PutVarint(m_payload, event.name);
        if (event.kind == kKindCounter) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &event.value, sizeof(bits));
            PutLe(m_payload, bits);
        }
        m_raw.push_back(event.kind);
        PutVarint(m_raw, m_payload.size());
        m_raw.insert(m_raw.end(), m_payload.begin(), m_payload.end());
    }

    void FlushChunk(std::uint16_t tag)
    {
        if (!m_ok)
            return;
        m_chunk.clear();
        PutLe(m_chunk, tag);
        m_chunk.push_back(0); // codec: raw
        m_chunk.push_back(0); // flags
        PutLe(m_chunk, static_cast<std::uint32_t>(m_raw.size()));
        PutLe(m_chunk, static_cast<std::uint32_t>(m_raw.size()));
        std::uint32_t crc = Crc32(0, m_chunk.data(), m_chunk.size());
        crc               = Crc32(crc, m_raw.data(), m_raw.size());
        PutLe(m_chunk, crc);
        m_chunk.insert(m_chunk.end(), m_raw.begin(), m_raw.end());
        m_raw.clear();
        m_ok = m_out.Write(m_chunk.data(), m_chunk.size());
    }

    Output&                   m_out;
    bool                      m_ok = false;
    std::vector<std::uint8_t> m_raw, m_record, m_payload, m_chunk;
};

// ---- Recording ---------------------------------------------------------------------------------

// The low two bits of the state are the phase; the others count connections, so that a zone
// begun for one connection never ends in the next.
constexpr std::uint32_t kWaiting    = 0;
constexpr std::uint32_t kRecording  = 1;
constexpr std::uint32_t kFinished   = 2;
constexpr std::uint32_t kPhaseBits  = 3;
constexpr std::uint32_t Phase(std::uint32_t state) noexcept { return state & kPhaseBits; }

struct Record {
    std::uint64_t time;
    const Name*   name;
    double        value;
    std::uint8_t  kind;
};

#    if defined(_MSC_VER)
#        pragma warning(push)
#        pragma warning(disable : 4324) // padded on purpose: head and tail on their own cache lines
#    endif
/// One thread's buffer: that thread writes, the background thread reads.
struct Ring {
    Ring(std::size_t capacity, std::uint32_t session_, std::uint32_t thread_, std::string name_)
        : slots(new Record[capacity]), mask(capacity - 1), session(session_), thread(thread_),
          name(std::move(name_))
    {
    }
    ~Ring() { delete[] slots; }
    Ring(const Ring&)            = delete;
    Ring& operator=(const Ring&) = delete;

    /// Producer: whether `needed` slots are free.
    bool HasSpace(std::size_t needed) noexcept
    {
        const std::uint64_t h = head.load(std::memory_order_relaxed);
        if (mask + 1 - (h - cachedTail) >= needed)
            return true;
        cachedTail = tail.load(std::memory_order_acquire);
        return mask + 1 - (h - cachedTail) >= needed;
    }
    /// Producer: only after HasSpace.
    void Push(const Record& record) noexcept
    {
        const std::uint64_t h = head.load(std::memory_order_relaxed);
        slots[h & mask]       = record;
        head.store(h + 1, std::memory_order_release);
    }
    template <typename F>
    void Drain(F&& take)
    {
        const std::uint64_t h = head.load(std::memory_order_acquire);
        std::uint64_t       t = tail.load(std::memory_order_relaxed);
        for (; t != h; ++t)
            take(slots[t & mask]);
        tail.store(t, std::memory_order_release);
    }
    /// The last of the two owners (thread, background thread) frees the ring.
    void Release() noexcept
    {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this;
    }

    Record*                    slots;
    std::size_t                mask;
    alignas(64) std::atomic<std::uint64_t> head{0};
    std::uint64_t              cachedTail = 0; // producer only
    std::size_t                openZones  = 0; // producer only: slots kept free for their ends
    alignas(64) std::atomic<std::uint64_t> tail{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<bool>          closed{false};
    std::atomic<int>           refs{2};
    const std::uint32_t        session;
    const std::uint32_t        thread;
    const std::string          name;
};
#    if defined(_MSC_VER)
#        pragma warning(pop)
#    endif

struct ThreadSlot {
    Ring*         ring         = nullptr;
    std::uint64_t registration = 0;
};

/// Trivially destructible: touching it on the hot path never allocates.
#    if defined(__ELF__)
// In a shared library that is loaded late, such as an audio plugin, the first access of a thread
// would otherwise allocate, and that may be inside a callback.
__attribute__((tls_model("initial-exec")))
#    endif
inline thread_local ThreadSlot t_slot;

inline std::atomic<std::uint32_t> g_state{kFinished};
inline std::atomic<std::uint32_t> g_session{0};
inline std::atomic<std::int64_t>  g_start{0};

inline std::uint64_t Now() noexcept
{
    const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
    const std::int64_t since = now - g_start.load(std::memory_order_relaxed);
    return since > 0 ? static_cast<std::uint64_t>(since) : 0;
}

/// Stores an event if `needed` slots are free besides those reserved for zone ends, while the
/// state is `expected` (or any recording state if `expected` is kFinished). Returns the state it
/// was stored under, or kFinished.
inline std::uint32_t Store(std::size_t needed, std::uint8_t kind, const Name* name, double value,
                           std::uint32_t expected = kFinished) noexcept
{
    ThreadSlot& slot          = t_slot;
    Ring* const ring          = slot.ring;
    const std::uint32_t state = g_state.load(std::memory_order_relaxed);
    // While nothing records, events are neither stored nor counted as dropped.
    if (ring == nullptr || Phase(state) != kRecording || (expected != kFinished && state != expected) ||
        ring->session != g_session.load(std::memory_order_relaxed))
        return kFinished;
    if (!ring->HasSpace(ring->openZones + needed)) {
        ring->dropped.fetch_add(1, std::memory_order_relaxed);
        return kFinished;
    }
    ring->Push(Record{Now(), name, value, kind});
    return state;
}

/// Closes the thread's ring when the thread ends.
struct ThreadCloser {
    ThreadCloser()                               = default;
    ThreadCloser(const ThreadCloser&)            = delete;
    ThreadCloser& operator=(const ThreadCloser&) = delete;
    ~ThreadCloser()
    {
        t_slot = ThreadSlot{};
        Close();
    }
    void Close() noexcept
    {
        if (ring == nullptr)
            return;
        ring->closed.store(true, std::memory_order_release);
        ring->Release();
        ring = nullptr;
    }

    /// The thread's own ring. A ThreadScope changes only `t_slot`, never this one.
    Ring* ring = nullptr;
};

// ---- Background thread -------------------------------------------------------------------------

class FileOutput final : public Output {
public:
    explicit FileOutput(std::FILE* file) : m_file(file) {}
    ~FileOutput() override
    {
        if (m_file != nullptr)
            std::fclose(m_file);
    }
    FileOutput(const FileOutput&)            = delete;
    FileOutput& operator=(const FileOutput&) = delete;
    bool Write(const std::uint8_t* data, std::size_t size) override
    {
        return std::fwrite(data, 1, size, m_file) == size;
    }
    bool Flush() override { return std::fflush(m_file) == 0; }

private:
    std::FILE* m_file;
};

#    if defined(_WIN32)
using Socket                     = SOCKET;
constexpr Socket kInvalidSocket  = INVALID_SOCKET;
inline void      CloseSocket(Socket s) { closesocket(s); }
#    else
using Socket                     = int;
constexpr Socket kInvalidSocket  = -1;
inline void      CloseSocket(Socket s) { close(s); }
#    endif

class SocketOutput final : public Output {
public:
    explicit SocketOutput(Socket socket) : m_socket(socket) {}
    ~SocketOutput() override { CloseSocket(m_socket); }
    SocketOutput(const SocketOutput&)            = delete;
    SocketOutput& operator=(const SocketOutput&) = delete;
    bool Write(const std::uint8_t* data, std::size_t size) override
    {
        while (size > 0) {
            const int part = static_cast<int>(std::min<std::size_t>(size, 1 << 20));
#    if defined(_WIN32)
            const int sent = send(m_socket, reinterpret_cast<const char*>(data), part, 0);
#    elif defined(MSG_NOSIGNAL)
            const auto sent = ::send(m_socket, data, static_cast<std::size_t>(part), MSG_NOSIGNAL);
#    else
            const auto sent = ::send(m_socket, data, static_cast<std::size_t>(part), 0);
#    endif
            if (sent <= 0)
                return false;
            data += sent;
            size -= static_cast<std::size_t>(sent);
        }
        return true;
    }

private:
    Socket m_socket;
};

/// Connects to 127.0.0.1:port within 0.2 s; sends time out after 1 s.
inline std::unique_ptr<Output> ConnectViewer(std::uint16_t port)
{
    const Socket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kInvalidSocket)
        return nullptr;
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_port        = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool connected          = false;
#    if defined(_WIN32)
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
        connected = true;
    else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set writable, failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(s, &writable);
        FD_SET(s, &failed);
        timeval timeout{0, 200000};
        connected = select(0, nullptr, &writable, &failed, &timeout) > 0 && FD_ISSET(s, &writable);
    }
    nonBlocking = 0;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    const DWORD sendTimeout = 1000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout));
    const BOOL noDelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
#    else
    const int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
        connected = true;
    else if (errno == EINPROGRESS) {
        pollfd fd{s, POLLOUT, 0};
        int    error = 0;
        socklen_t length = sizeof(error);
        connected = ::poll(&fd, 1, 200) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &length) == 0 &&
                    error == 0;
    }
    fcntl(s, F_SETFL, flags);
    timeval sendTimeout{1, 0};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &sendTimeout, sizeof(sendTimeout));
    const int noDelay = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
#        if defined(SO_NOSIGPIPE)
    const int noSigpipe = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &noSigpipe, sizeof(noSigpipe));
#        endif
#    endif
    if (!connected) {
        CloseSocket(s);
        return nullptr;
    }
    return std::make_unique<SocketOutput>(s);
}

struct Source {
    Ring*              ring;
    std::vector<Event> waiting;
    std::uint64_t      reportedDrops = 0;
};

/// Empties the rings and writes the trace; runs on the background thread.
class Drainer {
public:
    static constexpr std::size_t kEventsPerBlock = 8192;

    /// A file session: `file` is open. A live session: `file` is null.
    Drainer(std::unique_ptr<Output> file, std::uint16_t port, Program program)
        : m_program(std::move(program)), m_port(port), m_live(file == nullptr)
    {
        if (!m_live) {
            m_output  = std::move(file);
            m_encoder = std::make_unique<Encoder>(*m_output);
            m_failed  = !m_encoder->WriteProgram(m_program);
        }
    }
    ~Drainer()
    {
        for (Source& source : m_sources)
            source.ring->Release();
        for (Ring* ring : TakeNew())
            ring->Release();
    }
    Drainer(const Drainer&)            = delete;
    Drainer& operator=(const Drainer&) = delete;

    bool Failed() const noexcept { return m_failed; }
    /// After an exception (out of memory): nothing is written any more, buffers are let go.
    void MarkFailed() noexcept
    {
        m_failed = true;
        m_encoder.reset();
        m_output.reset();
        for (Source& source : m_sources)
            source.ring->Release();
        m_sources.clear();
    }
    bool Connected() const noexcept { return m_encoder != nullptr; }

    /// How long the background thread may sleep. While nobody watches there is nothing to empty, so
    /// it does not wake the computer before the next connection attempt.
    std::chrono::milliseconds Pause(std::chrono::steady_clock::time_point now) const
    {
        const std::chrono::milliseconds poll{10};
        if (!m_live || m_failed || Connected() || !m_hasAttempted)
            return poll;
        return std::max(poll, std::chrono::duration_cast<std::chrono::milliseconds>(m_nextAttempt - now));
    }

    void Add(Ring* ring)
    {
        std::lock_guard<std::mutex> lock(m_newMutex);
        m_new.push_back(ring);
    }

    /// `connect`: a live session without a viewer tries to connect if its time has come.
    void Pump(bool writeAll, std::chrono::steady_clock::time_point now, bool connect = true)
    {
        if (m_failed) {
            Discard();
            return;
        }
        if (connect && m_live && m_encoder == nullptr)
            TryConnect(now);
        if (!PumpOnce(writeAll))
            LoseOutput(now);
    }

    /// Writes the rest and the end. False if a file could not be written completely.
    bool Finish(std::uint64_t end)
    {
        // No new connection now: a viewer that comes at the end would get an empty trace.
        Pump(true, std::chrono::steady_clock::now(), false);
        if (m_failed)
            return false;
        if (m_encoder == nullptr)
            return true;
        const bool ok = m_encoder->Finish(std::max(end, m_lastTime));
        m_encoder.reset();
        m_output.reset();
        return ok || m_live;
    }

private:
    std::vector<Ring*> TakeNew()
    {
        std::lock_guard<std::mutex> lock(m_newMutex);
        return std::exchange(m_new, {});
    }

    std::uint32_t NameId(const Name* name)
    {
        const auto known = m_byAddress.find(name);
        if (known != m_byAddress.end())
            return known->second;
        auto key      = std::make_pair(std::string(name->text()), name->color_bits());
        auto existing = m_byContent.find(key);
        std::uint32_t id;
        if (existing != m_byContent.end())
            id = existing->second;
        else {
            id = static_cast<std::uint32_t>(m_defs.size());
            m_defs.push_back(StringDef{id, key.first, key.second});
            m_byContent.emplace(std::move(key), id);
        }
        m_byAddress.emplace(name, id);
        return id;
    }

    void TryConnect(std::chrono::steady_clock::time_point now)
    {
        if (m_hasAttempted && now < m_nextAttempt)
            return;
        m_hasAttempted = true;
        m_nextAttempt  = now + std::chrono::seconds(1);
        // Whatever was recorded before belongs to no connection.
        DiscardWaiting();
        std::unique_ptr<Output> output = ConnectViewer(m_port);
        if (output == nullptr)
            return;
        auto encoder = std::make_unique<Encoder>(*output);
        // Each connection is a whole trace: the program, every thread and, before their first
        // use, every name.
        std::vector<ThreadDef> threads;
        for (const Source& source : m_sources)
            threads.push_back(ThreadDef{source.ring->thread, source.ring->name});
        if (!encoder->WriteProgram(m_program) || !encoder->WriteThreads(threads.data(), threads.size()))
            return;
        m_written = 0;
        for (Source& source : m_sources)
            source.reportedDrops = source.ring->dropped.load(std::memory_order_relaxed);
        m_output  = std::move(output);
        m_encoder = std::move(encoder);
        // Fails only if the session has finished meanwhile; then it stays finished.
        std::uint32_t state = g_state.load(std::memory_order_relaxed);
        while (Phase(state) == kWaiting &&
               !g_state.compare_exchange_weak(state, ((state & ~kPhaseBits) + kPhaseBits + 1) | kRecording,
                                              std::memory_order_relaxed)) {
        }
    }

    void LoseOutput(std::chrono::steady_clock::time_point now)
    {
        m_encoder.reset();
        m_output.reset();
        if (m_live) {
            std::uint32_t state = g_state.load(std::memory_order_relaxed);
            while (Phase(state) == kRecording &&
                   !g_state.compare_exchange_weak(state, (state & ~kPhaseBits) | kWaiting,
                                                  std::memory_order_relaxed)) {
            }
            m_nextAttempt = now + std::chrono::seconds(1);
            DiscardWaiting();
        } else {
            m_failed = true;
            Discard();
        }
    }

    /// False if writing failed.
    bool PumpOnce(bool writeAll)
    {
        // Every ring is kept before anything is written: a failed write must lose none of them
        // (a new connection announces them all again).
        std::vector<Ring*> added;
        {
            std::lock_guard<std::mutex> lock(m_newMutex);
            m_sources.reserve(m_sources.size() + m_new.size()); // may throw: nothing is taken yet
            added.swap(m_new);
        }
        for (Ring* ring : added)
            m_sources.push_back(Source{ring, {}, 0});
        if (m_encoder != nullptr && !added.empty()) {
            std::vector<ThreadDef> defs;
            for (Ring* ring : added)
                defs.push_back(ThreadDef{ring->thread, ring->name});
            if (!m_encoder->WriteThreads(defs.data(), defs.size()))
                return false;
        }
        if (m_encoder == nullptr) {
            DiscardWaiting();
            return true;
        }
        bool ok = true;
        for (Source& source : m_sources) {
            // Ask before draining: whatever a closed thread recorded is then drained below.
            const bool closed = source.ring->closed.load(std::memory_order_acquire);
            source.ring->Drain([&](const Record& record) {
                m_lastTime = std::max(m_lastTime, record.time);
                Event event{record.time, record.kind, 0, record.value};
                if (record.kind != kKindZoneEnd)
                    event.name = NameId(record.name);
                source.waiting.push_back(event);
            });
            if (ok && (writeAll || closed || source.waiting.size() >= kEventsPerBlock))
                ok = WriteSource(source);
        }
        RemoveClosed();
        return ok;
    }

    bool WriteSource(Source& source)
    {
        if (m_written < m_defs.size() && !m_encoder->WriteStrings(m_defs.data() + m_written, m_defs.size() - m_written))
            return false;
        m_written                   = m_defs.size();
        const std::uint64_t dropped = source.ring->dropped.load(std::memory_order_relaxed);
        if (!m_encoder->WriteEvents(source.ring->thread, dropped - source.reportedDrops, source.waiting.data(),
                                    source.waiting.size()))
            return false;
        source.reportedDrops = dropped;
        source.waiting.clear();
        return true;
    }

    /// Lets go of threads that have ended and whose events are drained.
    void RemoveClosed()
    {
        auto gone = [](Source& source) {
            if (!source.ring->closed.load(std::memory_order_acquire) ||
                source.ring->head.load(std::memory_order_acquire) != source.ring->tail.load(std::memory_order_relaxed) ||
                !source.waiting.empty())
                return false;
            source.ring->Release();
            return true;
        };
        m_sources.erase(std::remove_if(m_sources.begin(), m_sources.end(), gone), m_sources.end());
    }

    void DiscardWaiting()
    {
        for (Source& source : m_sources) {
            source.ring->Drain([](const Record&) {});
            source.waiting.clear();
        }
        RemoveClosed();
    }

    void Discard()
    {
        // Releasing the rings frees those of threads that are gone; the others fill up and drop
        // their events, which costs the measured threads nothing extra.
        for (Source& source : m_sources)
            source.ring->Release();
        m_sources.clear();
        for (Ring* ring : TakeNew())
            ring->Release();
    }

    const Program                           m_program;
    const std::uint16_t                     m_port;
    const bool                              m_live;
    std::unique_ptr<Output>                 m_output;
    std::unique_ptr<Encoder>                m_encoder;
    bool                                    m_failed       = false;
    bool                                    m_hasAttempted = false;
    std::chrono::steady_clock::time_point   m_nextAttempt{};
    std::uint64_t                           m_lastTime = 0;
    std::vector<Source>                     m_sources;
    std::mutex                              m_newMutex;
    std::vector<Ring*>                      m_new;
    std::unordered_map<const Name*, std::uint32_t>              m_byAddress;
    std::map<std::pair<std::string, std::uint32_t>, std::uint32_t> m_byContent;
    std::vector<StringDef>                  m_defs;
    std::size_t                             m_written = 0;
};

struct Session {
    std::unique_ptr<Drainer> drainer;
    std::thread              worker;
    std::mutex               mutex;
    std::condition_variable  wake;
    bool                     stop   = false;
    bool                     result = true;
    std::size_t              capacity = 0;
    std::atomic<std::uint32_t> nextThread{0};
};

/// Guards starting and finishing; never taken on the hot path.
inline std::mutex g_control;
/// Never destroyed: a program that ends without finish() must not run its destructor (a running
/// std::thread would terminate the program). finish() deletes the session.
inline Session* g_running = nullptr;
inline std::atomic<std::uint64_t> g_nextRegistration{1};

inline std::size_t RingCapacity(std::size_t wanted)
{
    std::size_t capacity = 16;
    while (capacity < wanted && capacity < (std::size_t{1} << 24))
        capacity <<= 1;
    return capacity;
}

/// `path` is UTF-8. Windows would read a plain `char` path in the code page of the computer.
inline std::FILE* OpenForWriting(const char* path)
{
#    if defined(_WIN32)
    const int size = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (size <= 0)
        return nullptr;
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, &wide[0], size);
    std::FILE* file = nullptr;
    return _wfopen_s(&file, wide.c_str(), L"wb") == 0 ? file : nullptr;
#    else
    return std::fopen(path, "wb");
#    endif
}

/// Creates or empties the file. Null if that is not possible.
inline std::unique_ptr<Output> OpenFile(const char* path)
{
    std::FILE* file = OpenForWriting(path);
    if (file == nullptr)
        return nullptr;
    return std::make_unique<FileOutput>(file);
}

/// The name of the executable file, or nothing if the system does not tell.
inline std::string ExecutableName()
{
#    if defined(_WIN32)
    std::wstring wide(32768, L'\0');
    wide.resize(GetModuleFileNameW(nullptr, &wide[0], static_cast<DWORD>(wide.size())));
    const int   size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
                                           nullptr, nullptr);
    std::string path(static_cast<std::size_t>(std::max(size, 0)), '\0');
    if (size > 0)
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &path[0], size, nullptr,
                            nullptr);
    std::string name = path.substr(path.find_last_of("\\/") + 1);
    if (name.size() > 4 && (name.compare(name.size() - 4, 4, ".exe") == 0 ||
                            name.compare(name.size() - 4, 4, ".EXE") == 0))
        name.resize(name.size() - 4);
    return name;
#    elif defined(__APPLE__)
    const char* name = getprogname();
    return name != nullptr ? name : "";
#    else
    std::string   path(4096, '\0');
    const ssize_t size = readlink("/proc/self/exe", &path[0], path.size());
    path.resize(size > 0 ? static_cast<std::size_t>(size) : 0);
    return path.substr(path.find_last_of('/') + 1);
#    endif
}

/// What set_program was told. Guarded by g_control; never destroyed, like g_running.
inline Program* g_program = nullptr;

/// Records into the file at `path`, or live to `port` if `path` is null.
inline bool Start(const char* path, std::uint16_t port, const Config& config)
{
    std::lock_guard<std::mutex> lock(g_control);
    if (g_running != nullptr)
        return false;
    // Only now: opening empties the file, which may be the one of the running session.
    const bool              live = path == nullptr;
    std::unique_ptr<Output> file = live ? nullptr : OpenFile(path);
    if (!live && file == nullptr)
        return false;
    auto session      = std::make_unique<Session>();
    session->capacity = RingCapacity(config.events_per_thread);
    session->drainer  = std::make_unique<Drainer>(
        std::move(file), port, g_program != nullptr ? *g_program : Program{ExecutableName(), ""});
    if (session->drainer->Failed())
        return false;
    g_start.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count(),
                  std::memory_order_relaxed);
    g_session.fetch_add(1, std::memory_order_relaxed);
    g_state.store(live ? kWaiting : kRecording, std::memory_order_relaxed);
    Session* s = session.get();
    try {
        s->worker = std::thread([s] {
            auto lastWrite = std::chrono::steady_clock::now();
            try {
                std::unique_lock<std::mutex> wait(s->mutex);
                while (!s->stop) {
                    wait.unlock();
                    const auto now      = std::chrono::steady_clock::now();
                    const bool writeAll = now - lastWrite >= std::chrono::milliseconds(250);
                    if (writeAll)
                        lastWrite = now;
                    try {
                        s->drainer->Pump(writeAll, now);
                    } catch (...) {
                        // Out of memory: the recording is lost, the program goes on. The drainer
                        // stays, so that later threads still register and are let go.
                        s->drainer->MarkFailed();
                    }
                    const auto pause = s->drainer->Pause(std::chrono::steady_clock::now());
                    wait.lock();
                    s->wake.wait_for(wait, pause, [s] { return s->stop; });
                }
                wait.unlock();
                s->result = s->drainer->Finish(Now());
            } catch (...) {
                s->result = false;
            }
            s->drainer.reset(); // finish() has taken the session out of g_running already
        });
    } catch (...) {
        g_state.store(kFinished, std::memory_order_relaxed);
        return false;
    }
    g_running = session.release();
    return true;
}

} // namespace detail

void set_program(const char* name, const char* build)
{
    const auto text = [](const char* given) { return std::string(given != nullptr ? given : ""); };
    std::lock_guard<std::mutex> lock(detail::g_control);
    delete detail::g_program;
    detail::g_program = nullptr;
    detail::g_program = new detail::Program{text(name), text(build)};
}

bool start_file(const char* path, const Config& config)
{
    return path != nullptr && detail::Start(path, 0, config);
}

bool start_live(std::uint16_t port, const Config& config)
{
#    if defined(_WIN32)
    static const bool network = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!network)
        return false;
#    endif
    return detail::Start(nullptr, port, config);
}

bool finish()
{
    // Held to the end: a session started meanwhile would share the clock and the state with the
    // one that is still writing its last events.
    std::lock_guard<std::mutex> control(detail::g_control);
    const std::unique_ptr<detail::Session> session(std::exchange(detail::g_running, nullptr));
    if (session == nullptr)
        return true;
    detail::g_state.store(detail::kFinished, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(session->mutex);
        session->stop = true;
    }
    session->wake.notify_one();
    session->worker.join();
    return session->result;
}

bool is_connected() noexcept
{
    return detail::Phase(detail::g_state.load(std::memory_order_relaxed)) == detail::kRecording;
}

void register_thread(const char* name)
{
    std::lock_guard<std::mutex> lock(detail::g_control);
    detail::Session* session = detail::g_running;
    if (session == nullptr)
        return;
    // Arms the closer of this thread; its first use may allocate, which is fine here.
    static thread_local detail::ThreadCloser closer;
    const std::uint32_t id = session->nextThread.fetch_add(1, std::memory_order_relaxed);
    auto* ring = new detail::Ring(session->capacity, detail::g_session.load(std::memory_order_relaxed), id,
                                  name != nullptr ? name : "");
    closer.Close();
    closer.ring    = ring;
    detail::t_slot = {ring, detail::g_nextRegistration.fetch_add(1, std::memory_order_relaxed)};
    session->drainer->Add(ring);
}

class ThreadToken {
public:
    ThreadToken(detail::Ring* ring_, std::uint64_t registration_) : ring(ring_), registration(registration_) {}
    detail::Ring* const ring;
    const std::uint64_t registration;
};

ThreadToken* prepare_thread(const char* name)
{
    std::lock_guard<std::mutex> lock(detail::g_control);
    detail::Session* session = detail::g_running;
    if (session == nullptr)
        return nullptr;
    const std::uint32_t id = session->nextThread.fetch_add(1, std::memory_order_relaxed);
    auto* ring = new detail::Ring(session->capacity, detail::g_session.load(std::memory_order_relaxed), id,
                                  name != nullptr ? name : "");
    // The token holds the writing end for good: the thread that adopts it is not ours to watch.
    auto* token = new ThreadToken(ring, detail::g_nextRegistration.fetch_add(1, std::memory_order_relaxed));
    session->drainer->Add(ring);
    return token;
}

ThreadScope::ThreadScope(ThreadToken* token) noexcept
{
    if (token == nullptr)
        return;
    m_ring         = detail::t_slot.ring;
    m_before       = detail::t_slot.registration;
    m_registration = token->registration;
    detail::t_slot = {token->ring, token->registration};
}

ThreadScope::~ThreadScope()
{
    // Another registration: register_thread was called inside the scope, and freed the old ring.
    if (m_registration != 0 && detail::t_slot.registration == m_registration)
        detail::t_slot = {m_ring, m_before};
}

namespace detail {
inline const Name* Intern(const char* text, std::uint32_t color)
{
    // Never destroyed: the background thread may still read names while the program exits.
    struct Interned {
        std::mutex                                             mutex;
        std::map<std::pair<std::string, std::uint32_t>, Name*> names;
        std::deque<std::string>                                texts;
        std::deque<Name>                                       storage;
    };
    static Interned* const interned = new Interned;
    auto& [mutex, names, texts, storage] = *interned;
    std::lock_guard<std::mutex> lock(mutex);
    auto key = std::make_pair(std::string(text != nullptr ? text : ""), color);
    const auto found = names.find(key);
    if (found != names.end())
        return found->second;
    const char* stable = texts.emplace_back(key.first).c_str();
    Name* name         = color == 0 ? &storage.emplace_back(stable)
                                    : &storage.emplace_back(stable, static_cast<std::uint8_t>(color >> 16),
                                                    static_cast<std::uint8_t>(color >> 8),
                                                    static_cast<std::uint8_t>(color));
    names.emplace(std::move(key), name);
    return name;
}
} // namespace detail

const Name* intern(const char* text) { return detail::Intern(text, 0); }

const Name* intern(const char* text, std::uint8_t r, std::uint8_t g, std::uint8_t b)
{
    return detail::Intern(text, Name("", r, g, b).color_bits());
}

void mark_frame(const Name* name) noexcept
{
    if (name != nullptr)
        static_cast<void>(detail::Store(1, detail::kKindFrameMark, name, 0.0));
}

void record_counter(const Name* name, double value) noexcept
{
    if (name != nullptr)
        static_cast<void>(detail::Store(1, detail::kKindCounter, name, value));
}

ZoneGuard::ZoneGuard(const Name* name) noexcept : m_registration(0), m_state(detail::kFinished)
{
    if (name == nullptr)
        return;
    // One slot for the begin and one kept free for the end.
    const std::uint32_t state = detail::Store(2, detail::kKindZoneBegin, name, 0.0);
    if (state != detail::kFinished) {
        ++detail::t_slot.ring->openZones;
        m_registration = detail::t_slot.registration;
        m_state        = state;
    }
}

ZoneGuard::~ZoneGuard()
{
    detail::ThreadSlot& slot = detail::t_slot;
    if (m_registration == 0 || m_registration != slot.registration)
        return;
    if (slot.ring->openZones > 0)
        --slot.ring->openZones;
    // Only for the connection the begin went to; the slot for it is reserved.
    static_cast<void>(detail::Store(1, detail::kKindZoneEnd, nullptr, 0.0, m_state));
}

} // namespace timesaver

#endif // TIMESAVER_IMPLEMENTATION
