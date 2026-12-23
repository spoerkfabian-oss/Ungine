#include "Engine/Core/Sha256.h"
#include "Engine/Core/FileSystem.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <vector>

namespace Engine {

namespace {
constexpr std::array<std::uint32_t, 64> kRound = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
} // namespace

void Sha256::Block(const std::uint8_t* block)
{
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i)
        w[i] = std::uint32_t(block[i * 4]) << 24 | std::uint32_t(block[i * 4 + 1]) << 16 | std::uint32_t(block[i * 4 + 2]) << 8 | block[i * 4 + 3];
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i]                   = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = m_State;
    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t t1 = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + ((e & f) ^ (~e & g)) + kRound[i] + w[i];
        const std::uint32_t t2 = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    const std::array<std::uint32_t, 8> add{a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < 8; ++i)
        m_State[i] += add[i];
}

void Sha256::Update(std::span<const std::byte> bytes)
{
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
    std::size_t size = bytes.size();
    std::size_t used = static_cast<std::size_t>(m_Bytes % 64);
    m_Bytes += size;
    while (size > 0) {
        if (used == 0 && size >= 64) {
            Block(data);
            data += 64;
            size -= 64;
            continue;
        }
        const std::size_t n = std::min(size, 64 - used);
        std::memcpy(m_Buffer.data() + used, data, n);
        data += n;
        size -= n;
        used += n;
        if (used == 64) {
            Block(m_Buffer.data());
            used = 0;
        }
    }
}

std::array<std::uint8_t, 32> Sha256::Finish()
{
    const std::uint64_t       bits = m_Bytes * 8;
    std::array<std::byte, 72> tail{};
    tail[0]                   = std::byte{0x80};
    const std::size_t used    = static_cast<std::size_t>(m_Bytes % 64);
    const std::size_t padding = (used < 56 ? 56 : 120) - used; // 0x80, zeros, then the length
    for (std::size_t i = 0; i < 8; ++i)
        tail[padding + i] = static_cast<std::byte>(bits >> (56 - 8 * i));
    Update(std::span(tail).first(padding + 8));
    std::array<std::uint8_t, 32> digest{};
    for (std::size_t i = 0; i < 32; ++i)
        digest[i] = static_cast<std::uint8_t>(m_State[i / 4] >> (24 - 8 * (i % 4)));
    return digest;
}

std::string Sha256Hex(std::span<const std::byte> bytes)
{
    Sha256 hash;
    hash.Update(bytes);
    return HexString(hash.Finish());
}

std::optional<std::string> Sha256HexOfFile(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    Sha256                 hash;
    std::vector<std::byte> chunk(1 << 16);
    while (in) {
        in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        hash.Update(std::span(chunk).first(static_cast<std::size_t>(in.gcount())));
    }
    if (in.bad())
        return std::nullopt;
    return HexString(hash.Finish());
}

} // namespace Engine
