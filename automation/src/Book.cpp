#include "Automation/Book.h"

#include "Automation/Commands.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

namespace Engine::Automation {

namespace fs = std::filesystem;

namespace {
using Kind  = BookBlock::Kind;
using Style = BookText::Style;

std::string_view Trim(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1);
    return text;
}

// ASCII and the German capitals; enough to search the book's two languages.
std::string Lower(std::string_view text)
{
    std::string out(text);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const auto c = static_cast<unsigned char>(out[i]);
        if (c < 128)
            out[i] = static_cast<char>(std::tolower(c));
        else if (c == 0xC3 && i + 1 < out.size()) // U+00C0..U+00DE -> U+00E0..U+00FE
            if (const auto next = static_cast<unsigned char>(out[++i]); next >= 0x80 && next <= 0x9E && next != 0x97)
                out[i] = static_cast<char>(next + 0x20);
    }
    return out;
}

std::vector<BookText> ParseText(std::string_view text, std::string& problem)
{
    std::vector<BookText> out;
    const auto            plain = [&](std::string_view part) {
        if (part.empty())
            return;
        if (!out.empty() && out.back().style == Style::Plain)
            out.back().text += part;
        else
            out.push_back({Style::Plain, std::string(part)});
    };
    while (!text.empty()) {
        const std::size_t at = std::min({text.find("**"), text.find('`'), text.find("{key:"), text.size()});
        plain(text.substr(0, at));
        text.remove_prefix(at);
        if (text.empty())
            break;
        const std::string_view open = text.starts_with("**") ? "**" : text.starts_with('`') ? "`" : "{key:";
        const std::string_view close = open == "{key:" ? "}" : open;
        const std::size_t      end   = text.find(close, open.size());
        if (end == std::string_view::npos) {
            problem = std::format("'{}' is not closed", open);
            plain(text);
            break;
        }
        const std::string inside(text.substr(open.size(), end - open.size()));
        text.remove_prefix(end + close.size());
        if (open == "{key:") {
            const std::size_t bar = inside.find('|');
            if (bar == std::string::npos)
                problem = "a key is written {key:command|key}";
            out.push_back({Style::Key, bar == std::string::npos ? inside : inside.substr(bar + 1), inside.substr(0, bar)});
        } else {
            out.push_back({open == "**" ? Style::Bold : Style::Name, inside});
        }
    }
    return out;
}

std::string Escaped(std::string_view text)
{
    std::string out;
    for (const char c : text)
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    return out;
}

std::string Html(const std::vector<BookText>& text)
{
    std::string out;
    for (const BookText& t : text) {
        const char* tag = t.style == Style::Bold ? "strong" : t.style == Style::Name ? "b class=\"name\"" : t.style == Style::Key ? "kbd" : nullptr;
        const char* end = t.style == Style::Bold ? "strong" : t.style == Style::Name ? "b" : "kbd";
        out += tag ? std::format("<{}>{}</{}>", tag, Escaped(t.text), end) : Escaped(t.text);
    }
    return out;
}

