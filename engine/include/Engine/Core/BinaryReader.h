#pragma once
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>

namespace Engine {

// Bounds-safe reader over untrusted binary data (cooked models, navmesh bake files). Every read
// checks the size against the remaining bytes (`size > remaining`, never `position + size`, which
// can wrap) and fails without moving when the data is too short. Callers check element counts
// against Remaining() before they size containers.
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

    [[nodiscard]] std::size_t Remaining() const noexcept { return m_Data.size() - m_Pos; }
    [[nodiscard]] bool        AtEnd() const noexcept { return m_Pos == m_Data.size(); }

private:
    std::span<const std::byte> m_Data;
    std::size_t                m_Pos = 0;
};

} // namespace Engine
