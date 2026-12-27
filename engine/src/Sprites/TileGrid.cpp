#include "Engine/Sprites/TileGrid.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <charconv>
#include <cstddef>
#include <unordered_map>

namespace Engine {

namespace {
constexpr int FloorDiv(int value, int by) { return value >= 0 ? value / by : -((-value + by - 1) / by); }

glm::ivec2 ChunkOf(glm::ivec2 cell) { return {FloorDiv(cell.x, kTileChunkSize), FloorDiv(cell.y, kTileChunkSize)}; }

std::size_t IndexIn(glm::ivec2 cell, glm::ivec2 chunk)
{
    const glm::ivec2 local = cell - chunk * kTileChunkSize;
    return static_cast<std::size_t>(local.y * kTileChunkSize + local.x);
}

bool Inside(glm::ivec2 cell)
{
    return cell.x >= -kMaxTileCell - 1 && cell.y >= -kMaxTileCell - 1 && cell.x <= kMaxTileCell && cell.y <= kMaxTileCell;
}

auto Locate(auto& chunks, glm::ivec2 at)
{
    const auto before = [](const glm::ivec2& a, const glm::ivec2& b) { return a.y != b.y ? a.y < b.y : a.x < b.x; };
    return std::ranges::lower_bound(chunks, at, before, &TileChunk::at);
}
} // namespace

bool TileChunk::Empty() const
{
    return std::ranges::all_of(tiles, [](std::uint16_t t) { return t == 0; });
}

void TileGrid::Changed()
{
    static std::atomic<std::uint64_t> next{0};
    m_Revision = ++next;
}

std::uint16_t TileGrid::Get(glm::ivec2 cell) const
{
    if (!Inside(cell))
        return 0;
    const glm::ivec2 at = ChunkOf(cell);
    const auto       it = Locate(m_Chunks, at);
    return it != m_Chunks.end() && it->at == at ? it->tiles[IndexIn(cell, at)] : std::uint16_t{0};
}

bool TileGrid::Set(glm::ivec2 cell, std::uint16_t tile)
{
    if (!Inside(cell))
        return false;
    const glm::ivec2 at = ChunkOf(cell);
    auto             it = Locate(m_Chunks, at);
    if (it == m_Chunks.end() || it->at != at) {
        if (tile == 0 || m_Chunks.size() >= kMaxTileChunks)
            return false;
        it = m_Chunks.insert(it, TileChunk{.at = at});
    }
    std::uint16_t& stored = it->tiles[IndexIn(cell, at)];
    if (stored == tile)
        return false;
    stored = tile;
    if (tile == 0 && it->Empty())
        m_Chunks.erase(it);
    Changed();
    return true;
}

void TileGrid::Clear()
{
    if (m_Chunks.empty())
        return;
    m_Chunks.clear();
    Changed();
}

std::optional<TileRect> TileGrid::Bounds() const
{
    std::optional<TileRect> bounds;
    for (const TileChunk& chunk : m_Chunks)
        for (int i = 0; i < kTileChunkSize * kTileChunkSize; ++i)
            if (chunk.tiles[static_cast<std::size_t>(i)] != 0) {
                const glm::ivec2 cell = chunk.at * kTileChunkSize + glm::ivec2(i % kTileChunkSize, i / kTileChunkSize);
                bounds = bounds ? TileRect{glm::min(bounds->min, cell), glm::max(bounds->max, cell)} : TileRect{cell, cell};
            }
    return bounds;
}

std::size_t TileGrid::Count() const
{
    std::size_t count = 0;
    for (const TileChunk& chunk : m_Chunks)
        count += static_cast<std::size_t>(std::ranges::count_if(chunk.tiles, [](std::uint16_t t) { return t != 0; }));
    return count;
}

std::string TileGrid::ToText(const TileChunk& chunk)
{
    std::string text;
    for (std::size_t i = 0; i < chunk.tiles.size();) {
        std::size_t end = i + 1;
        while (end < chunk.tiles.size() && chunk.tiles[end] == chunk.tiles[i])
            ++end;
        if (!text.empty())
            text += ' ';
        if (end - i > 1)
            text += std::to_string(end - i) + 'x';
        text += std::to_string(chunk.tiles[i]);
        i = end;
    }
    return text;
}

bool TileGrid::AddFromText(glm::ivec2 at, std::string_view text)
{
    constexpr int kFirst = (-kMaxTileCell - 1) / kTileChunkSize, kLast = kMaxTileCell / kTileChunkSize;
    if (at.x < kFirst || at.y < kFirst || at.x > kLast || at.y > kLast)
        return false;
    TileChunk   chunk{.at = at};
    std::size_t filled = 0;
    const char* p      = text.data();
    const char* end    = p + text.size();
    const auto  number = [&](std::uint32_t& value) {
        const auto [next, error] = std::from_chars(p, end, value);
        p                        = next;
        return error == std::errc{};
    };
    while (true) {
        while (p != end && *p == ' ')
            ++p;
        if (p == end)
            break;
        std::uint32_t count = 1, tile = 0;
        if (!number(tile))
            return false;
        if (p != end && *p == 'x') {
            ++p;
            count = tile;
            if (!number(tile))
                return false;
        }
        if (tile > kMaxTileNumber || count == 0 || count > chunk.tiles.size() - filled || (p != end && *p != ' '))
            return false;
        std::fill_n(chunk.tiles.begin() + static_cast<std::ptrdiff_t>(filled), count, static_cast<std::uint16_t>(tile));
        filled += count;
    }
    if (filled != chunk.tiles.size())
        return false;
    if (chunk.Empty())
        return true;
    auto it = Locate(m_Chunks, at);
    if (it != m_Chunks.end() && it->at == at)
        *it = chunk;
    else if (m_Chunks.size() >= kMaxTileChunks)
        return false;
    else
        m_Chunks.insert(it, chunk);
    Changed();
    return true;
}

std::uint16_t TileStamp::At(glm::ivec2 offset) const
{
    const int height = Height();
    if (width <= 0 || height <= 0)
        return 0;
    const int x = ((offset.x % width) + width) % width, y = ((offset.y % height) + height) % height;
    return tiles[static_cast<std::size_t>(y * width + x)];
}

bool PaintTiles(TileGrid& grid, glm::ivec2 lowerLeft, const TileStamp& stamp)
{
    return FillTiles(grid, {lowerLeft, lowerLeft + glm::ivec2(stamp.width - 1, stamp.Height() - 1)}, stamp);
}

bool FillTiles(TileGrid& grid, const TileRect& rect, const TileStamp& stamp)
{
    const glm::ivec2 min = glm::max(rect.min, glm::ivec2(-kMaxTileCell - 1)), max = glm::min(rect.max, glm::ivec2(kMaxTileCell));
    if (min.x > max.x || min.y > max.y)
        return false;
    bool       changed = false;
    const bool erases  = std::ranges::all_of(stamp.tiles, [](std::uint16_t t) { return t == 0; });
    if (erases) { // only what is painted: the area may be as large as the whole grid
        std::vector<glm::ivec2> chunks;
        for (const TileChunk& chunk : grid.Chunks())
            chunks.push_back(chunk.at * kTileChunkSize);
        for (auto it = chunks.rbegin(); it != chunks.rend(); ++it) { // from the back: chunks that become empty go away
            const glm::ivec2 from = glm::max(min, *it), to = glm::min(max, *it + kTileChunkSize - 1);
            for (int y = from.y; y <= to.y; ++y)
                for (int x = from.x; x <= to.x; ++x)
                    changed |= grid.Set({x, y}, 0);
        }
        return changed;
    }
    if ((static_cast<std::int64_t>(max.x) - min.x + 1) * (static_cast<std::int64_t>(max.y) - min.y + 1) > kMaxFilledCells)
        return false;
    for (int y = min.y; y <= max.y; ++y)
        for (int x = min.x; x <= max.x; ++x)
            changed |= grid.Set({x, y}, stamp.At(glm::ivec2(x, y) - rect.min));
    return changed;
}

bool FloodTiles(TileGrid& grid, glm::ivec2 start, const TileStamp& stamp)
{
    const auto bounds = grid.Bounds();
    const auto within = [&](glm::ivec2 c) {
        return c.x >= bounds->min.x && c.y >= bounds->min.y && c.x <= bounds->max.x && c.y <= bounds->max.y;
    };
    if (!bounds || !within(start))
        return false;
    const std::uint16_t from = grid.Get(start);
    // Marks per chunk: a few tiles far apart make large bounds.
    std::unordered_map<std::uint64_t, std::bitset<kTileChunkSize * kTileChunkSize>> seen;
    std::vector<glm::ivec2> open, cells;
    const auto              visit = [&](glm::ivec2 c) {
        const glm::ivec2 at  = ChunkOf(c);
        auto             bit = seen[(static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.y)) << 32) | static_cast<std::uint32_t>(at.x)][IndexIn(c, at)];
        const bool       first = !bit;
        bit                    = true;
        if (first)
            open.push_back(c);
    };
    visit(start);
    while (!open.empty()) {
        const glm::ivec2 cell = open.back();
        open.pop_back();
        cells.push_back(cell);
        if (static_cast<std::int64_t>(cells.size()) > kMaxFilledCells)
            return false;
        for (const glm::ivec2 step : {glm::ivec2(1, 0), glm::ivec2(-1, 0), glm::ivec2(0, 1), glm::ivec2(0, -1)})
            if (const glm::ivec2 next = cell + step; within(next) && grid.Get(next) == from)
                visit(next);
    }
    bool changed = false;
    for (const glm::ivec2 cell : cells)
        changed |= grid.Set(cell, stamp.At(cell - start));
    return changed;
}

