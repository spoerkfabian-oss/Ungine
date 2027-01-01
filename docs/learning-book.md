# Learning book (`resources/book`, `automation/Book.h`, `Editor/BookWindow.h`)

A tutorial about all of Ungine for people who have never made a game, in German and English. The same text files are
shown in the editor (*Help > Learning book*, the book in the toolbar) and turned into web pages
(`ungine-cli book <folder>`).

## Chapters

`resources/book/<de|en>/<number>-<id>.md`, pictures in `resources/book/images/`. The number gives the order, the id is
the same in both languages. Installed to `bin/book`; a program from the build tree reads the source folder.

| Line | Meaning |
|---|---|
| `# Title` | First line. `@part <name>` below it starts a new part of the table of contents |
| `## Heading`, text, `- `, `1. `, `> ` | Heading, paragraph, bullet, step, tip |
| `![what it shows](file.png)` | Picture |
| `**bold**`, `` `name` `` | Bold; the name of something in the editor, spelled as there |
| `{key:play\|Ctrl+P}` | Shortcut: the user's own key of that command in the editor, the key of the Ungine set on the web page |
| `@show hierarchy > Add >> Cube` | Button *Show me*: window, then labels. `>>`: in the menu that the label before it opens |
| `@do entity_create {"kind":"cube"}` | Button *Do it for me*: a command of [automation.md](automation.md). Lines in a row are one button; `"$new"` is the id of the entity made by the command before |
| `@see camera` | Link to another chapter |

A web page cannot reach the editor: there *Show me* becomes the path in words, and *Do it for me* is left out.

## Buttons

- **Show me** (`Editor/UiPointer.h`): `Ui::PointAt` opens the window, an orange frame pulses around the first label and moves
  on to the next one when a menu opens. Hidden buttons are scrolled into view. The labels come from Dear ImGui's test hooks
  (`IMGUI_ENABLE_TEST_ENGINE`), which are only active while something is pointed at. Buttons, menu entries, headers and
  checkboxes have labels; the names of property rows are plain text and cannot be pointed at.
- **Do it for me** runs the commands in the open editor. *Take it back* undoes the scene steps as long as nothing else was
  changed since. Files that a step wrote stay; the window says so.
- The window remembers language and chapter (`book.json` in the configuration folder). Its first language is the computer's.

## Changing it

- Always write both languages. `Book_BothLanguagesTellTheSame` compares the chapters, buttons, keys and pictures.
- `Editor_LearningBook` and `Editor_LearningBook2` press every *Show me* and *Do it for me* in a small window, so a renamed
  menu entry fails there.
- A new feature belongs into the chapter of its topic, in words a beginner knows.
- Pictures are screenshots of the real editor after the chapter's own steps.
