#include "Editor/BookWindow.h"

#include "Editor/Editor.h"
#include "Editor/History.h"
#include "Editor/Keys.h"
#include "Editor/UiPointer.h"
#include "Editor/UiTheme.h"
#include "RemoteControl.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

namespace Engine {

namespace fs = std::filesystem;
using Automation::BookBlock;
using Automation::BookText;
using Kind = BookBlock::Kind;

namespace {
void Fill(nlohmann::json& value, const std::string& created) // "$new" in the arguments of a command
{
    if (value.is_structured()) {
        for (nlohmann::json& v : value)
            Fill(v, created);
    } else if (value.is_string() && value.get_ref<const std::string&>() == "$new") {
        value = created;
    }
}
} // namespace

BookWindow::BookWindow(Editor& editor, fs::path settings) : m_Editor(editor), m_File(settings.empty() ? fs::path() : settings / "book.json")
{
    std::string language = UserLanguage();
    if (const auto text = m_File.empty() ? std::nullopt : Vfs::ReadText(m_File))
        if (const auto j = nlohmann::json::parse(*text, nullptr, false); j.is_object()) {
            if (const auto l = j.find("language"); l != j.end() && l->is_string())
                language = l->get<std::string>();
            if (const auto c = j.find("chapter"); c != j.end() && c->is_string())
                m_Chapter = c->get<std::string>();
        }
    m_Language = std::ranges::find(Automation::kBookLanguages, language) != Automation::kBookLanguages.end() ? language : "en";
}

BookWindow::~BookWindow()
{
    Ui::StopPointing();
    ReleasePictures();
}

void BookWindow::Open(std::string_view chapter)
{
    m_Show = m_Focus = true;
    if (!chapter.empty())
        Go(chapter);
}

const Automation::Book& BookWindow::Content()
{
    if (m_Book.language != m_Language)
        m_Book = Automation::LoadBook(Automation::BookDirectory(), m_Language);
    return m_Book;
}

const char* BookWindow::Word(const char* english) const { return Automation::BookWord(m_Language, english); }

void BookWindow::SetLanguage(std::string_view language)
{
    m_Language = language;
    Remember();
}

void BookWindow::Go(std::string_view chapter)
{
    if (m_Chapter == chapter)
        return;
    m_Chapter  = chapter;
    m_ToTop    = true;
    m_StepDone = m_StepFailed = nullptr;
    ReleasePictures();
    Ui::StopPointing();
    Remember();
}

void BookWindow::Remember() const
{
    if (!m_File.empty())
        (void)WriteFileAtomic(m_File, nlohmann::json{{"language", m_Language}, {"chapter", m_Chapter}}.dump(2) + '\n');
}

void BookWindow::ReleasePictures()
{
    for (const auto& [file, handle] : m_Pictures)
        m_Editor.m_Ctx.assets.Release(handle);
    m_Pictures.clear();
}

bool BookWindow::Show(const BookBlock& step)
{
    if (step.path.empty())
        return false;
    std::string window = step.path.front();
    if (window == "menu") {
        window = "##MainMenuBar";
    } else if (window == "toolbar") {
        window = "##toolbar";
    } else if (const auto title = m_Editor.OpenWindow(window)) {
        window = *title;
    }
    std::vector<std::string> labels(step.path.begin() + 1, step.path.end());
    if (step.path.front() == "menu") // everything below the bar is in a menu
        for (std::size_t i = 1; i < labels.size(); ++i)
            labels[i] = '^' + labels[i];
    Ui::PointAt(std::move(window), std::move(labels));
    m_Moved = false;
    return true;
}

bool BookWindow::Do(const BookBlock& step)
{
    if (Busy())
        return false;
    m_StepDone = m_StepFailed = nullptr;
    m_Problem.clear();
    if (!m_Editor.m_Remote) {
        m_StepFailed = &step;
        m_Problem    = Word("Open a project first.");
        return false;
    }
    m_Step      = &step;
    m_StepBlock = step; // a changed language loads the chapters anew
    m_Next      = 0;
    m_New.clear();
    m_Files     = false;
    m_Before    = m_Editor.m_History->Position();
    return true;
}

void BookWindow::Update()
{
    if (!m_Step)
        return;
    try {
        if (m_Reply) {
            if (!m_Reply->poll || m_Reply->poll(m_Reply->result)) {
                if (const auto id = m_Reply->result.find("id"); id != m_Reply->result.end() && id->is_string())
                    m_New = id->get<std::string>();
                m_Reply.reset();
            }
            return;
        }
        if (m_Next < m_StepBlock.commands.size()) {
            const Automation::BookCommand& command = m_StepBlock.commands[m_Next++];
            nlohmann::json                 arguments = command.arguments;
            Fill(arguments, m_New);
            m_Reply = Automation::Run(*m_Editor.m_Remote, command.name, arguments);
            m_Files |= (command.name == "asset_write" || command.name == "blueprint_edit" || command.name == "prefab_create");
            return;
        }
        m_StepDone = std::exchange(m_Step, nullptr);
        m_After    = m_Editor.m_History->Position();
        m_Revision = m_Editor.m_History->Revision();
    } catch (const std::exception& e) {
        m_Reply.reset();
        m_Problem    = e.what();
        m_StepFailed = std::exchange(m_Step, nullptr);
        m_After      = m_Editor.m_History->Position();
        m_Revision   = m_Editor.m_History->Revision();
    }
}

bool BookWindow::CanTakeBack() const
{
    return !m_Step && m_After > m_Before && m_Editor.m_History->Revision() == m_Revision && m_Editor.GetPlayState() == PlayState::Edit && m_Editor.CanUndo();
}

void BookWindow::TakeBack()
{
    if (!CanTakeBack())
        return;
    while (m_Editor.m_History->Position() > m_Before && m_Editor.Undo()) {
    }
    m_StepDone = m_StepFailed = nullptr;
}

void BookWindow::DrawText(const std::vector<BookText>& text, float indent)
{
    const float left  = ImGui::GetCursorPosX() + indent;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float space = ImGui::CalcTextSize(" ").x;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, ImGui::GetStyle().ItemSpacing.y));
    float x     = left;
    bool  first = true, gap = false;
    for (const BookText& run : text) {
        std::string shown = run.text;
        if (run.style == BookText::Style::Key)
            if (const char* key = Keys::LabelOf(run.command); key && *key)
                shown = key;
        const bool bold  = run.style != BookText::Style::Plain;
        const bool whole = run.style == BookText::Style::Key; // a key stays on one line
        if (bold)
            ImGui::PushFont(Ui::BoldFont(), 0.0f);
        for (std::size_t at = 0; at < shown.size();) {
            if (shown[at] == ' ' && !whole) {
                gap = true;
                ++at;
                continue;
            }
            const std::size_t end   = whole ? shown.size() : std::min(shown.find(' ', at), shown.size());
            const char*       word  = shown.data() + at;
            const float       width = ImGui::CalcTextSize(word, shown.data() + end).x;
            if (!first && x + (gap ? space : 0.0f) + width > right) {
                x   = left;
                gap = false;
            } else if (!first) {
                x += gap ? space : 0.0f;
                ImGui::SameLine(0.0f, 0.0f);
            }
            ImGui::SetCursorPosX(x);
            if (run.style == BookText::Style::Name || run.style == BookText::Style::Key) {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x - Ui::Px(2.0f), p.y), ImVec2(p.x + width + Ui::Px(2.0f), p.y + ImGui::GetTextLineHeight()),
                                                          ImGui::GetColorU32(ImGuiCol_FrameBg), Ui::Px(3.0f));
            }
            ImGui::TextUnformatted(word, shown.data() + end);
            x += width;
            first = gap = false;
            at          = end;
        }
        if (bold)
            ImGui::PopFont();
    }
    ImGui::PopStyleVar();
}

