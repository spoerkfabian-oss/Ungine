// The editor's tile maps: making them, the palette in the Inspector, painting in the viewport.
#include "Editor/Editor.h"
#include "Editor/UiTheme.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Platform.h"
#include "Engine/ECS/Registry.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Frustum.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Sprites/TileMap.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <utility>

namespace Engine {

namespace {
struct ToolInfo {
    TileTool    tool;
    const char* name;
    const char* help;
};
constexpr std::array kTools{
    ToolInfo{TileTool::Brush, "Brush", "Paints the chosen tiles. Ctrl: erases"},
    ToolInfo{TileTool::Rectangle, "Rectangle", "Drag an area to fill it. Ctrl: empties it"},
    ToolInfo{TileTool::Fill, "Fill", "Replaces all connected tiles of the same kind"},
    ToolInfo{TileTool::Eraser, "Eraser", "Takes tiles away"},
    ToolInfo{TileTool::Pick, "Pick", "Takes the tile you click as the brush"},
};

TileRect Between(glm::ivec2 a, glm::ivec2 b) { return {glm::min(a, b), glm::max(a, b)}; }

bool IsImage(const std::filesystem::path& file)
{
    std::string ext = PathToUtf8(file.extension());
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".ktx2";
}

void Label(const char* text)
{
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.45f);
    ImGui::SetNextItemWidth(-FLT_MIN);
}
} // namespace

Entity Editor::CreateTileMapEntity(const std::filesystem::path& image)
{
    if (m_PlayState != PlayState::Edit) {
        m_Status = "Stop playing to create tile maps";
        return NullEntity;
    }
    const Entity entity = m_Ctx.scene.CreateEntity("Tile Map");
    TileMap      map{.order = -1}; // figures stand before it
    if (!image.empty())
        map.image = PathToUtf8(image.lexically_normal());
    // As it is seen now: standing in the view from the side, else lying on the ground and carrying what walks on it.
    const auto view = CurrentView();
    if (view == EditorView::Above || view == EditorView::Isometric) {
        m_Ctx.scene.EditTransform(entity).rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
        map.ground                                 = true;
    }
    m_Ctx.scene.GetRegistry().Emplace<TileMap>(entity, std::move(map));
    const Entity roots[] = {entity};
    PushCreated("Create tile map", roots);
    Select(entity);
    m_TileGuess = !image.empty();
    return entity;
}

Entity Editor::AddTileLayer()
{
    const Entity   from = Selected();
    const TileMap* map  = from != NullEntity ? m_Ctx.scene.GetRegistry().TryGet<TileMap>(from) : nullptr;
    if (!map || m_PlayState != PlayState::Edit || IsStreamed(from))
        return NullEntity;
    EndTileStroke();
    TileMap layer = *map;
    layer.tiles   = {};
    layer.order   = std::min(layer.order, 1'000'000) + 1;
    layer.ground  = false; // the one below carries
    const Entity entity = m_Ctx.scene.CreateEntity(m_Ctx.scene.GetRegistry().Get<Name>(from).value + " Layer",
                                                   m_Ctx.scene.GetRegistry().Get<Hierarchy>(from).parent);
    m_Ctx.scene.EditTransform(entity) = m_Ctx.scene.GetTransform(from);
    m_Ctx.scene.GetRegistry().Emplace<TileMap>(entity, std::move(layer));
    const Entity roots[] = {entity};
    PushCreated("Add tile layer", roots);
    Select(entity);
    return entity;
}

bool Editor::TileToolActive() const
{
    if (!m_TileTool || m_PlayState != PlayState::Edit)
        return false;
    const Entity e = Selected();
    return e != NullEntity && !IsStreamed(e) && m_Ctx.scene.GetRegistry().Has<TileMap>(e); // streamed levels are read-only
}

void Editor::BeginTileStroke(glm::ivec2 cell, bool erase)
{
    EndTileStroke();
    const Entity e = Selected();
    m_TileStroke   = TileStroke{.uuid   = m_Ctx.scene.GetRegistry().Get<Uuid>(e).value,
                                .before = SnapshotEntityState(m_Ctx.scene, e),
                                .start  = cell,
                                .last   = cell,
                                .erase  = erase};
}

