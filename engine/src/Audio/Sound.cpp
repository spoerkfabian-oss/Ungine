#include "Engine/Audio/Sound.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"

#include "SoundFile.h"
#include "SoundStream.h"

#include <miniaudio.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>

namespace Engine {

namespace fs = std::filesystem;

namespace {

std::string ResultText(ma_result result) { return ma_result_description(result); }

// Owns an initialized decoder.
struct Decoder {
    ma_decoder decoder{};
    bool       open = false;
    ~Decoder()
    {
        if (open)
            ma_decoder_uninit(&decoder);
    }
};

// miniaudio file access through Vfs: a pak entry's byte range or a disk file. The path handed to
// ma_decoder_init_vfs is UTF-8 (also on Windows).
struct VfsHandle {
    std::ifstream          file;
    std::vector<std::byte> memory; // compressed pak entries are decompressed here
    bool                   inMemory = false;
    std::uint64_t          offset   = 0;
    std::uint64_t          size     = 0;
    std::uint64_t          position = 0;
};

ma_result VfsOpen(ma_vfs*, const char* path, ma_uint32 openMode, ma_vfs_file* out)
{
    if (!out || (openMode & MA_OPEN_MODE_WRITE) != 0)
        return MA_INVALID_ARGS;
    try {
        const std::optional<Vfs::Location> location = Vfs::Locate(PathFromUtf8(path));
        if (!location)
            return MA_DOES_NOT_EXIST;
        auto handle = std::make_unique<VfsHandle>();
        if (location->compressed) {
            std::optional<std::vector<std::byte>> bytes = Vfs::Read(PathFromUtf8(path));
            if (!bytes)
                return MA_DOES_NOT_EXIST;
            handle->memory   = std::move(*bytes);
            handle->inMemory = true;
            handle->size     = handle->memory.size();
            *out             = handle.release();
            return MA_SUCCESS;
        }
        handle->file.open(location->file, std::ios::binary);
        if (!handle->file)
            return MA_ACCESS_DENIED;
        handle->offset = location->offset;
        handle->size   = location->size;
        *out           = handle.release();
        return MA_SUCCESS;
    } catch (...) {
        return MA_ERROR;
    }
}

ma_result VfsOpenW(ma_vfs*, const wchar_t*, ma_uint32, ma_vfs_file*) { return MA_NOT_IMPLEMENTED; }

ma_result VfsClose(ma_vfs*, ma_vfs_file file)
{
    delete static_cast<VfsHandle*>(file);
    return MA_SUCCESS;
}

ma_result VfsRead(ma_vfs*, ma_vfs_file file, void* dst, size_t bytes, size_t* read)
{
    VfsHandle&          h    = *static_cast<VfsHandle*>(file);
    const std::uint64_t left = h.position < h.size ? h.size - h.position : 0;
    const std::size_t   want = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, left));
    std::size_t         got  = 0;
    if (want > 0 && h.inMemory) {
        std::memcpy(dst, h.memory.data() + h.position, want);
        got = want;
        h.position += got;
    } else if (want > 0) {
        h.file.clear();
        h.file.seekg(static_cast<std::streamoff>(h.offset + h.position));
        h.file.read(static_cast<char*>(dst), static_cast<std::streamsize>(want));
        got = static_cast<std::size_t>(h.file.gcount());
        h.position += got;
    }
    if (read)
        *read = got;
    return got == 0 && bytes > 0 ? MA_AT_END : MA_SUCCESS;
}

ma_result VfsWrite(ma_vfs*, ma_vfs_file, const void*, size_t, size_t*) { return MA_ACCESS_DENIED; }

ma_result VfsSeek(ma_vfs*, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin)
{
    VfsHandle&         h    = *static_cast<VfsHandle*>(file);
    const std::int64_t base = origin == ma_seek_origin_start ? 0
                            : origin == ma_seek_origin_end   ? static_cast<std::int64_t>(h.size)
                                                             : static_cast<std::int64_t>(h.position);
    const std::int64_t target = base + offset;
    if (target < 0)
        return MA_INVALID_ARGS;
    h.position = static_cast<std::uint64_t>(target);
    return MA_SUCCESS;
}

