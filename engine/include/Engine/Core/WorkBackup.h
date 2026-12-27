#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Engine {

// Copies of unsaved work, so that a crash or a power cut does not cost it (the editor's automatic backup).
// They lie in <project>/Saved/Backup: a folder per running program with the unsaved files and `backup.json`,
// which is written last. The files of the project itself are only touched by Restore, which keeps what it
// replaces in Saved/Backup/Replaced.
struct BackupFile {
    std::filesystem::path file; // absolute, inside of the project
    std::string           bytes;
    bool                  scene = false; // the scene that was open
};

class WorkBackup {
public:
    using Clock = std::chrono::system_clock;

    struct Found {
        std::filesystem::path              folder{};
        Clock::time_point                  time{};
        std::vector<std::filesystem::path> files{}; // absolute; as many as `copies`
        std::vector<std::filesystem::path> copies{};
        std::filesystem::path              scene{}; // one of `files`, or empty
    };

    // `project`: its folder; `saved`: the folder for generated files.
    WorkBackup(const std::filesystem::path& project, const std::filesystem::path& saved);

    // Replaces this program's backup. The same content as before: nothing is written. False: see `error`, the
    // previous backup stays. Files outside of the project are left out (Covers).
    bool Write(std::span<const BackupFile> files, std::string* error = nullptr);
    [[nodiscard]] bool Covers(const std::filesystem::path& file) const; // inside of the project
    void Clear();   // everything is saved: this program's backup goes away
    void Refresh(); // call now and then: tells other programs that this one is still there
    [[nodiscard]] bool Exists() const { return m_Written; }

    // The newest complete backup of a program that is not running any more. Files that were saved again after
    // their copy was made are left out: the project has the newer state.
    [[nodiscard]] std::optional<Found> Find() const;
    // Puts the files of a backup into the project and removes the backup. What they replace is kept in
    // Backup/Replaced/<time> (the newest five). False: nothing or only a part was restored, the backup stays.
    bool Restore(const Found& found, std::string* error = nullptr) const;
    // Removes a backup nobody wants. Others that were left behind stay: Find has the next one.
    void Discard(const Found& found) const;

private:
    [[nodiscard]] std::optional<Found> Read(const std::filesystem::path& folder) const;
    [[nodiscard]] bool                 Left(const std::filesystem::path& folder) const; // its program is gone

    std::filesystem::path m_Project, m_Root, m_Folder;
    std::uint64_t         m_Content = 0; // hash of the last backup
    int                   m_Number  = 0;
    bool                  m_Written = false;
};

} // namespace Engine