void Editor::TileDab(glm::ivec2 cell)
{
    const Entity e   = m_TileStroke ? m_Ctx.scene.FindByUuid(m_TileStroke->uuid) : NullEntity;
    TileMap*     map = e != NullEntity ? m_Ctx.scene.GetRegistry().TryGet<TileMap>(e) : nullptr;
    if (!map)
        return;
    const TileStamp  nothing{.width = 1, .tiles = {0}};
    const bool       erase = m_TileStroke->erase;
    const glm::ivec2 size  = erase ? glm::ivec2(1) : glm::ivec2(m_TileBrush.width, m_TileBrush.Height());
    const glm::ivec2 shift = (size - 1) / 2; // the pointer is in the middle of the brush
    TileLine(m_TileStroke->last, cell, [&](glm::ivec2 at) {
        for (int y = 0; y < size.y; ++y)
            for (int x = 0; x < size.x; ++x) { // the pattern goes on from where the stroke began
                const glm::ivec2 c = at - shift + glm::ivec2(x, y);
                (void)map->tiles.Set(c, erase ? nothing.At({0, 0}) : m_TileBrush.At(c - (m_TileStroke->start - shift)));
            }
    });
    m_TileStroke->last = cell;
}

void Editor::EndTileStroke()
{
    if (!m_TileStroke)
        return;
    const TileStroke stroke = *std::exchange(m_TileStroke, std::nullopt);
    PushStateChange(stroke.erase ? "Erase tiles" : "Paint tiles", {{stroke.uuid, stroke.before}}); // none when nothing changed
}

bool Editor::UseTileTool(glm::ivec2 from, glm::ivec2 to, bool erase)
{
    if (!TileToolActive())
        return false;
    TileMap&            map      = m_Ctx.scene.GetRegistry().Get<TileMap>(Selected());
    const std::uint64_t revision = map.tiles.Revision();
    const TileStamp     nothing{.width = 1, .tiles = {0}};
    switch (*m_TileTool) {
    case TileTool::Brush:
    case TileTool::Eraser:
        BeginTileStroke(from, erase || *m_TileTool == TileTool::Eraser);
        TileDab(from);
        TileDab(to);
        break;
    case TileTool::Rectangle:
        BeginTileStroke(from, erase);
        if (const glm::i64vec2 size = Between(from, to).Size(); !erase && size.x * size.y > kMaxFilledCells)
            m_Status = "This rectangle is too large";
        else
            (void)FillTiles(map.tiles, Between(from, to), erase ? nothing : m_TileBrush);
        break;
    case TileTool::Fill:
        BeginTileStroke(from, erase);
        if (!FloodTiles(map.tiles, to, erase ? nothing : m_TileBrush))
            m_Status = "Fill works inside of what is painted already; the rectangle fills empty areas (at most 4 million tiles at once)";
        break;
    case TileTool::Pick:
        if (const std::uint16_t tile = map.tiles.Get(to)) {
            m_TileBrush = {.width = 1, .tiles = {tile}};
            m_TileTool  = TileTool::Brush;
        }
        return false;
    }
    EndTileStroke();
    return map.tiles.Revision() != revision;
}