ma_result VfsTell(ma_vfs*, ma_vfs_file file, ma_int64* cursor)
{
    *cursor = static_cast<ma_int64>(static_cast<VfsHandle*>(file)->position);
    return MA_SUCCESS;
}

ma_result VfsInfo(ma_vfs*, ma_vfs_file file, ma_file_info* info)
{
    info->sizeInBytes = static_cast<VfsHandle*>(file)->size;
    return MA_SUCCESS;
}

ma_vfs_callbacks g_SoundVfs{VfsOpen, VfsOpenW, VfsClose, VfsRead, VfsWrite, VfsSeek, VfsTell, VfsInfo};

void OpenFile(Decoder& d, const fs::path& file)
{
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0); // native channels / rate
    const ma_result         result = InitFileDecoder(file, config, d.decoder);
    if (result != MA_SUCCESS)
        throw std::runtime_error("'" + PathToUtf8(file) + "': cannot decode (" + ResultText(result) + ")");
    d.open = true;
}

// Reads the whole stream (the length is not always known up front).
void ReadAll(ma_decoder& decoder, SoundData& out)
{
    ma_format   format     = ma_format_f32;
    ma_uint32   channels   = 0;
    ma_uint32   sampleRate = 0;
    ma_decoder_get_data_format(&decoder, &format, &channels, &sampleRate, nullptr, 0);
    if (channels == 0 || sampleRate == 0)
        throw std::runtime_error("unsupported audio format");
    out.channels   = channels;
    out.sampleRate = sampleRate;
    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &length) == MA_SUCCESS && length > 0)
        out.samples.reserve(static_cast<std::size_t>(length * channels));
    std::array<float, 4096> chunk{};
    const ma_uint64 chunkFrames = chunk.size() / channels;
    for (;;) {
        ma_uint64 read = 0;
        const ma_result result = ma_decoder_read_pcm_frames(&decoder, chunk.data(), chunkFrames, &read);
        out.samples.insert(out.samples.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(read * channels));
        if (read < chunkFrames || result != MA_SUCCESS)
            break;
    }
    out.frames = out.samples.size() / channels;
}

std::string Lower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

ma_result InitFileDecoder(const fs::path& file, const ma_decoder_config& config, ma_decoder& decoder)
{
    return ma_decoder_init_vfs(&g_SoundVfs, PathToUtf8(file).c_str(), &config, &decoder);
}

SoundData LoadSoundFile(const fs::path& file, SoundLoadMode mode)
{
    Decoder d;
    OpenFile(d, file);
    SoundData sound;
    ma_format format = ma_format_f32;
    ma_decoder_get_data_format(&d.decoder, &format, &sound.channels, &sound.sampleRate, nullptr, 0);
    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&d.decoder, &length) != MA_SUCCESS)
        length = 0;
    sound.frames = length;
    const bool stream = mode == SoundLoadMode::Stream ||
                        (mode == SoundLoadMode::Auto && sound.sampleRate > 0 &&
                         static_cast<double>(length) / sound.sampleRate > kSoundStreamThresholdSeconds);
    if (stream) {
        std::error_code ec;
        sound.streamFile = fs::absolute(file, ec).lexically_normal();
        return sound;
    }
    try {
        ReadAll(d.decoder, sound);
    } catch (const std::exception& e) {
        throw std::runtime_error("'" + PathToUtf8(file) + "': " + e.what());
    }
    return sound;
}

// --- Streaming ------------------------------------------------------------------------------------

struct SoundStream::Decoder {
    ma_decoder decoder{};
    bool       open = false;
    ~Decoder()
    {
        if (open)
            ma_decoder_uninit(&decoder);
    }
};

std::shared_ptr<SoundStream> SoundStream::Open(const fs::path& file, std::uint64_t startFrame, std::uint32_t bufferFrames,
                                               std::uint32_t prefillFrames, std::string* error, bool loop)
{
    std::shared_ptr<SoundStream> stream(new SoundStream());
    stream->m_File       = file;
    stream->m_StartFrame = startFrame;
    stream->m_Capacity   = std::max<std::uint64_t>(bufferFrames, 256);
    stream->m_Looping.store(loop, std::memory_order_relaxed);
    std::string message;
    if (!stream->OpenDecoder(message)) {
        if (error)
            *error = message;
        return nullptr;
    }
    stream->m_Length = stream->m_DecoderLength;
    stream->m_Ring.assign(static_cast<std::size_t>(stream->m_Capacity * stream->m_Channels), 0.0f);
    stream->m_Opened.store(true, std::memory_order_release);
    stream->Fill(prefillFrames);
    return stream;
}

