#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace Engine {

// Bounds-safe reader over untrusted binary data (cooked models, navmesh bake files). Every read
// checks the size against the remaining bytes (`size > remaining`, never `position + size`, which
// can wrap) and fails without moving when the data is too short. Element counts (Count, String,
// Array) are checked against the remaining bytes before anything is allocated.
class BinaryReader {
public:
    explicit BinaryReader(std::span<const std::byte> data) noexcept : m_Data(data) {}

    template <class T>
    [[nodiscard]] bool Read(T& value) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (sizeof(T) > Remaining())
            return false;
        std::memcpy(&value, m_Data.data() + m_Pos, sizeof(T));
        m_Pos += sizeof(T);
        return true;
    }

    // The next `size` bytes (a view into the data).
    [[nodiscard]] bool Bytes(std::size_t size, std::span<const std::byte>& out) noexcept
    {
        if (size > Remaining())
            return false;
        out = m_Data.subspan(m_Pos, size);
        m_Pos += size;
        return true;
    }

    // A u64 element count. With `minElementBytes` > 0 it must fit the remaining bytes when every
    // element takes at least that many (so a crafted count cannot size a container far beyond the
    // data); 0 leaves it unchecked except for fitting std::size_t. Fails without moving.
    [[nodiscard]] bool Count(std::size_t minElementBytes, std::size_t& out) noexcept
    {
        const std::size_t start = m_Pos;
        std::uint64_t     n     = 0;
        if (!Read(n))
            return false;
        bool fits = minElementBytes == 0 || n <= Remaining() / minElementBytes;
        if constexpr (sizeof(std::size_t) < sizeof(std::uint64_t))
            fits = fits && n <= std::numeric_limits<std::size_t>::max();
        if (!fits) {
            m_Pos = start;
            return false;
        }
        out = static_cast<std::size_t>(n);
        return true;
    }

    // A string with a u64 byte length in front. Fails without moving.
    [[nodiscard]] bool String(std::string& out)
    {
        const std::size_t          start = m_Pos;
        std::size_t                n     = 0;
        std::span<const std::byte> bytes;
        if (!Count(1, n) || !Bytes(n, bytes)) {
            m_Pos = start;
            return false;
        }
        out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return true;
    }

    // Trivially copyable elements with a u64 element count in front. Fails without moving.
    template <class T>
    [[nodiscard]] bool Array(std::vector<T>& out)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const std::size_t          start = m_Pos;
        std::size_t                n     = 0;
        std::span<const std::byte> bytes;
        if (!Count(sizeof(T), n) || !Bytes(n * sizeof(T), bytes)) {
            m_Pos = start;
            return false;
        }
        out.resize(n);
        if (n > 0) // memcpy from / to null is undefined even for 0 bytes
            std::memcpy(out.data(), bytes.data(), bytes.size());
        return true;
    }

    [[nodiscard]] std::size_t Remaining() const noexcept { return m_Data.size() - m_Pos; }
    [[nodiscard]] std::size_t Position() const noexcept { return m_Pos; }
    [[nodiscard]] bool        AtEnd() const noexcept { return m_Pos == m_Data.size(); }

private:
    std::span<const std::byte> m_Data;
    std::size_t                m_Pos = 0;
};

} // namespace Engine
