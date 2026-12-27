#pragma once
#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

inline constexpr int           kTileChunkSize  = 16;      // tiles per side
inline constexpr int           kMaxTileCell    = 32767;   // cells go from -32768 to this
inline constexpr std::size_t   kMaxTileChunks  = 16384;   // 4 million cells
inline constexpr std::uint32_t kMaxTileNumber  = 65535;
inline constexpr std::int64_t  kMaxFilledCells = 4'194'304; // of one rectangle or fill

struct TileChunk {
    glm::ivec2 at{0}; // chunk coordinates: its lower left cell is at * kTileChunkSize
    std::array<std::uint16_t, kTileChunkSize * kTileChunkSize> tiles{}; // rows from the bottom; 0: empty

    [[nodiscard]] bool Empty() const;
    bool operator==(const TileChunk&) const = default;
};

// Rectangle of cells; `max` belongs to it.
struct TileRect {
    glm::ivec2 min{0}, max{0};
    [[nodiscard]] glm::ivec2 Size() const { return max - min + 1; }
    bool operator==(const TileRect&) const = default;
};

// The painted cells of a TileMap: numbers of pictures from 1 (0: empty), x to the right and y up,
// kept in chunks so that levels can grow in every direction. Every change gives it another revision.
class TileGrid {
public:
    [[nodiscard]] std::uint16_t Get(glm::ivec2 cell) const;
    // False: nothing changed (the same tile, outside of the limits, or too many chunks).
    bool Set(glm::ivec2 cell, std::uint16_t tile);
    void Clear();

    [[nodiscard]] const std::vector<TileChunk>& Chunks() const { return m_Chunks; } // by y, then x; none is empty
    [[nodiscard]] bool                          Empty() const { return m_Chunks.empty(); }
    [[nodiscard]] std::uint64_t Revision() const { return m_Revision; } // the same number: the same tiles
    [[nodiscard]] std::optional<TileRect> Bounds() const;               // of the painted cells
    [[nodiscard]] std::size_t             Count() const;                // painted cells

    // One chunk as text, "17x3 0 5": runs in reading order of `tiles`. Parse ignores what is not a chunk (false).
    [[nodiscard]] static std::string ToText(const TileChunk& chunk);
    bool                             AddFromText(glm::ivec2 chunk, std::string_view text);

    bool operator==(const TileGrid& o) const { return m_Revision == o.m_Revision || m_Chunks == o.m_Chunks; }

private:
    void                   Changed();
    std::vector<TileChunk> m_Chunks;
    std::uint64_t          m_Revision = 0;
};

// Pictures to paint side by side (a part of the palette): rows from the bottom.
struct TileStamp {
    int                        width = 1;
    std::vector<std::uint16_t> tiles{1};
    [[nodiscard]] int           Height() const { return width > 0 ? static_cast<int>(tiles.size()) / width : 0; }
    [[nodiscard]] std::uint16_t At(glm::ivec2 offset) const; // repeats in every direction
};

// All return whether something changed. More than kMaxFilledCells at once: nothing (emptying a rectangle has no limit).
bool PaintTiles(TileGrid& grid, glm::ivec2 lowerLeft, const TileStamp& stamp);
bool FillTiles(TileGrid& grid, const TileRect& rect, const TileStamp& stamp);
// The connected cells with the same tile as `start`; stays inside of the painted area.
bool FloodTiles(TileGrid& grid, glm::ivec2 start, const TileStamp& stamp);
// Cells between two points of a stroke, without gaps.
void TileLine(glm::ivec2 from, glm::ivec2 to, const std::function<void(glm::ivec2)>& cell);

// Few rectangles that cover exactly the cells whose tile `wanted` accepts (never asked for empty ones).
[[nodiscard]] std::vector<TileRect> MergeTiles(const TileGrid& grid, const std::function<bool(std::uint16_t)>& wanted);

} // namespace Engine