constexpr std::string_view kStyle = R"css(:root{--ground:#fff;--text:#1c1c1e;--dim:#5c5f66;--panel:#f3f4f6;--line:#d9dce1;--accent:#0060c8}
@media(prefers-color-scheme:dark){:root{--ground:#17181a;--text:#e8e8ea;--dim:#a0a4ab;--panel:#222427;--line:#383b40;--accent:#5aa9ff}}
*{box-sizing:border-box}
body{margin:0;background:var(--ground);color:var(--text);font:17px/1.6 system-ui,"Segoe UI",Roboto,sans-serif;display:flex;min-height:100vh}
a{color:var(--accent)}
nav{width:290px;flex:none;background:var(--panel);border-right:1px solid var(--line);padding:20px;height:100vh;position:sticky;top:0;overflow:auto;font-size:15px}
nav h2{font-size:13px;color:var(--dim);margin:18px 0 4px}
nav a{display:block;padding:4px 8px;border-radius:6px;text-decoration:none;color:var(--text)}
nav a.here{background:var(--accent);color:var(--ground)}
nav .languages a{display:inline-block;color:var(--accent)}
main{flex:1;min-width:0;max-width:820px;padding:32px 40px 80px;margin:0 auto}
h1{line-height:1.2;text-wrap:balance}
h2{margin-top:2em}
img{max-width:100%;height:auto;border-radius:8px;border:1px solid var(--line)}
figcaption{color:var(--dim);font-size:14px}
figure{margin:1.4em 0}
kbd{background:var(--panel);border:1px solid var(--line);border-bottom-width:2px;border-radius:5px;padding:1px 6px;font-size:.85em;white-space:nowrap}
.tip{background:var(--panel);border-radius:8px;padding:12px 16px}
.where{color:var(--dim);font-size:15px}
.next{display:flex;flex-wrap:wrap;gap:16px;justify-content:space-between;margin-top:3em;border-top:1px solid var(--line);padding-top:16px}
@media(max-width:800px){body{display:block}nav{width:auto;height:auto;position:static;border:0}main{padding:20px}}
)css";

std::string Page(const Book& book, std::size_t index)
{
    const BookChapter& chapter = book.chapters[index];
    const auto         word    = [&](const char* english) { return Escaped(BookWord(book.language, english)); };
    std::string        out     = std::format("<!DOCTYPE html>\n<html lang=\"{}\">\n<head>\n<meta charset=\"utf-8\">\n<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
                                                        "<title>{} - Ungine</title>\n<link rel=\"stylesheet\" href=\"../style.css\">\n</head>\n<body>\n<nav>\n<strong>{}</strong>\n<div class=\"languages\">",
                                             book.language, Escaped(chapter.title), word("Learning book"));
    for (const std::string_view language : kBookLanguages)
        if (language != book.language)
            out += std::format("<a href=\"../{0}/{1}.html\" lang=\"{0}\">{2}</a>", language, chapter.id, BookLanguageName(language));
    out += "</div>\n";
    for (const BookChapter& c : book.chapters) {
        if (!c.part.empty())
            out += std::format("<h2>{}</h2>\n", Escaped(c.part));
        out += std::format("<a href=\"{}.html\"{}>{}</a>\n", c.id, &c == &chapter ? " class=\"here\" aria-current=\"page\"" : "", Escaped(c.title));
    }
    out += std::format("</nav>\n<main>\n<h1>{}</h1>\n", Escaped(chapter.title));
    const char* list = nullptr; // the open one
    for (std::size_t i = 0; i < chapter.blocks.size(); ++i) {
        const BookBlock& b     = chapter.blocks[i];
        const char*      needs = b.kind == Kind::Bullet ? "ul" : b.kind == Kind::Step ? "ol" : nullptr;
        // What belongs to a step (its picture, where it is) stays in the list.
        const bool inside = list && (b.kind == Kind::Show || b.kind == Kind::Do || b.kind == Kind::Picture);
        if (list && !inside && (!needs || std::string_view(needs) != list || (b.kind == Kind::Step && b.number == 1))) {
            out += std::format("</{}>\n", list);
            list = nullptr;
        }
        if (needs && !list) {
            out += std::format("<{}>\n", needs);
            list = needs;
        }
        switch (b.kind) {
        case Kind::Heading: out += std::format("<h2>{}</h2>\n", Html(b.text)); break;
        case Kind::Text: out += std::format("<p>{}</p>\n", Html(b.text)); break;
        case Kind::Bullet: out += std::format("<li>{}</li>\n", Html(b.text)); break;
        case Kind::Step: out += std::format("<li value=\"{}\">{}</li>\n", b.number, Html(b.text)); break;
        case Kind::Tip: out += std::format("<p class=\"tip\">{}</p>\n", Html(b.text)); break;
        case Kind::Picture:
            out += std::format("{0}<figure><img src=\"../images/{1}\" alt=\"{2}\" loading=\"lazy\"><figcaption>{2}</figcaption></figure>{3}\n", inside ? "<li style=\"list-style:none\">" : "",
                               Escaped(b.target), Escaped(PlainText(b.text)), inside ? "</li>" : "");
            break;
        case Kind::Show: {
            const std::string path = Escaped(BookPlace(book.language, b.path));
            out += std::format("{}{}: <b>{}</b>{}\n", inside ? "<li class=\"where\" style=\"list-style:none\">" : "<p class=\"where\">", word("Where"), path, inside ? "</li>" : "</p>");
            break;
        }
        case Kind::Do: break; // only the editor can
        case Kind::See:
            if (const BookChapter* other = book.Find(b.target))
                out += std::format("<p>{}: <a href=\"{}.html\">{}</a></p>\n", word("More"), other->id, Escaped(other->title));
            break;
        }
    }
    if (list)
        out += std::format("</{}>\n", list);
    out += "<div class=\"next\">";
    if (index > 0)
        out += std::format("<a href=\"{}.html\">&larr; {}</a>", book.chapters[index - 1].id, Escaped(book.chapters[index - 1].title));
    if (index + 1 < book.chapters.size())
        out += std::format("<a href=\"{}.html\">{} &rarr;</a>", book.chapters[index + 1].id, Escaped(book.chapters[index + 1].title));
    out += "</div>\n</main>\n</body>\n</html>\n";
    return out;
}
} // namespace