bool Editor::UpdateTilePainting(float x, float y, float width, float height, bool clicked)
{
    const Entity   e     = Selected();
    const TileMap& map   = m_Ctx.scene.GetRegistry().Get<TileMap>(e);
    const glm::mat4 world = m_Ctx.scene.GetRegistry().Get<WorldTransform>(e).matrix;
    const ImGuiIO& io    = ImGui::GetIO();
    const bool     hovered = io.MousePos.x >= x && io.MousePos.y >= y && io.MousePos.x < x + width && io.MousePos.y < y + height;
    if (m_TileStroke && m_TileStroke->uuid != m_Ctx.scene.GetRegistry().Get<Uuid>(e).value)
        EndTileStroke();
    const auto hit = RaycastTileMap(map, world, CursorRay(x, y, width, height));
    if (!hit) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            EndTileStroke();
        if (clicked)
            m_Status = "Look at the front of the tile map to paint (the view from the side or from above)";
        return clicked;
    }
    const bool erase = io.KeyCtrl || *m_TileTool == TileTool::Eraser;
    if (clicked && hovered) {
        if (*m_TileTool == TileTool::Fill || *m_TileTool == TileTool::Pick) {
            (void)UseTileTool(hit->cell, hit->cell, io.KeyCtrl);
        } else {
            BeginTileStroke(hit->cell, erase);
            if (*m_TileTool != TileTool::Rectangle)
                TileDab(hit->cell);
        }
    } else if (m_TileStroke && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (*m_TileTool == TileTool::Rectangle)
            m_TileStroke->last = hit->cell;
        else if (hit->cell != m_TileStroke->last)
            TileDab(hit->cell);
    } else if (m_TileStroke) {
        if (*m_TileTool == TileTool::Rectangle)
            (void)UseTileTool(m_TileStroke->start, m_TileStroke->last, m_TileStroke->erase);
        EndTileStroke();
    }
    if (!hovered || !TileToolActive())
        return clicked;

    // The grid around the pointer, the brush and what it will paint.
    const CameraData camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const glm::mat4  toScreen = camera.projection * camera.view * world;
    const float      size     = TileSize(map);
    ImDrawList*      list     = ImGui::GetWindowDrawList();
    const auto       project  = [&](glm::vec2 cell, ImVec2& out) {
        const glm::vec4 clip = toScreen * glm::vec4(cell * size, 0.0f, 1.0f);
        if (clip.w <= 1e-4f)
            return false;
        out = ImVec2(x + (clip.x / clip.w * 0.5f + 0.5f) * width, y + (0.5f - clip.y / clip.w * 0.5f) * height);
        return true;
    };
    const auto line = [&](glm::vec2 a, glm::vec2 b, ImU32 color) {
        ImVec2 p, q;
        if (project(a, p) && project(b, q))
            list->AddLine(p, q, color);
    };
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    const glm::vec2 cell(hit->cell);
    ImVec2          here, next;
    if (project(cell, here) && project(cell + 1.0f, next) && std::hypot(next.x - here.x, next.y - here.y) > 6.0f) {
        constexpr int kAround = 24;
        for (int i = -kAround; i <= kAround + 1; ++i) {
            const auto  f     = static_cast<float>(i);
            const ImU32 color = IM_COL32(255, 255, 255, 14);
            line(cell + glm::vec2(f, -kAround), cell + glm::vec2(f, kAround + 1), color);
            line(cell + glm::vec2(-kAround, f), cell + glm::vec2(kAround + 1, f), color);
        }
    }
    const bool single = erase || *m_TileTool == TileTool::Pick || *m_TileTool == TileTool::Fill || *m_TileTool == TileTool::Rectangle;
    const glm::ivec2 brush = single ? glm::ivec2(1) : glm::ivec2(m_TileBrush.width, m_TileBrush.Height());
    TileRect         area{hit->cell - (brush - 1) / 2, {}};
    area.max = area.min + brush - 1;
    if (m_TileStroke && *m_TileTool == TileTool::Rectangle)
        area = Between(m_TileStroke->start, m_TileStroke->last);
    const std::uint64_t preview = PaletteTexture(map);
    if (preview && !m_TileStroke && !single)
        for (int row = 0; row < brush.y; ++row)
            for (int column = 0; column < brush.x; ++column) {
                const int tile = m_TileBrush.At({column, row}) - 1;
                if (tile < 0 || tile >= map.columns * map.rows)
                    continue;
                const glm::vec2 at(area.min + glm::ivec2(column, row));
                const glm::vec2 step(1.0f / static_cast<float>(map.columns), 1.0f / static_cast<float>(map.rows));
                const glm::vec2 uv = glm::vec2(tile % map.columns, tile / map.columns) * step;
                ImVec2          a, b, c, d; // from the upper left
                if (project(at + glm::vec2(0.0f, 1.0f), a) && project(at + 1.0f, b) && project(at + glm::vec2(1.0f, 0.0f), c) && project(at, d))
                    list->AddImageQuad(static_cast<ImTextureID>(preview), a, b, c, d, ImVec2(uv.x, uv.y), ImVec2(uv.x + step.x, uv.y),
                                       ImVec2(uv.x + step.x, uv.y + step.y), ImVec2(uv.x, uv.y + step.y), IM_COL32(255, 255, 255, 150));
            }
    const glm::vec2 lo(area.min), hi(area.max + 1);
    const ImU32     color = erase ? IM_COL32(255, 90, 70, 255) : IM_COL32(255, 200, 40, 255);
    line(lo, {hi.x, lo.y}, color);
    line({hi.x, lo.y}, hi, color);
    line(hi, {lo.x, hi.y}, color);
    line({lo.x, hi.y}, lo, color);
    list->PopClipRect();
    return clicked;
}