void TileLine(glm::ivec2 from, glm::ivec2 to, const std::function<void(glm::ivec2)>& cell)
{
    const glm::ivec2 way = glm::abs(to - from), step(to.x > from.x ? 1 : -1, to.y > from.y ? 1 : -1);
    int              error = way.x - way.y;
    while (true) {
        cell(from);
        if (from == to)
            return;
        const int twice = 2 * error;
        if (twice > -way.y) {
            error -= way.y;
            from.x += step.x;
        }
        if (twice < way.x) {
            error += way.x;
            from.y += step.y;
        }
    }
}

std::vector<TileRect> MergeTiles(const TileGrid& grid, const std::function<bool(std::uint16_t)>& wanted)
{
    // Runs of every row, joined with an equal run of the row below: level ground stays one piece, so
    // nothing gets caught on seams.
    std::vector<TileRect> done, open, next;
    const auto&           chunks = grid.Chunks();
    for (std::size_t first = 0; first < chunks.size();) {
        std::size_t last = first;
        while (last < chunks.size() && chunks[last].at.y == chunks[first].at.y)
            ++last;
        for (int row = 0; row < kTileChunkSize; ++row) {
            const int y = chunks[first].at.y * kTileChunkSize + row;
            next.clear();
            for (std::size_t c = first; c < last; ++c)
                for (int column = 0; column < kTileChunkSize; ++column) {
                    const std::uint16_t tile = chunks[c].tiles[static_cast<std::size_t>(row * kTileChunkSize + column)];
                    if (tile == 0 || !wanted(tile))
                        continue;
                    const int x = chunks[c].at.x * kTileChunkSize + column;
                    if (!next.empty() && next.back().max.x == x - 1)
                        next.back().max.x = x;
                    else
                        next.push_back({{x, y}, {x, y}});
                }
            std::size_t o = 0; // both lists are sorted by x
            for (TileRect& run : next) {
                while (o < open.size() && open[o].min.x < run.min.x)
                    done.push_back(open[o++]);
                if (o < open.size() && open[o].min.x == run.min.x) {
                    if (open[o].max.x == run.max.x && open[o].max.y == y - 1)
                        run.min.y = open[o].min.y;
                    else
                        done.push_back(open[o]);
                    ++o;
                }
            }
            done.insert(done.end(), open.begin() + static_cast<std::ptrdiff_t>(o), open.end());
            open.swap(next);
        }
        first = last;
    }
    done.insert(done.end(), open.begin(), open.end());
    return done;
}

} // namespace Engine
