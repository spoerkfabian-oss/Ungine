#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace Engine {

// Half of a command: what it does when it is undone or done again. May return false when it could not (a file is in
// the way): then nothing may have changed, and the command stays where it is in the history.
class EditStep {
public:
    EditStep() = default;
    template <class F>
        requires(!std::is_same_v<std::remove_cvref_t<F>, EditStep> && std::is_invocable_v<F&>)
    EditStep(F step) // NOLINT(google-explicit-constructor): commands are written with plain lambdas
    {
        if constexpr (std::is_same_v<std::invoke_result_t<F&>, bool>)
            m_Run = std::move(step);
        else
            m_Run = [run = std::move(step)]() mutable {
                run();
                return true;
            };
    }
    [[nodiscard]] bool operator()() const { return m_Run(); }

private:
    std::function<bool()> m_Run;
};

// One undoable editor operation. Commands reference entities by UUID: handles change when an
// entity is destroyed and re-created by an undo.
struct EditCommand {
    std::string label;
    EditStep    undo;
    EditStep    redo;
    bool        sceneChange = true; // false: not saved with the scene (editor view, project settings)
};

// Linear undo/redo stack. Commands are pushed after they were executed; pushing drops the redo
// branch. Keeps the newest kMaxCommands.
class History {
public:
    static constexpr std::size_t kMaxCommands = 256;

    void Push(EditCommand command);
    // False: nothing to undo / redo, or the command could not (the position stays, a later try is possible).
    bool Undo();
    bool Redo();
    void Clear();

    [[nodiscard]] bool               CanUndo() const { return m_Position > 0; }
    [[nodiscard]] bool               CanRedo() const { return m_Position < m_Commands.size(); }
    [[nodiscard]] const std::string& UndoLabel() const;
    [[nodiscard]] const std::string& RedoLabel() const;

    // Unsaved changes: scene changes between the position and the one at the last MarkSaved (or Clear).
    [[nodiscard]] std::size_t Position() const { return m_Position; } // steps that can be undone
    [[nodiscard]] bool Dirty() const;
    void               MarkSaved() { m_SavedPosition = m_Position; }
    // Changes with every Push / Undo / Redo / Clear (follow-up work such as construction scripts).
    [[nodiscard]] std::uint64_t Revision() const { return m_Revision; }

private:
    bool Run(const EditStep& step, std::size_t positionBefore);

    static constexpr std::size_t kUnreachable = std::numeric_limits<std::size_t>::max();

    std::vector<EditCommand> m_Commands;
    std::size_t              m_Position      = 0; // commands [0, position) are applied
    std::size_t              m_SavedPosition = 0;
    std::uint64_t            m_Revision      = 0;
};

} // namespace Engine
