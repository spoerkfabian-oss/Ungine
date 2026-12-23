#pragma once
// Engine-private: streamed sounds. A streaming thread (SoundStreamer) decodes the file into a
// single-producer / single-consumer ring buffer; the audio thread only copies frames out of that
// buffer (no file access, no locks, no allocation). Free of miniaudio types so tests can use it.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Engine {

class SoundStream {
public:
    // Opens `file` (pak entry or disk) at `startFrame` with room for `bufferFrames` decoded frames
    // and decodes up to `prefillFrames` of them right away (caller's thread). `loop` is the initial
    // looping state, so a sound shorter than the prefill loops already there. Null if the file
    // cannot be decoded (`error` says why).
    [[nodiscard]] static std::shared_ptr<SoundStream> Open(const std::filesystem::path& file, std::uint64_t startFrame,
                                                           std::uint32_t bufferFrames, std::uint32_t prefillFrames,
                                                           std::string* error = nullptr, bool loop = false);
    // Like Open, but nothing is read here: the first Fill (the streaming thread) opens the decoder,
    // seeks and decodes at least `prefillFrames`. The format comes from the caller (the decoded
    // header, SoundData); a file that no longer opens with that format fails the stream (Read then
    // reports the end). Until the first Fill, Read returns silence without starting: the cursor
    // stays and no underrun is counted.
    [[nodiscard]] static std::shared_ptr<SoundStream> OpenDeferred(const std::filesystem::path& file, std::uint64_t startFrame,
                                                                   std::uint32_t bufferFrames, std::uint32_t prefillFrames,
                                                                   std::uint32_t channels, std::uint32_t sampleRate,
                                                                   std::uint64_t length, bool loop = false);
    ~SoundStream();
    SoundStream(const SoundStream&)            = delete;
    SoundStream& operator=(const SoundStream&) = delete;

    [[nodiscard]] std::uint32_t Channels() const { return m_Channels; }
    [[nodiscard]] std::uint32_t SampleRate() const { return m_SampleRate; }
    [[nodiscard]] std::uint64_t Length() const { return m_Length; } // frames; 0 if the format cannot tell

    // Producer: one thread at a time (Open's caller, then the streaming thread). Opens a deferred
    // stream, handles a pending seek, then decodes into the free space, at most `maxFrames`; loops
    // at the end when looping (also when looping was switched on after the end was reached).
    // Returns the frames decoded (0: buffer full, stream ended or failed).
    std::uint64_t Fill(std::uint64_t maxFrames = ~std::uint64_t{0});
    // Nothing for the producer to do: the buffer is full or the stream is finished (ended and not
    // looping, or failed), and no seek is pending.
    [[nodiscard]] bool Saturated() const;

    // Consumer (audio thread): writes `frames` interleaved frames to `out` (null: skip them).
    // Frames the producer has not delivered yet are silence: an underrun never stalls the mix.
    // Returns fewer frames only at the end of a non-looping stream (or a failed one). Wakes the
    // streaming thread (lock-free) when the buffer runs half empty.
    std::uint64_t Read(float* out, std::uint64_t frames);

    // Any thread.
    void RequestSeek(std::uint64_t frame); // frames read until the producer has seeked are silence
    void SetLooping(bool loop);
    [[nodiscard]] std::uint64_t Cursor() const { return m_Cursor.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint32_t Underruns() const { return m_Underruns.load(std::memory_order_relaxed); }
    [[nodiscard]] bool          Failed() const { return m_Failed.load(std::memory_order_acquire); }

private:
    friend class SoundStreamer;
    struct Decoder;
    SoundStream() = default;
    bool OpenDecoder(std::string& error);
    void Copy(float* out, std::uint64_t from, std::uint64_t frames) const;
    void Wake(); // tells the streaming thread there is work (lock-free; no-op without one)

    std::unique_ptr<Decoder> m_Decoder;
    std::filesystem::path    m_File;         // deferred open
    std::uint64_t            m_StartFrame = 0;
    std::uint64_t            m_Prefill    = 0;
    std::uint64_t            m_DecoderLength = 0; // producer: what the opened decoder reports
    std::uint32_t            m_Channels   = 0;
    std::uint32_t            m_SampleRate = 0;
    std::uint64_t            m_Length     = 0;
    std::uint64_t            m_Capacity   = 0; // frames
    std::vector<float>       m_Ring;           // m_Capacity * m_Channels

    // Monotonic frame counters: written by the producer / read by the consumer.
    std::atomic<std::uint64_t> m_Write{0};
    std::atomic<std::uint64_t> m_Read{0};
    std::atomic<bool>          m_Ended{false};   // producer: the decoder reached the end (rewound if looping is switched on)
    std::atomic<bool>          m_Failed{false};  // producer: cannot produce any more (decode error, empty loop, open failed)
    std::atomic<bool>          m_Opened{false};  // producer: decoder open and prefilled (deferred streams start here)
    std::atomic<bool>          m_Looping{false};
    std::atomic<bool>          m_WakePending{false}; // consumer asked for a fill the producer has not started yet
    std::atomic<std::atomic<std::uint32_t>*> m_Waker{nullptr}; // the streamer's signal while registered
    // Seeks: requests count up m_SeekEpoch; the producer seeks and acknowledges with the frame
    // count written before the seek (those frames are stale) and the new cursor.
    std::atomic<std::uint64_t> m_SeekTarget{0};
    std::atomic<std::uint32_t> m_SeekEpoch{0};
    std::atomic<std::uint32_t> m_AckEpoch{0};
    std::atomic<std::uint64_t> m_AckWritten{0};
    std::atomic<std::uint64_t> m_AckTarget{0};
    std::uint32_t              m_HandledEpoch = 0; // producer
    std::uint32_t              m_ConsumerEpoch = 0; // consumer
    std::uint64_t              m_CursorBase = 0;    // consumer: cursor at the last seek
    std::uint64_t              m_Played     = 0;    // consumer: frames read since then
    std::atomic<std::uint64_t> m_Cursor{0};
    std::atomic<std::uint32_t> m_Underruns{0};
};

// The streaming thread: keeps the buffers of all registered streams filled. Started with the
// first stream; joined by the destructor. It sleeps until there is work: a new stream, a stream's
// buffer running half empty (signalled lock-free by the audio thread), a seek, looping switched on,
// WaitSaturated or shutdown. No streams, or only full / finished ones: no wake-ups at all.
class SoundStreamer {
public:
    SoundStreamer() = default;
    ~SoundStreamer();
    SoundStreamer(const SoundStreamer&)            = delete;
    SoundStreamer& operator=(const SoundStreamer&) = delete;

    void Add(std::shared_ptr<SoundStream> stream);
    // The thread stops filling it (it may still hold a reference for the current pass).
    void Remove(const SoundStream* stream);
    // Blocks until every stream is saturated (offline mixing must not underrun). False on timeout.
    bool WaitSaturated(double timeoutSeconds = 5.0);
    [[nodiscard]] bool Empty();
    // Fill passes the thread has made (tests: an idle thread does not spin).
    [[nodiscard]] std::uint64_t Passes() const { return m_Passes.load(std::memory_order_relaxed); }

private:
    void Run();
    void Signal();

    std::mutex                                m_Mutex;
    std::condition_variable                   m_Filled; // a pass ended
    std::vector<std::shared_ptr<SoundStream>> m_Streams;
    std::thread                               m_Thread;
    bool                                      m_Stop = false;
    std::atomic<std::uint32_t>                m_Signal{0}; // bumped (and notified) for new work
    std::atomic<std::uint64_t>                m_Passes{0};
};

} // namespace Engine
