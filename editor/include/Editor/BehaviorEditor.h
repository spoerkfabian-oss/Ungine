#pragma once
#include "Editor/AssetDocument.h"
#include "Engine/Ai/AiSystem.h"
#include "Engine/Ai/BehaviorTree.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

class Scene;

// Where the box view draws a box: left to right by depth, first (most important) at the top.
struct BehaviorBox {
    std::uint32_t id = 0, parent = 0; // parent 0: the root
    glm::vec2     position{0.0f};     // top left corner, at zoom 1
};
inline constexpr glm::vec2 kBehaviorBoxSize{184.0f, 46.0f};
[[nodiscard]] std::vector<BehaviorBox> LayoutBehaviorTree(const BehaviorTree& tree);

// The behavior window (.ubt): the same tree as an indented list and as connected boxes, the settings
// of the selected box, the values, problems, and - while playing - what the selected AI does right
// now. The layout is automatic; dragging a box moves it in the tree. Edits are undoable and, while
// playing, run at once (unsaved, via AiSystem::Provide); Save writes the file. Main thread.
class BehaviorEditor {
public:
    struct Context {
        Scene*    scene = nullptr;
        AiSystem* ai    = nullptr;
    };
    explicit BehaviorEditor(const Context& context) : m_Ctx(context) {}
    ~BehaviorEditor() { Close(); }

    BehaviorEditor(const BehaviorEditor&)            = delete;
    BehaviorEditor& operator=(const BehaviorEditor&) = delete;

    // False with `error` (a file that cannot be read): the window keeps what it shows.
    bool Open(const std::filesystem::path& file, std::string* error = nullptr);
    void Close();
    [[nodiscard]] bool                         IsOpen() const { return m_Document.IsOpen(); }
    [[nodiscard]] const std::filesystem::path& File() const { return m_Document.File(); }
    [[nodiscard]] bool                         Dirty() const { return m_Document.Dirty(); }
    [[nodiscard]] bool                         Focused() const { return m_Focused; }
    void Relocate(const std::filesystem::path& file); // the file was moved / renamed
    bool Save(std::string* error = nullptr);
    bool Write(std::string* error = nullptr) const; // the file only: the edits still count as unsaved (backups)
    void Revert();

    // `watched`: the selected entity (shown live when it runs this tree, else the first one that does).
    void Draw(Entity watched);

    // Automation (tests).
    enum class Drop : std::uint8_t { Before, Into, After };
    [[nodiscard]] BehaviorTree& Tree() { return m_Document.state; }
    void Commit();
    bool Undo();
    bool Redo();
    void Select(std::uint32_t node) { m_Selected = node; }
    [[nodiscard]] std::uint32_t Selected() const { return m_Selected; }
    // A new box inside the selected one, or after it when that takes no (more) children; selected afterwards.
    std::uint32_t AddBox(BehaviorNodeType type);
    std::uint32_t Duplicate(std::uint32_t node);
    bool          Remove(std::uint32_t node);
    bool          MoveBox(std::uint32_t node, std::uint32_t target, Drop where);
    // Renames a value and every box that uses it. False: empty or taken.
    bool RenameValue(std::size_t index, const std::string& name);
    void ShowViews(bool list, bool boxes) { m_ShowList = list || !boxes, m_ShowBoxes = boxes; }
    // The middle of a box in the box view (screen), as last drawn.
    [[nodiscard]] std::optional<glm::vec2> BoxOnScreen(std::uint32_t node) const;
    void ShowAllBoxes() { m_Frame = Frame::All; }
    [[nodiscard]] Entity Watched() const { return m_Watched; } // the AI whose state is shown

private:
    void                DrawToolbar();
    void                DrawList();
    void                DrawListRow(const BehaviorNode& node, bool parentEnabled);
    void                DrawBoxes();
    void                DrawDetails();
    void                DrawValues();
    void                DrawLive();
    void                DrawNodeMenu(const BehaviorNode& node);
    bool                DrawTypeMenu(std::uint32_t wrap); // wrap 0: every type; true: one was picked
    [[nodiscard]] bool  CanDrop(std::uint32_t node, std::uint32_t target, Drop where) const;
    [[nodiscard]] Drop  DropAt(const BehaviorNode& target, float part) const; // part: 0 top .. 1 bottom
    [[nodiscard]] BehaviorStatus StatusOf(std::uint32_t node) const;
    [[nodiscard]] const std::string* ProblemOf(std::uint32_t node) const;
    void                FindWatched(Entity selected);
    void                Provide();

    Context                         m_Ctx;
    AssetDocument<BehaviorTree>     m_Document;
    BehaviorTree                    m_Provided; // what the AiSystem runs
    bool                            m_IsProvided = false;
    bool                            m_Focused    = false;
    std::string                     m_Status;
    std::uint32_t                   m_Selected = 1;
    std::uint32_t                   m_Reveal   = 0; // scroll the list to it
    std::string                     m_Search;
    std::vector<std::function<void()>> m_Pending; // edits of this frame, after everything is drawn
    std::vector<BehaviorProblem>    m_Problems;
    BehaviorTree                    m_Checked; // the tree m_Problems belong to
    bool                            m_ShowList = true, m_ShowBoxes = true;

    Entity                                            m_Watched = NullEntity;
    std::optional<AiInfo>                             m_Info;
    std::unordered_map<std::uint32_t, BehaviorStatus> m_States;

    glm::vec2     m_Pan{0.0f};
    float         m_Zoom     = 1.0f;
    enum class Frame : std::uint8_t { No, Readable, All } m_Frame = Frame::Readable; // fit the boxes into the view
    std::uint32_t m_Dragging = 0;
    std::unordered_map<std::uint32_t, glm::vec2> m_OnScreen;
};

} // namespace Engine