const BookChapter* Book::Find(std::string_view id) const
{
    const auto it = std::ranges::find(chapters, id, &BookChapter::id);
    return it != chapters.end() ? &*it : nullptr;
}

std::string_view BookLanguageName(std::string_view language) { return language == "de" ? "Deutsch" : "English"; }

const char* BookWord(std::string_view language, const char* english)
{
    static constexpr std::pair<const char*, const char*> kGerman[] = {
        {"Learning book", "Lernbuch"},
        {"Show me", "Zeig mir"},
        {"Do it for me", "Mach es vor"},
        {"Undo", "Rückgängig"},
        {"Done.", "Fertig."},
        {"Working...", "Einen Moment ..."},
        {"That did not work:", "Das hat nicht geklappt:"},
        {"Search", "Suchen"},
        {"Nothing found", "Nichts gefunden"},
        {"Where", "Wo"},
        {"More", "Mehr dazu"},
        {"Next", "Weiter"},
        {"Back", "Zurück"},
        {"As a web page", "Als Webseite"},
        {"Opens the book in your web browser", "Öffnet das Buch im Webbrowser"},
        {"The new file stays. Delete it under Content if you do not need it.", "Die neue Datei bleibt. Lösch sie unter Content, wenn du sie nicht brauchst."},
        {"Open a project first.", "Öffne zuerst ein Projekt."},
        {"The book was not found.", "Das Buch wurde nicht gefunden."},
        {"The page could not be written:", "Die Seite konnte nicht geschrieben werden:"},
        {"menu", "Menü"},
        {"toolbar", "Werkzeugleiste"},
        {"viewport", "Viewport"},
    };
    if (language == "de")
        for (const auto& [en, de] : kGerman)
            if (std::string_view(en) == english)
                return de;
    return english;
}

std::string BookPlace(std::string_view language, const std::vector<std::string>& path)
{
    std::string out;
    for (const std::string& part : path)
        if (out.empty()) { // the window: "project-settings"
            out = BookWord(language, part.c_str());
            std::ranges::replace(out, '-', ' ');
            if (!out.empty())
                out.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(out.front())));
        } else {
            out += " > " + part.substr(part.starts_with('^') ? 1 : 0);
        }
    return out;
}

