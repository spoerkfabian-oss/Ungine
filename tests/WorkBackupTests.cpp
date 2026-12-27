// Backups of unsaved work: what is written, found after a crash and put back.
#include "Test.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/WorkBackup.h"

#include <format>
#include <fstream>
#include <ostream>

using namespace Engine;
namespace fs = std::filesystem;

namespace {
struct Folder {
    fs::path root;
    explicit Folder(const char* name) : root(fs::absolute(fs::temp_directory_path() / "ungine_tests" / name).lexically_normal())
    {
        fs::remove_all(root);
        fs::create_directories(root / "Content");
    }
    void Put(const fs::path& file, std::string_view text) const
    {
        fs::create_directories((root / file).parent_path());
        CHECK(WriteFileAtomic(root / file, text));
    }
    std::string Text(const fs::path& file) const { return Vfs::ReadText(root / file).value_or("(missing)"); }
    fs::path    Saved() const { return root / "Saved"; }
};

// As if the program that wrote it had ended (process ids do not get this large).
void Crash(const Folder& folder)
{
    for (const auto& entry : fs::directory_iterator(folder.Saved() / "Backup"))
        if (entry.path().filename() != "Replaced") {
            const fs::path from = entry.path();
            fs::rename(from, from.parent_path() / ("4000000000-" + PathToUtf8(from.filename())));
            return;
        }
    CHECK(false);
}
} // namespace

TEST_CASE(WorkBackup_WriteFindRestore)
{
    const Folder folder("backup");
    folder.Put("Content/Main.scene.json", "saved");
    const std::vector<BackupFile> files{{folder.root / "Content/Main.scene.json", "changed", true},
                                        {PathFromUtf8(PathToUtf8(folder.root) + "/Content/Neu ä/Tür.ugraph"), std::string("a\0b\r\n", 5)}};
    {
        WorkBackup backup(folder.root, folder.Saved());
        CHECK(!backup.Find() && !backup.Exists());
        CHECK(backup.Write(files) && backup.Exists() && folder.Text("Content/Main.scene.json") == "saved");
        CHECK(!WorkBackup(folder.root, folder.Saved()).Find()); // its program is still running
    }
    Crash(folder);
    WorkBackup next(folder.root, folder.Saved());
    const auto found = next.Find();
    CHECK(found && found->files.size() == 2 && found->scene == (folder.root / "Content/Main.scene.json").lexically_normal());
    if (!found)
        return;
    CHECK(WorkBackup::Clock::now() - found->time < std::chrono::minutes(2));
    CHECK(next.Write(files)); // the new one's own does not hide or replace it
    CHECK(next.Find() && next.Find()->folder == found->folder);
    CHECK(next.Restore(*found));
    CHECK(folder.Text("Content/Main.scene.json") == "changed" && folder.Text(PathFromUtf8("Content/Neu ä/Tür.ugraph")) == std::string("a\0b\r\n", 5));
    CHECK(!next.Find() && next.Exists());
    // The replaced file is kept.
    int kept = 0;
    for (const auto& entry : fs::recursive_directory_iterator(folder.Saved() / "Backup" / "Replaced"))
        if (entry.is_regular_file()) {
            ++kept;
            CHECK(entry.path().filename() == "Main.scene.json" && Vfs::ReadText(entry.path()) == "saved");
        }
    CHECK(kept == 1);
}