std::shared_ptr<SoundStream> SoundStream::OpenDeferred(const fs::path& file, std::uint64_t startFrame, std::uint32_t bufferFrames,
                                                       std::uint32_t prefillFrames, std::uint32_t channels,
                                                       std::uint32_t sampleRate, std::uint64_t length, bool loop)
{
    std::shared_ptr<SoundStream> stream(new SoundStream());
    stream->m_File       = file;
    stream->m_StartFrame = startFrame;
    stream->m_Prefill    = prefillFrames;
    stream->m_Channels   = channels;
    stream->m_SampleRate = sampleRate;
    stream->m_Length     = length;
    stream->m_Capacity   = std::max<std::uint64_t>(bufferFrames, 256);
    stream->m_CursorBase = startFrame;
    stream->m_Cursor.store(startFrame, std::memory_order_relaxed);
    stream->m_Looping.store(loop, std::memory_order_relaxed);
    if (channels == 0 || sampleRate == 0) {
        stream->m_Failed.store(true, std::memory_order_release);
        stream->m_Ended.store(true, std::memory_order_release);
        return stream;
    }
    stream->m_Ring.assign(static_cast<std::size_t>(stream->m_Capacity * channels), 0.0f);
    return stream;
}

// Producer (or Open): the decoder at the start frame. A deferred stream keeps the format it was
// created with; the consumer does not read the cursor fields before m_Opened is published.
bool SoundStream::OpenDecoder(std::string& error)
{
    m_Decoder                      = std::make_unique<Decoder>();
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0); // native channels / rate
    const ma_result         result = InitFileDecoder(m_File, config, m_Decoder->decoder);
    if (result != MA_SUCCESS) {
        error = ResultText(result);
        m_Decoder.reset();
        return false;
    }
    m_Decoder->open     = true;
    ma_decoder& decoder = m_Decoder->decoder;
    ma_format   format  = ma_format_f32;
    ma_uint32   channels = 0, sampleRate = 0;
    ma_decoder_get_data_format(&decoder, &format, &channels, &sampleRate, nullptr, 0);
    if (channels == 0 || sampleRate == 0) {
        error = "unsupported audio format";
        return false;
    }
    if (m_Channels == 0) { // Open: the format comes from here
        m_Channels   = channels;
        m_SampleRate = sampleRate;
    } else if (channels != m_Channels || sampleRate != m_SampleRate) {
        error = "the file changed its format";
        return false;
    }
    ma_uint64 length = 0;
    m_DecoderLength  = ma_decoder_get_length_in_pcm_frames(&decoder, &length) == MA_SUCCESS ? length : 0;
    std::uint64_t start = m_StartFrame;
    if (start > 0 && ma_decoder_seek_to_pcm_frame(&decoder, start) != MA_SUCCESS)
        start = 0;
    m_CursorBase = start;
    m_Cursor.store(start, std::memory_order_relaxed);
    return true;
}

SoundStream::~SoundStream() = default;

bool SoundStream::Saturated() const
{
    if (m_SeekEpoch.load(std::memory_order_acquire) != m_AckEpoch.load(std::memory_order_acquire))
        return false;
    if (m_Failed.load(std::memory_order_acquire))
        return true;
    if (!m_Opened.load(std::memory_order_acquire))
        return false;
    if (m_Ended.load(std::memory_order_acquire))
        return !m_Looping.load(std::memory_order_acquire); // looping switched on after the end: rewind
    return m_Write.load(std::memory_order_relaxed) - m_Read.load(std::memory_order_acquire) >= m_Capacity;
}