fs::path BookDirectory()
{
    std::error_code ec;
    const fs::path  installed = ExecutableDirectory() / "book";
    return fs::is_directory(installed, ec) ? installed : fs::path(UNGINE_BOOK_DIR);
}

std::string PlainText(const std::vector<BookText>& text)
{
    std::string out;
    for (const BookText& t : text)
        out += t.text;
    return out;
}

BookChapter ParseBookChapter(std::string id, std::string_view text)
{
    BookChapter chapter{.id = std::move(id), .title = {}, .part = {}, .blocks = {}, .problems = {}};
    int         line = 0;
    bool        open = false; // the last block goes on in the next line
    std::string pending;      // its text
    const auto  problem = [&](std::string_view what) { chapter.problems.push_back(std::format("line {}: {}", line, what)); };
    const auto  finish  = [&] {
        if (open) {
            std::string bad;
            chapter.blocks.back().text = ParseText(pending, bad);
            if (!bad.empty())
                problem(bad);
        }
        open = false;
    };
    const auto begin = [&](Kind kind, std::string_view first, int number = 0) {
        finish();
        chapter.blocks.push_back({.kind = kind, .number = number});
        pending = first;
        open    = true;
    };
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        const auto        row = Trim(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
        ++line;
        const std::size_t digits = std::min(row.find_first_not_of("0123456789"), row.size());
        if (row.empty()) {
            finish();
        } else if (row.starts_with("# ")) {
            finish();
            if (!chapter.title.empty())
                problem("a second title");
            chapter.title = Trim(row.substr(2));
        } else if (row.starts_with("## ")) {
            begin(Kind::Heading, Trim(row.substr(3)));
            finish();
        } else if (row.starts_with("- ")) {
            begin(Kind::Bullet, Trim(row.substr(2)));
        } else if (row.starts_with("> ")) {
            begin(Kind::Tip, Trim(row.substr(2)));
        } else if (digits > 0 && digits < 3 && row.substr(digits).starts_with(". ")) {
            begin(Kind::Step, Trim(row.substr(digits + 2)), std::stoi(std::string(row.substr(0, digits))));
        } else if (row.starts_with("![")) {
            const std::size_t middle = row.find("](");
            if (middle == std::string_view::npos || !row.ends_with(')')) {
                problem("a picture is written ![what it shows](file.png)");
                continue;
            }
            begin(Kind::Picture, row.substr(2, middle - 2));
            finish();
            chapter.blocks.back().target = row.substr(middle + 2, row.size() - middle - 3);
        } else if (row.starts_with('@')) {
            const bool        joins = !open && !chapter.blocks.empty() && chapter.blocks.back().kind == Kind::Do;
            const std::size_t space = std::min(row.find(' '), row.size());
            const auto        word = row.substr(1, space - 1), rest = Trim(row.substr(space));
            finish();
            if (rest.empty()) {
                problem(std::format("@{} needs more", word));
            } else if (word == "part") {
                chapter.part = rest;
            } else if (word == "see") {
                chapter.blocks.push_back({.kind = Kind::See, .target = std::string(rest)});
            } else if (word == "show") {
                BookBlock show{.kind = Kind::Show};
                bool      inMenu = false;
                for (std::string_view path = rest; !path.empty();) {
                    const std::size_t next  = std::min(path.find(" > "), path.size());
                    const std::size_t menu  = std::min(path.find(" >> "), path.size());
                    const bool        first = show.path.empty();
                    show.path.push_back((!first && inMenu ? "^" : "") + std::string(Trim(path.substr(0, std::min(next, menu)))));
                    inMenu = menu < next;
                    path.remove_prefix(std::min(std::min(next + 3, menu + 4), path.size()));
                }
                chapter.blocks.push_back(std::move(show));
            } else if (word == "do") {
                const std::size_t after = std::min(rest.find(' '), rest.size());
                BookCommand       command{.name = std::string(rest.substr(0, after))};
                if (const auto arguments = Trim(rest.substr(after)); !arguments.empty())
                    command.arguments = nlohmann::json::parse(arguments, nullptr, false);
                if (!command.arguments.is_object()) {
                    problem("the arguments of a command are a JSON object");
                    continue;
                }
                if (!joins)
                    chapter.blocks.push_back({.kind = Kind::Do});
                chapter.blocks.back().commands.push_back(std::move(command));
            } else {
                problem(std::format("unknown: @{}", word));
            }
        } else if (open) {
            pending += ' ';
            pending += row;
        } else {
            begin(Kind::Text, row);
        }
    }
    finish();
    if (chapter.title.empty())
        problem("no title");
    return chapter;
}