TEST_CASE(WorkBackup_ChangesAndClear)
{
    const Folder folder("backup_changes");
    WorkBackup   backup(folder.root, folder.Saved());
    const auto   count = [&] {
        int number = 0;
        for (const auto& entry : fs::recursive_directory_iterator(folder.Saved() / "Backup"))
            number += entry.is_regular_file() ? 1 : 0;
        return number;
    };
    std::vector<BackupFile> files{{folder.root / "Content/a", "1"}, {folder.root / "Content/b", "2"}};
    CHECK(backup.Write(files) && count() == 3);
    files[0].bytes = "3";
    CHECK(backup.Write(files) && backup.Write(files) && count() == 3); // nothing of the one before stays
    files.push_back({folder.root.parent_path() / "outside", "x"});
    files.push_back({folder.root / "Content/../../outside", "x"});
    CHECK(backup.Write(files) && count() == 3);
    CHECK(backup.Covers(files[0].file) && !backup.Covers(files[2].file) && !backup.Covers(files[3].file));
    for (const auto& entry : fs::directory_iterator(folder.Saved() / "Backup")) // someone deleted it: written again
        fs::remove_all(entry.path());
    CHECK(backup.Write(files) && count() == 3);
    CHECK(backup.Write({}) && !backup.Exists() && count() == 0); // nothing unsaved any more
    CHECK(backup.Write(files) && count() == 3);
    backup.Clear();
    CHECK(count() == 0);
}

TEST_CASE(WorkBackup_DamagedAndForeign)
{
    const Folder folder("backup_damaged");
    const auto   list = [&](const char* name, std::string_view file, std::string_view copy, int time) {
        const fs::path dir = folder.Saved() / "Backup" / name;
        folder.Put(dir.lexically_relative(folder.root) / "0-0", "text");
        CHECK(WriteFileAtomic(dir / "backup.json", std::format(R"({{"version":1,"time":{},"files":[{{"file":"{}","copy":"{}","scene":false,"size":4}}]}})", time, file, copy)));
    };
    WorkBackup backup(folder.root, folder.Saved());
    list("4000000001-a", "../outside.txt", "0-0", 900); // never out of the project
    list("4000000002-a", "/tmp/outside.txt", "0-0", 901);
    list("4000000003-a", "Content/x", "../4000000001-a/0-0", 902);
    list("4000000004-a", "Content/x", "0-1", 903); // a copy is missing
    CHECK(!backup.Find());
    fs::create_directories(folder.Saved() / "Backup" / "4000000005-a");
    std::ofstream(folder.Saved() / "Backup" / "4000000005-a" / "backup.json") << "{\"version\":1,";
    CHECK(!backup.Find());
    list("4000000006-a", "Content/old", "0-0", 100);
    list("4000000007-a", "Content/new", "0-0", 200);
    const auto found = backup.Find();
    CHECK(found && found->files.size() == 1 && found->files[0].filename() == "new"); // the newest
    if (!found)
        return;
    backup.Discard(*found);
    const auto older = backup.Find(); // of another program: asked about next, not thrown away with it
    CHECK(older && older->files[0].filename() == "old" && folder.Text("Content/new") == "(missing)");
    if (!older)
        return;
    // Saved after the copy was made: the project has the newer state.
    folder.Put("Content/old", "newer");
    fs::last_write_time(folder.root / "Content/old", fs::file_time_type::clock::now() + std::chrono::seconds(5));
    CHECK(!backup.Find());
}

TEST_CASE(WorkBackup_CapturedWrites)
{
    const Folder folder("backup_capture");
    folder.Put("a", "disk");
    {
        CapturedFileWrites captured;
        CHECK(WriteFileAtomic(folder.root / "a", "one") && WriteFileAtomic(folder.root / "none" / "b", [](std::ostream& out) { out << "two\n"; }));
        std::string error;
        CHECK(!WriteFileAtomic(folder.root / "c", [](std::ostream&) { throw std::runtime_error("no"); }, &error) && !error.empty());
        {
            CapturedFileWrites inner;
            CHECK(WriteFileAtomic(folder.root / "d", "three") && inner.files.size() == 1);
        }
        CHECK(captured.files.size() == 2 && captured.files[0].second == "one" && captured.files[1].second == "two\n");
    }
    CHECK(folder.Text("a") == "disk" && !fs::exists(folder.root / "none"));
    CHECK(WriteFileAtomic(folder.root / "a", "again") && folder.Text("a") == "again");
}