std::uint64_t SoundStream::Fill(std::uint64_t maxFrames)
{
    m_WakePending.store(false, std::memory_order_relaxed);
    if (m_Failed.load(std::memory_order_relaxed))
        return 0;
    const bool opening = !m_Opened.load(std::memory_order_relaxed);
    if (opening) { // deferred: the decoder opens here, off the caller's thread
        std::string error;
        if (!OpenDecoder(error)) {
            ENGINE_WARN("Audio: cannot stream '{}' ({})", PathToUtf8(m_File), error);
            m_Ended.store(true, std::memory_order_relaxed);
            m_Failed.store(true, std::memory_order_release);
            return 0;
        }
        maxFrames = std::max(maxFrames, m_Prefill);
    }
    ma_decoder& decoder = m_Decoder->decoder;
    if (const std::uint32_t epoch = m_SeekEpoch.load(std::memory_order_acquire); epoch != m_HandledEpoch) {
        const std::uint64_t target = m_SeekTarget.load(std::memory_order_relaxed);
        const bool          sought = ma_decoder_seek_to_pcm_frame(&decoder, target) == MA_SUCCESS;
        m_Ended.store(!sought, std::memory_order_relaxed);
        m_HandledEpoch = epoch;
        m_AckTarget.store(target, std::memory_order_relaxed);
        m_AckWritten.store(m_Write.load(std::memory_order_relaxed), std::memory_order_relaxed); // stale from here back
        m_AckEpoch.store(epoch, std::memory_order_release);
    }
    // Looping switched on after the end was reached (e.g. a clip shorter than the prefill): go on
    // at the start instead of ending.
    if (m_Ended.load(std::memory_order_relaxed) && m_Looping.load(std::memory_order_relaxed)) {
        if (ma_decoder_seek_to_pcm_frame(&decoder, 0) == MA_SUCCESS)
            m_Ended.store(false, std::memory_order_relaxed);
        else
            m_Failed.store(true, std::memory_order_release);
    }
    std::uint64_t decoded = 0;
    bool          rewound = false; // looping: one rewind without new frames means an empty stream
    while (decoded < maxFrames && !m_Ended.load(std::memory_order_relaxed)) {
        const std::uint64_t write = m_Write.load(std::memory_order_relaxed);
        const std::uint64_t free  = m_Capacity - (write - m_Read.load(std::memory_order_acquire));
        const std::uint64_t at    = write % m_Capacity;
        const std::uint64_t want  = std::min({free, m_Capacity - at, maxFrames - decoded});
        if (want == 0)
            break;
        ma_uint64       got    = 0;
        const ma_result result = ma_decoder_read_pcm_frames(&decoder, m_Ring.data() + at * m_Channels, want, &got);
        if (got > 0) {
            m_Write.store(write + got, std::memory_order_release);
            decoded += got;
            rewound = false;
        }
        if (got < want || (result != MA_SUCCESS && result != MA_AT_END)) {
            const bool failed  = result != MA_SUCCESS && result != MA_AT_END;
            const bool looping = m_Looping.load(std::memory_order_relaxed);
            if (!failed && !rewound && looping && ma_decoder_seek_to_pcm_frame(&decoder, 0) == MA_SUCCESS) {
                rewound = true; // seamless loop: the next frames continue at the start
                continue;
            }
            if (failed || looping) // a decode error, or a looping stream without frames: final
                m_Failed.store(true, std::memory_order_release);
            m_Ended.store(true, std::memory_order_release);
        }
    }
    if (opening)
        m_Opened.store(true, std::memory_order_release); // the consumer starts with the prefilled frames
    return decoded;
}

void SoundStream::Copy(float* out, std::uint64_t from, std::uint64_t frames) const
{
    const std::uint64_t at    = from % m_Capacity;
    const std::uint64_t first = std::min(frames, m_Capacity - at);
    std::memcpy(out, m_Ring.data() + at * m_Channels, static_cast<std::size_t>(first * m_Channels) * sizeof(float));
    if (frames > first)
        std::memcpy(out + first * m_Channels, m_Ring.data(), static_cast<std::size_t>((frames - first) * m_Channels) * sizeof(float));
}

void SoundStream::Wake()
{
    if (std::atomic<std::uint32_t>* signal = m_Waker.load(std::memory_order_acquire)) {
        signal->fetch_add(1, std::memory_order_release);
        signal->notify_one();
    }
}

