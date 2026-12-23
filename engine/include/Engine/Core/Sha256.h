#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace Engine {

// SHA-256 (FIPS 180-4), for checking downloads against published checksums.
class Sha256 {
public:
    void                                       Update(std::span<const std::byte> bytes);
    [[nodiscard]] std::array<std::uint8_t, 32> Finish(); // once

private:
    void Block(const std::uint8_t* block);

    std::array<std::uint32_t, 8> m_State{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::array<std::uint8_t, 64> m_Buffer{};
    std::uint64_t                m_Bytes = 0;
};

[[nodiscard]] std::string                Sha256Hex(std::span<const std::byte> bytes);     // lowercase
[[nodiscard]] std::optional<std::string> Sha256HexOfFile(const std::filesystem::path& file); // nullopt: unreadable

} // namespace Engine
