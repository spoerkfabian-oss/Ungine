#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace Engine {

// Content browser move / rename (Editor::MoveContent): rewrites the stored paths of a document's
// JSON (as its file format writes it relative to `oldFolder`) so that it reads correctly from
// `newFolder` after the move. nullopt: nothing to change. Document windows (blueprints, materials,
// particle effects, animation graphs) run every state they hold (current, saved, undo, redo)
// through it, so unsaved edits, the dirty state and the history survive the move.
using DocumentRewrite = std::function<std::optional<std::string>(const std::string& json, const std::filesystem::path& oldFolder,
                                                                 const std::filesystem::path& newFolder)>;

} // namespace Engine