void BookWindow::DrawPicture(const BookBlock& block)
{
    auto it = m_Pictures.find(block.target);
    if (it == m_Pictures.end())
        it = m_Pictures.emplace(block.target, m_Editor.m_Ctx.assets.LoadTexture(Automation::BookDirectory() / "images" / PathFromUtf8(block.target), TextureKind::Color)).first;
    if (const Texture* texture = m_Editor.m_Ctx.assets.Get(it->second)) {
        const float width = std::min(ImGui::GetContentRegionAvail().x, static_cast<float>(texture->width) * Ui::Px(1.0f));
        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(m_Editor.TexturePreview(it->second))),
                     ImVec2(width, width * static_cast<float>(texture->height) / static_cast<float>(std::max(texture->width, 1u))));
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    DrawText(block.text);
    ImGui::PopStyleColor();
}

void BookWindow::DrawChapter(const Automation::BookChapter& chapter)
{
    ImGui::PushFont(Ui::BoldFont(), ImGui::GetStyle().FontSizeBase * 1.5f);
    ImGui::TextWrapped("%s", chapter.title.c_str());
    ImGui::PopFont();
    ImGui::Spacing();
    bool buttons = false; // the block before was a button: the next one goes beside it
    for (std::size_t i = 0; i < chapter.blocks.size(); ++i) {
        const BookBlock& b = chapter.blocks[i];
        ImGui::PushID(static_cast<int>(i));
        const bool button = b.kind == Kind::Show || b.kind == Kind::Do;
        if (button && buttons)
            ImGui::SameLine();
        switch (b.kind) {
        case Kind::Heading:
            ImGui::Dummy(Ui::Px(ImVec2(0.0f, 8.0f)));
            ImGui::PushFont(Ui::BoldFont(), ImGui::GetStyle().FontSizeBase * 1.2f);
            ImGui::TextWrapped("%s", Automation::PlainText(b.text).c_str());
            ImGui::PopFont();
            break;
        case Kind::Text: DrawText(b.text); break;
        case Kind::Bullet:
        case Kind::Step: {
            const std::string mark = b.kind == Kind::Step ? std::format("{}.", b.number) : "-";
            const float       x    = ImGui::GetCursorPosX();
            ImGui::TextUnformatted(mark.c_str());
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::SetCursorPosX(x);
            DrawText(b.text, Ui::Px(24.0f));
            break;
        }
        case Kind::Tip: {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
            if (ImGui::BeginChild("tip", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding))
                DrawText(b.text);
            ImGui::EndChild();
            ImGui::PopStyleColor();
            break;
        }
        case Kind::Picture: DrawPicture(b); break;
        case Kind::Show: {
            if (!buttons)
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + Ui::Px(24.0f));
            if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Show, Word("Show me")).c_str()))
                (void)Show(b);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Automation::BookPlace(m_Language, b.path).c_str());
            break;
        }
        case Kind::Do: {
            if (!buttons)
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + Ui::Px(24.0f));
            const bool busy = m_Step == &b;
            ImGui::BeginDisabled(Busy());
            if (ImGui::Button(((busy ? std::string(Word("Working...")) : UNGINE_ICON_TEXT(Ui::Icon::Play, Word("Do it for me"))) + "###do").c_str()))
                (void)Do(b);
            ImGui::EndDisabled();
            if (m_StepDone == &b || m_StepFailed == &b) {
                if (m_StepDone == &b) {
                    ImGui::SameLine();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(UNGINE_ICON_TEXT(Ui::Icon::Ok, Word("Done.")).c_str());
                }
                if (CanTakeBack()) {
                    ImGui::SameLine();
                    if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Reset, Word("Undo")).c_str()))
                        TakeBack();
                }
                if (m_StepDone == &b && m_Files)
                    ImGui::TextWrapped("%s", Word("The new file stays. Delete it under Content if you do not need it."));
                if (m_StepFailed == &b)
                    ImGui::TextWrapped("%s %s", Word("That did not work:"), m_Problem.c_str());
            }
            break;
        }
        case Kind::See:
            if (const Automation::BookChapter* other = m_Book.Find(b.target))
                if (ImGui::Button(std::format("{}: {}", Word("More"), other->title).c_str()))
                    m_GoTo = other->id;
            break;
        }
        buttons = button;
        if (!button)
            ImGui::Spacing();
        ImGui::PopID();
    }
}

