#pragma once
#include "Automation/Book.h"
#include "Automation/Commands.h"

#include "Engine/Assets/AssetHandle.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

class Editor;

// Help > Learning book: the chapters of resources/book with buttons that open and mark the place in the editor
// ("Show me") or run the step as ordinary undoable commands ("Do it for me").
class BookWindow {
public:
    // settings: the user's folder (book.json: language, chapter); empty: not kept.
    BookWindow(Editor& editor, std::filesystem::path settings);
    ~BookWindow();
    BookWindow(const BookWindow&)            = delete;
    BookWindow& operator=(const BookWindow&) = delete;

    void Open(std::string_view chapter = {});
    void Draw(); // every frame, also while closed

    [[nodiscard]] const Automation::Book& Content(); // in the chosen language
    void                                  SetLanguage(std::string_view language);
    [[nodiscard]] const std::string&      Language() const { return m_Language; }

    bool               Show(const Automation::BookBlock& step);
    bool               Do(const Automation::BookBlock& step); // false: not started; goes on in Draw. `step`: of Content()
    [[nodiscard]] bool Busy() const { return m_Step != nullptr; }
    [[nodiscard]] const std::string& Problem() const { return m_Problem; } // of the last step, "" if it worked
    [[nodiscard]] bool               CanTakeBack() const;
    void                             TakeBack();

private:
    [[nodiscard]] const char* Word(const char* english) const;
    void                      Go(std::string_view chapter);
    void                      Remember() const;
    void                      Update(); // the running step
    void                      ReleasePictures();
    void                      OpenWebPage();
    void                      DrawChapter(const Automation::BookChapter& chapter);
    void                      DrawText(const std::vector<Automation::BookText>& text, float indent = 0.0f);
    void                      DrawPicture(const Automation::BookBlock& block);

    Editor&               m_Editor;
    std::filesystem::path m_File;
    Automation::Book      m_Book;
    std::string           m_Language, m_Chapter, m_Search, m_Problem, m_WebProblem;
    std::string           m_GoTo, m_SetLanguage; // after drawing
    bool                  m_Show = false, m_WasShown = false, m_Focus = false, m_ToTop = false, m_Moved = false;

    const Automation::BookBlock*     m_Step       = nullptr; // running; only compared
    const Automation::BookBlock*     m_StepDone   = nullptr;
    const Automation::BookBlock*     m_StepFailed = nullptr;
    Automation::BookBlock            m_StepBlock;
    std::size_t                      m_Next = 0;                // command
    std::string                      m_New;                     // id of the last entity made
    bool                             m_Files = false;           // files were written: undo does not cover them
    std::size_t                      m_Before = 0, m_After = 0; // undo steps
    std::uint64_t                    m_Revision = 0; // of the history after the step: anything else done since changes it
    std::optional<Automation::Reply> m_Reply;

    std::map<std::string, TextureHandle> m_Pictures; // of this chapter
};

} // namespace Engine
