#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Engine {

// Content browser move / rename (Editor::MoveContent): rewrites the stored paths of a document's
// JSON (as its file format writes it relative to `oldFolder`) so that it reads correctly from
// `newFolder` after the move. nullopt: nothing to change. Document windows (blueprints, materials,
// particle effects, animation graphs) run every state they hold (current, saved, undo, redo)
// through it, so unsaved edits, the dirty state and the history survive the move.
using DocumentRewrite = std::function<std::optional<std::string>(const std::string& json, const std::filesystem::path& oldFolder,
                                                                 const std::filesystem::path& newFolder)>;

// One state of a document window through `rewrite`: written as its file format would from
// `oldFolder` (toJson), read back from `newFolder` (parse). A state the rewrite leaves alone, or
// whose rewritten text does not parse, stays as it is.
template <class Document>
void RewriteDocumentState(Document& state, const DocumentRewrite& rewrite, const std::filesystem::path& oldFolder,
                          const std::filesystem::path& newFolder,
                          std::string (*toJson)(const Document&, const std::filesystem::path&),
                          std::optional<Document> (*parse)(std::string_view, const std::filesystem::path&, std::string*))
{
    if (const auto text = rewrite(toJson(state, oldFolder), oldFolder, newFolder))
        if (auto parsed = parse(*text, newFolder, nullptr))
            state = std::move(*parsed);
}

} // namespace Engine
