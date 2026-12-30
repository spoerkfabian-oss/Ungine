#include "Engine/Core/WorkBackup.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <string_view>

namespace Engine {

namespace fs = std::filesystem;
using json   = nlohmann::json;

namespace {
constexpr const char*          kList       = "backup.json";
constexpr const char*          kReplaced   = "Replaced";
constexpr std::size_t          kKeptOnes   = 5;
constexpr std::chrono::minutes kSilence{3}; // longer without a Refresh: the process id belongs to another program by now

fs::path Normal(const fs::path& path)
{
    std::error_code ec;
    fs::path        absolute = fs::absolute(path, ec).lexically_normal();
    return absolute.has_filename() ? absolute : absolute.parent_path(); // without the slash at the end
}

// Relative to the project; empty when it lies outside.
fs::path Inside(const fs::path& file, const fs::path& project)
{
    fs::path relative = Normal(file).lexically_relative(project);
    if (relative.empty() || relative.is_absolute() || relative == "." || *relative.begin() == "..")
        return {};
    return relative;
}

std::uint64_t Hash(std::string_view text, std::uint64_t hash) { return Fnv1a64(std::as_bytes(std::span(text.data(), text.size())), hash); }

std::vector<fs::path> FoldersIn(const fs::path& root)
{
    std::vector<fs::path> folders;
    std::error_code       ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        if (std::error_code type; it->is_directory(type) && it->path().filename() != kReplaced)
            folders.push_back(it->path());
    return folders;
}

bool Fail(std::string* error, std::string text)
{
    if (error)
        *error = std::move(text);
    return false;
}
} // namespace

WorkBackup::WorkBackup(const fs::path& project, const fs::path& saved)
    : m_Project(Normal(project)), m_Root(Normal(saved) / "Backup"), m_Folder(m_Root / std::format("{}-{}", CurrentProcessId(), RandomToken().substr(0, 8)))
{
}

bool WorkBackup::Covers(const fs::path& file) const { return !Inside(file, m_Project).empty(); }

bool WorkBackup::Write(std::span<const BackupFile> files, std::string* error)
{
    std::uint64_t content = 0xcbf29ce484222325ull;
    json          list    = json::array();
    std::vector<const BackupFile*> kept;
    for (const BackupFile& f : files) {
        const fs::path relative = Inside(f.file, m_Project);
        if (relative.empty()) {
            ENGINE_WARN("Backup: '{}' lies outside of the project and is left out", PathToUtf8(f.file));
            continue;
        }
        const std::u8string    utf8 = relative.generic_u8string();
        const std::string      name(utf8.begin(), utf8.end());
        content                = Hash(f.scene ? "scene" : "file", Hash(f.bytes, Hash(name, content)));
        // A number of its own per backup: the list that still counts never points to new content.
        list.push_back({{"file", name}, {"copy", std::format("{}-{}", m_Number, kept.size())}, {"scene", f.scene}, {"size", f.bytes.size()}});
        kept.push_back(&f);
    }
    if (kept.empty()) {
        Clear();
        return true;
    }
    std::error_code ec;
    if (m_Written && content == m_Content && fs::exists(m_Folder / kList, ec)) {
        Refresh();
        return true;
    }
    fs::create_directories(m_Folder, ec);
    if (ec)
        return Fail(error, "cannot create '" + PathToUtf8(m_Folder) + "': " + ec.message());
    std::string why;
    for (std::size_t i = 0; i < kept.size(); ++i)
        if (!WriteFileAtomic(m_Folder / list[i]["copy"].get<std::string>(), std::string_view(kept[i]->bytes), &why))
            return Fail(error, std::move(why));
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
    const json root{{"version", 1}, {"process", CurrentProcessId()}, {"time", now}, {"files", list}};
    if (!WriteFileAtomic(m_Folder / kList, root.dump(2) + '\n', &why))
        return Fail(error, std::move(why));
    // The copies of the backup before this one.
    const std::string current = std::format("{}-", m_Number);
    for (fs::directory_iterator it(m_Folder, ec), end; !ec && it != end;) {
        const std::string name = PathToUtf8(it->path().filename());
        const fs::path    path = it->path();
        it.increment(ec);
        if (std::error_code ignored; name != kList && !name.starts_with(current))
            fs::remove(path, ignored);
    }
    ++m_Number;
    m_Content = content;
    m_Written = true;
    return true;
}

void WorkBackup::Clear()
{
    if (!m_Written)
        return;
    std::error_code ec;
    fs::remove(m_Folder / kList, ec); // first: without it the rest is not a backup
    fs::remove_all(m_Folder, ec);
    m_Written = false;
}

void WorkBackup::Refresh()
{
    std::error_code ec;
    if (m_Written)
        fs::last_write_time(m_Folder / kList, fs::file_time_type::clock::now(), ec);
}

std::optional<WorkBackup::Found> WorkBackup::Read(const fs::path& folder) const
{
    try {
        const std::optional<std::string> text = Vfs::ReadText(folder / kList);
        if (!text)
            return std::nullopt;
        const json root = json::parse(*text);
        Found      found{.folder = folder, .time = Clock::time_point(std::chrono::seconds(std::clamp<std::int64_t>(root.at("time").get<std::int64_t>(), 0, 1ll << 33)))};
        for (const json& f : root.at("files")) {
            const fs::path relative = PathFromUtf8(f.at("file").get<std::string>()), copy = PathFromUtf8(f.at("copy").get<std::string>());
            // Only into this project and only from this folder, whatever the file says.
            if (relative.is_absolute() || relative.has_root_name() || Inside(m_Project / relative, m_Project).empty() || copy.has_parent_path() || copy.has_root_name())
                return std::nullopt;
            std::error_code ec;
            if (fs::file_size(folder / copy, ec) != f.at("size").get<std::uint64_t>() || ec)
                return std::nullopt; // damaged
            const fs::file_time_type made = fs::last_write_time(folder / copy, ec);
            if (const fs::file_time_type saved = fs::last_write_time(m_Project / relative, ec); !ec && saved > made)
                continue;
            found.files.push_back((m_Project / relative).lexically_normal());
            found.copies.push_back(folder / copy);
            if (f.value("scene", false))
                found.scene = found.files.back();
        }
        return found.files.empty() ? std::nullopt : std::optional(std::move(found));
    } catch (const std::exception& e) {
        ENGINE_WARN("Backup '{}' cannot be read: {}", PathToUtf8(folder), e.what());
        return std::nullopt;
    }
}

bool WorkBackup::Left(const fs::path& folder) const
{
    if (folder == m_Folder)
        return false;
    std::error_code ec;
    const auto      time = fs::last_write_time(folder / kList, ec);
    if (ec || fs::file_time_type::clock::now() - time > kSilence)
        return true;
    std::uint64_t process = 0;
    for (const char c : PathToUtf8(folder.filename())) {
        if (c < '0' || c > '9')
            break;
        process = process * 10 + static_cast<std::uint64_t>(c - '0');
    }
    return process == 0 || !ProcessRunning(process);
}

std::optional<WorkBackup::Found> WorkBackup::Find() const
{
    std::optional<Found> newest;
    for (const fs::path& folder : FoldersIn(m_Root))
        if (Left(folder))
            if (auto found = Read(folder); found && (!newest || found->time > newest->time))
                newest = std::move(found);
    return newest;
}

bool WorkBackup::Restore(const Found& found, std::string* error) const
{
    // Everything is read before anything is replaced.
    std::vector<std::string> contents;
    for (const fs::path& copy : found.copies) {
        std::optional<std::string> bytes = Vfs::ReadText(copy);
        if (!bytes)
            return Fail(error, "cannot read '" + PathToUtf8(copy) + "'");
        contents.push_back(std::move(*bytes));
    }
    const auto      now  = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    const fs::path  kept = m_Root / kReplaced / std::format("{:015}", now); // sorted by time
    std::error_code ec;
    std::string     why;
    for (std::size_t i = 0; i < found.files.size(); ++i) {
        const fs::path& file = found.files[i];
        if (fs::exists(file, ec)) {
            const fs::path old = kept / Inside(file, m_Project);
            fs::create_directories(old.parent_path(), ec);
            if (!fs::copy_file(file, old, ec))
                return Fail(error, "cannot keep the old '" + PathToUtf8(file) + "': " + ec.message());
        }
        fs::create_directories(file.parent_path(), ec);
        if (!WriteFileAtomic(file, std::string_view(contents[i]), &why))
            return Fail(error, std::move(why));
    }
    std::vector<fs::path> replaced;
    for (fs::directory_iterator it(m_Root / kReplaced, ec), end; !ec && it != end; it.increment(ec))
        replaced.push_back(it->path());
    std::ranges::sort(replaced);
    for (std::size_t i = 0; i + kKeptOnes < replaced.size(); ++i)
        fs::remove_all(replaced[i], ec);
    Discard(found);
    return true;
}

void WorkBackup::Discard(const Found& found) const
{
    std::error_code ec;
    fs::remove(found.folder / kList, ec); // first: without it the rest is not a backup
    fs::remove_all(found.folder, ec);
}

} // namespace Engine
