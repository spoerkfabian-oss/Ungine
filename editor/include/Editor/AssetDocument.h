#pragma once
#include "Engine/Script/ScriptRegistry.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <utility>
#include <variant>
#include <vector>

namespace Engine {

// The file a small asset window edits (physics material, sound cue, Blueprint type): the live
// `state`, the saved one and an undo history of whole states. The window changes `state` and calls
// Commit once no widget is active, so a drag is one step. Closed: no file, never dirty.
template <class State, class Equal = std::equal_to<State>>
class AssetDocument {
public:
    static constexpr std::size_t kMaxUndo = 100;

    State state{};

    void Open(const std::filesystem::path& file, State loaded)
    {
        m_File      = file;
        state       = std::move(loaded);
        m_Saved     = state;
        m_Committed = state;
        m_Undo.clear();
        m_Redo.clear();
    }
    void Close() { Open({}, State{}); }
    [[nodiscard]] bool                         IsOpen() const { return !m_File.empty(); }
    [[nodiscard]] const std::filesystem::path& File() const { return m_File; }
    [[nodiscard]] bool                         Dirty() const { return IsOpen() && !Equal{}(state, m_Saved); }
    [[nodiscard]] bool                         CanUndo() const { return !m_Undo.empty() || !Equal{}(state, m_Committed); }
    [[nodiscard]] bool                         CanRedo() const { return !m_Redo.empty() && Equal{}(state, m_Committed); }

    void MarkSaved() { m_Saved = state; }
    void Revert() // to the saved state; an undo step
    {
        state = m_Saved;
        Commit();
    }
    void Commit()
    {
        if (!IsOpen() || Equal{}(state, m_Committed))
            return;
        m_Undo.push_back(std::exchange(m_Committed, state));
        if (m_Undo.size() > kMaxUndo)
            m_Undo.erase(m_Undo.begin());
        m_Redo.clear();
    }
    bool Undo()
    {
        Commit();
        return Step(m_Undo, m_Redo);
    }
    bool Redo()
    {
        Commit(); // a pending edit drops the redo steps
        return Step(m_Redo, m_Undo);
    }

    // Content move / rename: the document edits `file` from now on; `rewrite` maps the stored paths
    // of every held state, so unsaved edits, the dirty state and the history stay.
    void Relocate(const std::filesystem::path& file, const std::function<void(State&)>& rewrite)
    {
        m_File = file;
        for (State* s : {&state, &m_Saved, &m_Committed})
            rewrite(*s);
        std::ranges::for_each(m_Undo, rewrite);
        std::ranges::for_each(m_Redo, rewrite);
    }

private:
    bool Step(std::vector<State>& from, std::vector<State>& to)
    {
        if (from.empty())
            return false;
        to.push_back(std::move(m_Committed));
        m_Committed = std::move(from.back());
        from.pop_back();
        state = m_Committed;
        return true;
    }

    std::filesystem::path m_File;
    State                 m_Saved{}, m_Committed{};
    std::vector<State>    m_Undo, m_Redo;
};

// The Blueprint Types window: an enum, struct or interface.
using BlueprintTypeDef = std::variant<ScriptEnum, ScriptStructDef, ScriptInterface>;
struct BlueprintTypeEqual { // what the file stores (not where it is); struct defaults by content
    [[nodiscard]] bool operator()(const BlueprintTypeDef& a, const BlueprintTypeDef& b) const
    {
        if (a.index() != b.index())
            return false;
        const auto params = [](const ScriptParam& x, const ScriptParam& y) { return x.name == y.name && x.type == y.type; };
        if (const auto* e = std::get_if<ScriptEnum>(&a)) {
            const auto& other = std::get<ScriptEnum>(b);
            return e->name == other.name && e->values == other.values;
        }
        if (const auto* s = std::get_if<ScriptStructDef>(&a)) {
            const auto& other = std::get<ScriptStructDef>(b);
            return s->name == other.name &&
                   std::ranges::equal(s->fields, other.fields, [](const ScriptStructField& x, const ScriptStructField& y) {
                       return x.name == y.name && x.type == y.type && ValuesEqual(x.value, y.value);
                   });
        }
        const auto& i     = std::get<ScriptInterface>(a);
        const auto& other = std::get<ScriptInterface>(b);
        return i.name == other.name &&
               std::ranges::equal(i.functions, other.functions,
                                  [&](const ScriptInterfaceFunction& x, const ScriptInterfaceFunction& y) {
                                      return x.name == y.name && std::ranges::equal(x.inputs, y.inputs, params) &&
                                             std::ranges::equal(x.outputs, y.outputs, params);
                                  });
    }
};

} // namespace Engine