Book LoadBook(const fs::path& directory, std::string_view language)
{
    Book                  book{.language = std::string(language), .chapters = {}};
    std::vector<fs::path> files;
    std::error_code       ec;
    for (fs::directory_iterator it(directory / fs::path(language), ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".md")
            files.push_back(it->path());
    std::ranges::sort(files);
    for (const fs::path& file : files) {
        std::string name = PathToUtf8(file.stem());
        name.erase(0, std::min(name.find_first_not_of("0123456789-"), name.size()));
        if (const std::optional<std::string> text = Vfs::ReadText(file))
            book.chapters.push_back(ParseBookChapter(std::move(name), *text));
    }
    return book;
}

bool BookMatches(const BookChapter& chapter, std::string_view search)
{
    std::string all = chapter.title;
    for (const BookBlock& b : chapter.blocks) {
        all += ' ' + PlainText(b.text);
        for (const std::string& part : b.path)
            all += ' ' + part;
    }
    all = Lower(all);
    const std::string words = Lower(search);
    for (std::string_view rest = Trim(words); !rest.empty(); rest = Trim(rest)) {
        const std::size_t end = std::min(rest.find(' '), rest.size());
        if (all.find(rest.substr(0, end)) == std::string::npos)
            return false;
        rest.remove_prefix(end);
    }
    return true;
}

bool WriteBookPages(const fs::path& directory, const fs::path& output, std::string* error)
{
    std::error_code ec;
    const auto      fail = [&](std::string why) {
        if (error)
            *error = std::move(why);
        return false;
    };
    std::string first;
    for (const std::string_view language : kBookLanguages) {
        const Book book = LoadBook(directory, language);
        if (book.chapters.empty())
            return fail(std::format("no chapters in '{}'", PathToUtf8(directory / fs::path(language))));
        first = book.chapters.front().id;
        fs::create_directories(output / fs::path(language), ec);
        for (std::size_t i = 0; i < book.chapters.size(); ++i)
            if (std::string why; !WriteFileAtomic(output / fs::path(language) / PathFromUtf8(book.chapters[i].id + ".html"), Page(book, i), &why))
                return fail(why);
    }
    fs::create_directories(output / "images", ec);
    for (fs::directory_iterator it(directory / "images", ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".png") {
            std::error_code copied;
            fs::copy_file(it->path(), output / "images" / it->path().filename(), fs::copy_options::overwrite_existing, copied);
            if (copied)
                return fail(copied.message());
        }
    std::string why;
    // The browser's language chooses; both are named for browsers without scripts.
    const std::string index = std::format("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n<title>Ungine</title>\n<link rel=\"stylesheet\" href=\"style.css\">\n"
                                          "<script>location.replace((navigator.language || \"\").startsWith(\"de\") ? \"de/{0}.html\" : \"en/{0}.html\")</script>\n</head>\n"
                                          "<body><main><h1>Ungine</h1><p><a href=\"en/{0}.html\">English</a></p><p><a href=\"de/{0}.html\" lang=\"de\">Deutsch</a></p></main></body>\n</html>\n",
                                          first);
    if (!WriteFileAtomic(output / "style.css", std::string(kStyle), &why) || !WriteFileAtomic(output / "index.html", index, &why))
        return fail(why);
    return true;
}

} // namespace Engine::Automation