void BookWindow::Draw()
{
    Update();
    if (!m_Show) {
        if (std::exchange(m_WasShown, false)) {
            ReleasePictures();
            Ui::StopPointing();
        }
        return;
    }
    m_WasShown = true;
    const Automation::Book& book = Content();
    ImGui::SetNextWindowSize(Ui::WindowSize(760.0f, 680.0f), ImGuiCond_FirstUseEver);
    const ImGuiViewport* main = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(main->WorkPos.x + main->WorkSize.x - Ui::Px(20.0f), main->GetCenter().y), ImGuiCond_FirstUseEver, ImVec2(1.0f, 0.5f));
    if (std::exchange(m_Focus, false))
        ImGui::SetNextWindowFocus();
    if (!ImGui::Begin((std::string(Word("Learning book")) + "###Book").c_str(), &m_Show, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    // It must not cover what it points at: once to the other side.
    if (const auto mark = Ui::PointerMark(); mark && mark->found > 0 && !m_Moved && !ImGui::IsWindowDocked()) {
        const ImVec2 pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
        if (mark->min.x < pos.x + size.x && mark->max.x > pos.x && mark->min.y < pos.y + size.y && mark->max.y > pos.y) {
            const float  edge = Ui::Px(12.0f);
            const ImVec2 low = main->WorkPos, high(low.x + main->WorkSize.x, low.y + main->WorkSize.y);
            const float  left = mark->min.x - edge - low.x, right = high.x - mark->max.x - edge; // room beside it
            const float  above = mark->min.y - edge - low.y, below = high.y - mark->max.y - edge;
            if (std::max(left, right) >= size.x) {
                ImGui::SetWindowPos(ImVec2(right >= left ? mark->max.x + edge : mark->min.x - edge - size.x, pos.y));
            } else { // too wide for a side: above or below, lower if it must
                const float height = std::min(size.y, std::max(above, below));
                ImGui::SetWindowPos(ImVec2(pos.x, below >= above ? mark->max.y + edge : mark->min.y - edge - height));
                ImGui::SetWindowSize(ImVec2(size.x, height));
            }
            m_Moved = true;
        }
    }

    ImGui::SetNextItemWidth(Ui::Px(200.0f));
    ImGui::InputTextWithHint("##search", Word("Search"), &m_Search);
    for (const std::string_view language : Automation::kBookLanguages) {
        ImGui::SameLine();
        if (Ui::RadioButton(std::string(Automation::BookLanguageName(language)).c_str(), m_Language == language) && m_Language != language)
            m_SetLanguage = language;
    }
    ImGui::SameLine();
    if (ImGui::Button(Word("As a web page")))
        OpenWebPage();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Word("Opens the book in your web browser"));
    if (!m_WebProblem.empty())
        ImGui::TextWrapped("%s %s", Word("The page could not be written:"), m_WebProblem.c_str());
    ImGui::Separator();

    if (book.chapters.empty()) {
        ImGui::TextUnformatted(Word("The book was not found."));
        ImGui::End();
        return;
    }
    if (!book.Find(m_Chapter))
        m_Chapter = book.chapters.front().id;

    if (ImGui::BeginChild("chapters", ImVec2(Ui::Px(210.0f), 0.0f))) {
        bool        any = false;
        std::string part;
        for (const Automation::BookChapter& c : book.chapters) {
            if (!c.part.empty())
                part = c.part;
            if (!m_Search.empty() && !Automation::BookMatches(c, m_Search))
                continue;
            if (!part.empty())
                ImGui::SeparatorText(std::exchange(part, {}).c_str());
            any = true;
            if (ImGui::Selectable((c.title + "###" + c.id).c_str(), c.id == m_Chapter))
                m_GoTo = c.id;
            if (ImGui::CalcTextSize(c.title.c_str()).x > ImGui::GetItemRectSize().x && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", c.title.c_str());
        }
        if (!any)
            ImGui::TextDisabled("%s", Word("Nothing found"));
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (std::exchange(m_ToTop, false))
        ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));
    if (ImGui::BeginChild("page", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding)) {
        const Automation::BookChapter* chapter = book.Find(m_Chapter);
        DrawChapter(*chapter);
        const std::size_t index = static_cast<std::size_t>(chapter - book.chapters.data());
        ImGui::Separator();
        if (index > 0) {
            if (ImGui::Button(Word("Back")))
                m_GoTo = book.chapters[index - 1].id;
            ImGui::SameLine();
        }
        if (index + 1 < book.chapters.size() && ImGui::Button(std::format("{}: {}", Word("Next"), book.chapters[index + 1].title).c_str()))
            m_GoTo = book.chapters[index + 1].id;
    }
    ImGui::EndChild();
    ImGui::End();

    if (!m_GoTo.empty())
        Go(std::exchange(m_GoTo, {}));
    if (!m_SetLanguage.empty()) {
        m_StepDone = m_StepFailed = nullptr; // blocks of the other language
        SetLanguage(std::exchange(m_SetLanguage, {}));
    }
}

void BookWindow::OpenWebPage()
{
    std::error_code ec;
    const fs::path  folder = m_File.empty() ? fs::temp_directory_path(ec) / "ungine_book" : m_File.parent_path() / "book";
    m_WebProblem.clear();
    if (Automation::WriteBookPages(Automation::BookDirectory(), folder, &m_WebProblem))
        (void)OpenInFileBrowser(folder / fs::path(m_Language) / PathFromUtf8(m_Chapter + ".html")); // the browser is the program for it
}

} // namespace Engine
