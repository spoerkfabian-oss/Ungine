#pragma once
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// The learning book (resources/book): the same chapters for the editor's window and for the web page.
// One text file per chapter and language, a small part of Markdown:
//   # Title             first line; @part <name> below it starts a new part of the table of contents
//   ## Heading, text, - bullet, 1. step, > tip, ![what it shows](picture.png)
//   **bold**, `name in the editor`, {key:<command>|<key of the Ungine set>}
//   @show hierarchy > Add >> Cube    button "Show me": opens the window, points at the labels one after the other
//   >> instead of >: in the menu that the label before it opens
//   @do entity_create {"kind":"cube"}   button "Do it for me": commands (docs/automation.md); lines in a row are one button
//   @see <chapter>                   link to another chapter
// In a command "$new" is the id of the entity the command before it made.
// File name: <number>-<id>.md, the same in every language.
namespace Engine::Automation {

struct BookText { // a run of text in one style
    enum class Style : std::uint8_t { Plain, Bold, Name, Key };
    Style       style = Style::Plain;
    std::string text;      // Key: the key of the Ungine set
    std::string command{}; // Key: the editor's command

    bool operator==(const BookText&) const = default;
};

struct BookCommand {
    std::string    name;
    nlohmann::json arguments = nlohmann::json::object();
};

struct BookBlock {
    enum class Kind : std::uint8_t { Heading, Text, Bullet, Step, Tip, Picture, Show, Do, See };
    Kind                     kind   = Kind::Text;
    int                      number = 0; // Step
    std::vector<BookText>    text{};     // Picture: what it shows
    std::string              target{};   // Picture: file, See: chapter
    std::vector<std::string> path{};     // Show: window, then labels; ^ before one in a menu
    std::vector<BookCommand> commands{}; // Do
};

struct BookChapter {
    std::string              id, title, part; // part: empty if it belongs to the one before
    std::vector<BookBlock>   blocks;
    std::vector<std::string> problems; // "line 12: ..."
};

struct Book {
    std::string              language;
    std::vector<BookChapter> chapters;

    [[nodiscard]] const BookChapter* Find(std::string_view id) const;
};

inline constexpr std::array<std::string_view, 2> kBookLanguages{"en", "de"};
[[nodiscard]] std::string_view BookLanguageName(std::string_view language); // "Deutsch"
// The book's own words ("Show me", "Search", ...) in its language; unknown ones as they are.
[[nodiscard]] const char* BookWord(std::string_view language, const char* english);

// "Hierarchy > Add > Cube" of a Show block.
[[nodiscard]] std::string BookPlace(std::string_view language, const std::vector<std::string>& path);

[[nodiscard]] std::filesystem::path BookDirectory(); // <exe dir>/book when installed, else the source tree
[[nodiscard]] BookChapter ParseBookChapter(std::string id, std::string_view text);
[[nodiscard]] Book        LoadBook(const std::filesystem::path& directory, std::string_view language);
[[nodiscard]] std::string PlainText(const std::vector<BookText>& text);
// Contains every word of `search` (any case), in the title or the text.
[[nodiscard]] bool BookMatches(const BookChapter& chapter, std::string_view search);

// Writes the whole book as web pages (index.html, de/, en/, images/): works from a folder and on any web server.
[[nodiscard]] bool WriteBookPages(const std::filesystem::path& book, const std::filesystem::path& output, std::string* error = nullptr);

} // namespace Engine::Automation