std::uint64_t Editor::PaletteTexture(const TileMap& map)
{
    if (m_PaletteImage != map.image) {
        if (m_PaletteTexture)
            m_Ctx.assets.Release(m_PaletteTexture);
        m_PaletteTexture = {};
        m_PaletteImage   = map.image;
        if (!map.image.empty())
            m_PaletteTexture = m_Ctx.assets.LoadTexture(PathFromUtf8(map.image), TextureKind::Color);
    }
    return m_PaletteTexture ? TexturePreview(m_PaletteTexture) : 0;
}

void Editor::ReleasePalette()
{
    if (m_PaletteTexture)
        m_Ctx.assets.Release(m_PaletteTexture);
    m_PaletteTexture = {};
    m_PaletteImage.clear();
}

void Editor::DrawTilePalette(TileMap& map)
{
    const std::uint64_t texture = PaletteTexture(map);
    const Texture*      image   = m_PaletteTexture ? m_Ctx.assets.Get(m_PaletteTexture) : nullptr;
    if (!texture || !image) {
        ImGui::TextDisabled(map.image.empty() ? "Choose an image with tiles first" : "Loading the image ...");
        return;
    }
    const glm::ivec2 pixels(static_cast<int>(image->width), static_cast<int>(image->height));
    if (std::exchange(m_TileGuess, false) && map.columns == 1 && map.rows == 1 && pixels.x % 16 == 0 && pixels.y % 16 == 0) {
        map.columns = std::min(pixels.x / 16, kMaxSpriteCells); // the usual size
        map.rows    = std::min(pixels.y / 16, kMaxSpriteCells);
    }
    int cell[2] = {std::max(pixels.x / map.columns, 1), std::max(pixels.y / map.rows, 1)};
    Label("A tile in the image");
    if (ImGui::InputInt2("##cell", cell, ImGuiInputTextFlags_EnterReturnsTrue)) {
        map.columns = std::clamp(pixels.x / std::max(cell[0], 1), 1, kMaxSpriteCells);
        map.rows    = std::clamp(pixels.y / std::max(cell[1], 1), 1, kMaxSpriteCells);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Width and height of one tile in pixels; the image has %d x %d", pixels.x, pixels.y);

    // The image with a grid: drag over tiles to take them as the brush, or mark the solid ones.
    const float  width  = std::max(ImGui::GetContentRegionAvail().x, 32.0f);
    const float  scale  = std::clamp(width / static_cast<float>(pixels.x), 0.05f, 8.0f);
    const ImVec2 size(static_cast<float>(pixels.x) * scale, static_cast<float>(pixels.y) * scale);
    ImGui::BeginChild("palette", ImVec2(0.0f, std::min(size.y, Ui::Px(320.0f)) + Ui::Px(4.0f)), ImGuiChildFlags_None);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("tiles", size);
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(60, 60, 66, 255));
    list->AddImage(static_cast<ImTextureID>(texture), origin, ImVec2(origin.x + size.x, origin.y + size.y));
    const glm::vec2 step(size.x / static_cast<float>(map.columns), size.y / static_cast<float>(map.rows));
    const auto      cornerOf = [&](glm::ivec2 c) {
        return ImVec2(origin.x + static_cast<float>(c.x) * step.x, origin.y + static_cast<float>(c.y) * step.y);
    };
    if (std::min(step.x, step.y) > 5.0f) {
        for (int c = 0; c <= map.columns; ++c)
            list->AddLine(cornerOf({c, 0}), cornerOf({c, map.rows}), IM_COL32(255, 255, 255, 36));
        for (int r = 0; r <= map.rows; ++r)
            list->AddLine(cornerOf({0, r}), cornerOf({map.columns, r}), IM_COL32(255, 255, 255, 36));
    }
    for (const std::uint16_t tile : map.solid) {
        const glm::ivec2 at((tile - 1) % map.columns, (tile - 1) / map.columns);
        if (at.y >= map.rows)
            continue;
        const ImVec2 a = cornerOf(at), b = cornerOf(at + 1);
        if (m_TileMarkSolid)
            list->AddRectFilled(a, b, IM_COL32(255, 60, 40, 90));
        else
            list->AddRectFilled(ImVec2(b.x - step.x * 0.22f, a.y), ImVec2(b.x, a.y + step.y * 0.22f), IM_COL32(255, 80, 50, 230));
    }
    const ImVec2     mouse = ImGui::GetIO().MousePos;
    const glm::ivec2 over  = glm::clamp(glm::ivec2(glm::floor(glm::vec2(mouse.x - origin.x, mouse.y - origin.y) / step)), glm::ivec2(0),
                                        glm::ivec2(map.columns, map.rows) - 1);
    const int number = over.y * map.columns + over.x + 1;
    if (ImGui::IsItemHovered() && number <= static_cast<int>(kMaxTileNumber)) {
        ImGui::SetTooltip("Tile %d%s", number, TileSolid(map, static_cast<std::uint16_t>(number)) ? " (solid)" : "");
        list->AddRect(cornerOf(over), cornerOf(over + 1), IM_COL32(255, 255, 255, 160));
    }
    if (m_TileMarkSolid) {
        if (ImGui::IsItemActivated())
            m_TileMarkAs = !TileSolid(map, static_cast<std::uint16_t>(number));
        if (ImGui::IsItemActive() && number <= static_cast<int>(kMaxTileNumber))
            SetTileSolid(map, static_cast<std::uint16_t>(number), m_TileMarkAs);
    } else {
        if (ImGui::IsItemActivated())
            m_PaletteFrom = over;
        if (ImGui::IsItemActive()) {
            const TileRect picked = Between(glm::clamp(m_PaletteFrom, glm::ivec2(0), glm::ivec2(map.columns, map.rows) - 1), over);
            m_TileBrush           = {.width = picked.Size().x, .tiles = {}};
            for (int row = picked.max.y; row >= picked.min.y; --row) // the brush counts from the bottom
                for (int column = picked.min.x; column <= picked.max.x; ++column)
                    m_TileBrush.tiles.push_back(static_cast<std::uint16_t>(std::min(row * map.columns + column + 1, static_cast<int>(kMaxTileNumber))));
            if (!m_TileTool || *m_TileTool == TileTool::Eraser || *m_TileTool == TileTool::Pick)
                m_TileTool = TileTool::Brush; // ready to paint
        }
        for (int row = 0; row < m_TileBrush.Height(); ++row)
            for (int column = 0; column < m_TileBrush.width; ++column)
                if (const int tile = m_TileBrush.At({column, row}); tile > 0 && tile <= map.columns * map.rows) {
                    const glm::ivec2 at((tile - 1) % map.columns, (tile - 1) / map.columns);
                    list->AddRect(cornerOf(at), cornerOf(at + 1), IM_COL32(255, 200, 40, 255), 0.0f, 2.0f);
                }
    }
    ImGui::EndChild();
}