std::uint64_t SoundStream::Read(float* out, std::uint64_t frames)
{
    const auto silence = [&](std::uint64_t from) {
        if (out && frames > from)
            std::fill(out + from * m_Channels, out + frames * m_Channels, 0.0f);
    };
    if (!m_Opened.load(std::memory_order_acquire)) { // deferred and not open yet: not started
        if (m_Failed.load(std::memory_order_acquire))
            return 0; // it never will: the end
        silence(0);
        return frames;
    }
    const std::uint32_t requested = m_SeekEpoch.load(std::memory_order_acquire);
    const std::uint32_t acked     = m_AckEpoch.load(std::memory_order_acquire);
    if (requested != acked) { // the producer has not seeked yet: everything buffered is stale
        // Drop it now, so the producer has room for the frames after the seek (frames written
        // until it acknowledges are skipped by the AckWritten bound below as well).
        const std::uint64_t stale = m_Write.load(std::memory_order_acquire);
        if (stale > m_Read.load(std::memory_order_relaxed))
            m_Read.store(stale, std::memory_order_release);
        silence(0);
        return frames;
    }
    std::uint64_t read = m_Read.load(std::memory_order_relaxed);
    if (m_ConsumerEpoch != acked) { // first read after a seek: drop the frames from before it
        m_ConsumerEpoch = acked;
        read            = std::max(read, m_AckWritten.load(std::memory_order_relaxed));
        m_CursorBase    = m_AckTarget.load(std::memory_order_relaxed);
        m_Played        = 0;
    }
    // Before the write count: the frames written up to the end are all visible then.
    const bool          looping   = m_Looping.load(std::memory_order_relaxed);
    const bool          finished  = m_Failed.load(std::memory_order_acquire) || (m_Ended.load(std::memory_order_acquire) && !looping);
    const std::uint64_t written   = m_Write.load(std::memory_order_acquire);
    const std::uint64_t available = written - read;
    const std::uint64_t n         = std::min(available, frames);
    if (out && n > 0)
        Copy(out, read, n);
    m_Read.store(read + n, std::memory_order_release);
    m_Played += n;
    const std::uint64_t position = m_CursorBase + m_Played;
    m_Cursor.store(looping && m_Length > 0 ? position % m_Length : position, std::memory_order_relaxed);
    // Half empty: wake the producer (once until it starts filling).
    if (!finished && (written - (read + n)) * 2 <= m_Capacity && !m_WakePending.exchange(true, std::memory_order_relaxed))
        Wake();
    if (n == frames)
        return frames;
    if (finished && n == available)
        return n; // the end of the stream
    m_Underruns.fetch_add(1, std::memory_order_relaxed);
    silence(n);
    return frames;
}

void SoundStream::RequestSeek(std::uint64_t frame)
{
    m_SeekTarget.store(frame, std::memory_order_relaxed);
    m_SeekEpoch.fetch_add(1, std::memory_order_release);
    Wake();
}

void SoundStream::SetLooping(bool loop)
{
    m_Looping.store(loop, std::memory_order_release);
    if (loop)
        Wake(); // an ended stream continues at the start
}

SoundStreamer::~SoundStreamer()
{
    {
        std::lock_guard lock(m_Mutex);
        m_Stop = true;
        for (const std::shared_ptr<SoundStream>& stream : m_Streams)
            stream->m_Waker.store(nullptr, std::memory_order_release);
    }
    Signal();
    if (m_Thread.joinable())
        m_Thread.join();
}

void SoundStreamer::Signal()
{
    m_Signal.fetch_add(1, std::memory_order_release);
    m_Signal.notify_one();
}

void SoundStreamer::Add(std::shared_ptr<SoundStream> stream)
{
    {
        std::lock_guard lock(m_Mutex);
        stream->m_Waker.store(&m_Signal, std::memory_order_release);
        m_Streams.push_back(std::move(stream));
        if (!m_Thread.joinable())
            m_Thread = std::thread([this] { Run(); });
    }
    Signal();
}

void SoundStreamer::Remove(const SoundStream* stream)
{
    std::lock_guard lock(m_Mutex);
    std::erase_if(m_Streams, [&](const std::shared_ptr<SoundStream>& s) {
        if (s.get() != stream)
            return false;
        s->m_Waker.store(nullptr, std::memory_order_release);
        return true;
    });
}

bool SoundStreamer::Empty()
{
    std::lock_guard lock(m_Mutex);
    return m_Streams.empty();
}

bool SoundStreamer::WaitSaturated(double timeoutSeconds)
{
    std::unique_lock lock(m_Mutex);
    Signal();
    return m_Filled.wait_for(lock, std::chrono::duration<double>(timeoutSeconds), [&] {
        return std::ranges::all_of(m_Streams, [](const std::shared_ptr<SoundStream>& s) { return s->Saturated(); });
    });
}

void SoundStreamer::Run()
{
    constexpr std::uint64_t kChunkFrames = 4096; // per stream and pass: streams take turns
    std::vector<std::shared_ptr<SoundStream>> streams;
    std::unique_lock lock(m_Mutex);
    while (!m_Stop) {
        // Read before the pass: work signalled during it makes the wait below return at once.
        const std::uint32_t signal = m_Signal.load(std::memory_order_acquire);
        streams = m_Streams;
        lock.unlock();
        bool worked = false;
        for (const std::shared_ptr<SoundStream>& stream : streams)
            worked = stream->Fill(kChunkFrames) > 0 || worked;
        streams.clear(); // a removed stream is destroyed here, off the audio thread
        m_Passes.fetch_add(1, std::memory_order_relaxed);
        lock.lock();
        m_Filled.notify_all();
        if (!worked && !m_Stop) { // full or finished: sleep until a stream, the audio thread or a caller signals
            lock.unlock();
            m_Signal.wait(signal, std::memory_order_acquire);
            lock.lock();
        }
    }
}

bool IsSoundFile(const fs::path& file)
{
    const std::string ext = Lower(PathToUtf8(file.extension()));
    return ext == ".wav" || ext == ".mp3" || ext == ".flac" || ext == ".ogg";
}

void WriteWav(const fs::path& file, const SoundData& sound)
{
    if (sound.Streamed() || sound.channels == 0)
        throw std::runtime_error("WriteWav: needs a decoded sound");
    std::string error;
    const bool  written = WriteFileAtomic(file, [&](std::ostream& out) {
        const auto u32 = [&](std::uint32_t v) {
            const char b[4] = {static_cast<char>(v), static_cast<char>(v >> 8), static_cast<char>(v >> 16), static_cast<char>(v >> 24)};
            out.write(b, 4);
        };
        const auto u16 = [&](std::uint16_t v) {
            const char b[2] = {static_cast<char>(v), static_cast<char>(v >> 8)};
            out.write(b, 2);
        };
        const std::uint32_t dataBytes = static_cast<std::uint32_t>(sound.samples.size() * 2);
        out.write("RIFF", 4);
        u32(36 + dataBytes);
        out.write("WAVEfmt ", 8);
        u32(16);
        u16(1); // PCM
        u16(static_cast<std::uint16_t>(sound.channels));
        u32(sound.sampleRate);
        u32(sound.sampleRate * sound.channels * 2);
        u16(static_cast<std::uint16_t>(sound.channels * 2));
        u16(16);
        out.write("data", 4);
        u32(dataBytes);
        for (float s : sound.samples)
            u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(std::clamp(s, -1.0f, 1.0f) * 32767.0f))));
    }, &error);
    if (!written)
        throw std::runtime_error(error);
}

SoundData MakeTone(float frequency, float seconds, std::uint32_t sampleRate, float amplitude)
{
    SoundData sound;
    sound.sampleRate = sampleRate;
    sound.channels   = 1;
    sound.frames     = static_cast<std::uint64_t>(std::max(seconds, 0.0f) * static_cast<float>(sampleRate));
    sound.samples.resize(static_cast<std::size_t>(sound.frames));
    const double step = 2.0 * std::numbers::pi * frequency / sampleRate;
    for (std::size_t i = 0; i < sound.samples.size(); ++i)
        sound.samples[i] = amplitude * static_cast<float>(std::sin(step * static_cast<double>(i)));
    return sound;
}

SoundData MakeNoise(float seconds, std::uint32_t sampleRate, float amplitude, std::uint32_t seed)
{
    SoundData sound;
    sound.sampleRate = sampleRate;
    sound.channels   = 1;
    sound.frames     = static_cast<std::uint64_t>(std::max(seconds, 0.0f) * static_cast<float>(sampleRate));
    sound.samples.resize(static_cast<std::size_t>(sound.frames));
    std::mt19937                          rng(seed);
    std::uniform_real_distribution<float> dist(-amplitude, amplitude);
    for (float& s : sound.samples)
        s = dist(rng);
    return sound;
}

} // namespace Engine