void Editor::SetTileSolid(TileMap& map, std::uint16_t tile, bool solid)
{
    const auto it = std::ranges::lower_bound(map.solid, tile);
    const bool is = it != map.solid.end() && *it == tile;
    if (tile == 0 || is == solid)
        return;
    if (solid)
        map.solid.insert(it, tile);
    else
        map.solid.erase(it);
}

void Editor::DrawTileMapInspector(Entity e)
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    TileMap*  map      = registry.TryGet<TileMap>(e);
    if (!map || !Ui::Header("Tile Map", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    ImGui::PushID("tilemap");
    Label("Image");
    if (ImGui::InputTextWithHint("##image", "drag an image with tiles here", &map->image, ImGuiInputTextFlags_EnterReturnsTrue))
        m_TileGuess = true;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("UNGINE_CONTENT")) {
            const std::filesystem::path file = PathFromUtf8(static_cast<const char*>(payload->Data));
            if (IsImage(file)) {
                map->image  = PathToUtf8(file.lexically_normal());
                m_TileGuess = true;
            } else {
                m_Status = "A tile map shows .png, .jpg or .ktx2 images";
            }
        }
        ImGui::EndDragDropTarget();
    }

    const bool editing = m_PlayState == PlayState::Edit;
    ImGui::BeginDisabled(!editing);
    if (ImGui::RadioButton("Select", !m_TileTool))
        m_TileTool.reset();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Clicks in the viewport select things as usual");
    for (const ToolInfo& info : kTools) {
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(info.name).x + ImGui::GetFrameHeight() * 1.5f)
            ImGui::NewLine();
        if (ImGui::RadioButton(info.name, m_TileTool == info.tool))
            m_TileTool = info.tool;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", info.help);
    }
    ImGui::EndDisabled();
    ImGui::Checkbox("Mark the solid tiles", &m_TileMarkSolid);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click tiles below: red ones block figures and objects wherever they are painted");
    if (m_TileMarkSolid) {
        ImGui::SameLine();
        if (ImGui::SmallButton("All")) {
            map->solid.clear();
            for (int tile = 1; tile <= std::min(map->columns * map->rows, static_cast<int>(kMaxTileNumber)); ++tile)
                map->solid.push_back(static_cast<std::uint16_t>(tile));
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("None"))
            map->solid.clear();
    }
    DrawTilePalette(*map);

    if (ImGui::Button("+ Layer"))
        (void)AddTileLayer(); // `map` is invalid from here on
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("An empty tile map with the same tiles before this one, for example for plants or a roof");
    map = registry.TryGet<TileMap>(e);
    if (map && ImGui::TreeNode("Settings")) {
        Label("Tile size");
        ImGui::DragFloat("##size", &map->tileSize, 0.01f, 0.01f, 1000.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        Label("In front (order)");
        ImGui::InputInt("##order", &map->order);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Higher numbers are drawn over lower ones, also over sprites");
        static constexpr const char* kDrawings[] = {"Flat", "Isometric pictures"};
        int                          drawing     = static_cast<int>(map->drawing);
        Label("Pictures");
        if (ImGui::Combo("##drawing", &drawing, kDrawings, 2))
            map->drawing = static_cast<TileDrawing>(drawing);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Isometric: the image shows diamonds (with walls and trees standing on them). Draws them upright\n"
                              "one by one: figures walk behind and before them. Give the floor a layer of its own with a lower order.");
        Label("Color");
        ImGui::ColorEdit4("##color", &map->color.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaPreviewHalf);
        ImGui::Checkbox("Light falls on it", &map->lit);
        bool pixels = !map->smooth;
        if (ImGui::Checkbox("Pixel art (hard pixels)", &pixels))
            map->smooth = !pixels;
        ImGui::Checkbox("Solid ground below all tiles", &map->ground);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("For levels seen from above: figures walk on every painted tile");
        Label("Thickness of solid tiles");
        ImGui::DragFloat("##depth", &map->solidDepth, 0.05f, 0.01f, 10000.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::TreePop();
    }
    if (map)
        ImGui::TextDisabled("%zu tiles painted", map->tiles.Count());
    ImGui::SameLine();
    if (ImGui::SmallButton("Remove tile map"))
        registry.Remove<TileMap>(e);
    ImGui::PopID();
}

} // namespace Engine
