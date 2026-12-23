#include "Engine/Assets/Packaging.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Renderer/ShaderCompiler.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <system_error>
#include <unordered_map>

#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Engine {

namespace fs = std::filesystem;

namespace {

void SetError(std::string* error, std::string message)
{
    if (error)
        *error = std::move(message);
}

bool Cancelled(const PackageOptions* options) { return options && options->cancelled && options->cancelled(); }

// Absolute, symlinks resolved where the path exists (both sides of a comparison the same way).
fs::path Canonical(const fs::path& path)
{
    std::error_code ec;
    const fs::path  absolute = fs::absolute(path, ec);
    const fs::path  result   = fs::weakly_canonical(ec ? path : absolute, ec);
    return ec ? absolute.lexically_normal() : result;
}

// `path` is `base` or below it.
bool Inside(const fs::path& path, const fs::path& base)
{
    const fs::path relative = path.lexically_relative(base);
    return !relative.empty() && *relative.begin() != "..";
}

// Packaging writes (and deletes) in the output folder: never the project itself.
bool CheckOutputDirectory(const Project& project, const fs::path& outputDirectory, std::string* error)
{
    const fs::path out     = Canonical(outputDirectory);
    const fs::path root    = Canonical(project.Root());
    const fs::path content = Canonical(project.ContentDirectory());
    if (Inside(root, out) || Inside(out, content)) {
        SetError(error, "the output directory '" + PathToUtf8(outputDirectory) +
                            "' is or contains the project folder, or lies inside Content/; choose another folder");
        return false;
    }
    return true;
}

std::optional<PakKeyPair> SigningKey(const Project& project, const PackageOptions* options, std::string* error)
{
    std::string keyError;
    auto        key = LoadPakSigningKey(project.settings, options ? options->keyFile : fs::path(), &keyError);
    if (!key)
        SetError(error, keyError);
    return key;
}

// Patch_<n>.upak of an earlier build would be mounted over a new base pak.
bool RemoveStalePatches(const fs::path& outputDirectory, std::string* error)
{
    for (const fs::path& patch : PakPatches(outputDirectory)) {
        std::error_code ec;
        fs::remove(patch, ec);
        if (ec) {
            SetError(error, "cannot remove the old patch '" + PathToUtf8(patch) + "': " + ec.message());
            return false;
        }
    }
    return true;
}

// CookPak with a progress range of the caller (PackageProject reports the copies before it) and
// the already loaded signing key.
bool CookPakInto(const Project& project, const fs::path& outputDirectory, std::string* error, CookReport* reportOut,
                 const PackageOptions* packaging, float progressStart, const std::optional<PakKeyPair>& signingKey)
{
    const auto step = [&](float value, const std::string& what) {
        if (packaging && packaging->progress)
            packaging->progress(progressStart + (1.0f - progressStart) * value, what);
    };
    const auto cancel = [&] {
        SetError(error, "packaging was cancelled");
        return false;
    };
    if (Cancelled(packaging))
        return cancel();
    if (!RemoveStalePatches(outputDirectory, error))
        return false;

    CookOptions options;
    options.textures.cacheDirectory = project.SavedDirectory() / "Cache" / "Textures";
    options.progress                = [&](float value, const std::string& what) { step(0.99f * value, what); };
    if (packaging)
        options.cancelled = packaging->cancelled;
    options.signingKey      = signingKey;
    const CookReport report = CookProjectContent(project, outputDirectory / "Content.upak", options);
    if (reportOut)
        *reportOut = report;
    std::string reportError;
    const bool  reportWritten = WriteFileAtomic(outputDirectory / "BuildReport.txt", report.Text(), &reportError);
    if (std::ranges::find(report.errors, std::string(kCookCancelled)) != report.errors.end())
        return cancel();
    if (!report.Ok()) {
        SetError(error, std::format("cooking failed with {} error(s), first: {} (see BuildReport.txt)", report.errors.size(),
                                    report.errors.front()));
        return false;
    }
    if (!reportWritten) {
        SetError(error, "the build report was not written: " + reportError);
        return false;
    }
    for (const std::string& file : {project.settings.startScene, project.settings.loadingScreen})
        if (!file.empty() && !std::ranges::any_of(report.entries, [&](const CookReport::Entry& e) { return e.path == file; })) {
            SetError(error, "'" + file + "' (project settings) is not in Content/ and was not packaged");
            return false;
        }
    step(1.0f, "Done");
    return true;
}

} // namespace

// --- Packaging ----------------------------------------------------------------------------------

bool CookPak(const Project& project, const fs::path& outputDirectory, std::string* error, CookReport* report,
             const PackageOptions* options)
{
    std::optional<PakKeyPair> signingKey;
    if (!project.settings.pakPublicKey.empty() && !(signingKey = SigningKey(project, options, error)))
        return false;
    if (!CheckOutputDirectory(project, outputDirectory, error))
        return false;
    std::error_code ec;
    fs::create_directories(outputDirectory, ec);
    if (ec) {
        SetError(error, "cannot create '" + PathToUtf8(outputDirectory) + "': " + ec.message());
        return false;
    }
    return CookPakInto(project, outputDirectory, error, report, options, 0.0f, signingKey);
}

bool PackageProject(const Project& project, const fs::path& playerExecutable, const fs::path& outputDirectory,
                    std::string* error, CookReport* reportOut, const PackageOptions* packaging)
{
    const auto step = [&](float value, const std::string& what) {
        if (packaging && packaging->progress)
            packaging->progress(value, what);
    };
    const auto cancel = [&] {
        SetError(error, "packaging was cancelled");
        return false;
    };
    // Everything that can refuse the build comes before anything is written.
    std::optional<PakKeyPair> signingKey;
    if (!project.settings.pakPublicKey.empty() && !(signingKey = SigningKey(project, packaging, error)))
        return false;
    std::error_code ec;
    if (!fs::exists(playerExecutable, ec)) {
        SetError(error, "player executable not found: '" + PathToUtf8(playerExecutable) + "'");
        return false;
    }
    if (!CheckOutputDirectory(project, outputDirectory, error))
        return false;
    // Loose content of an older package is replaced; a Content/ folder of anything else is not ours.
    const fs::path looseContent = outputDirectory / "Content";
    const bool     earlierBuild = fs::is_regular_file(outputDirectory / "Content.upak", ec) ||
                              fs::is_regular_file(outputDirectory / "BuildReport.txt", ec);
    if (fs::exists(looseContent, ec) && !earlierBuild && !(fs::is_directory(looseContent, ec) && fs::is_empty(looseContent, ec))) {
        SetError(error, "'" + PathToUtf8(outputDirectory) +
                            "' holds a Content/ folder but no earlier package; choose an empty folder or a package folder");
        return false;
    }
    ec.clear();

    fs::create_directories(outputDirectory / "shaders", ec);
    if (ec) {
        SetError(error, "cannot create '" + PathToUtf8(outputDirectory) + "': " + ec.message());
        return false;
    }
    const auto fail = [&](const std::string& what) {
        SetError(error, what + ": " + ec.message());
        return false;
    };
    step(0.0f, "Copying the player");
    if (Cancelled(packaging))
        return cancel();
    // The game: player renamed after the project (a valid name: Project::Load), finds the project
    // file next to it.
    const fs::path game = outputDirectory / PathFromUtf8(project.settings.name + PathToUtf8(playerExecutable.extension()));
    fs::copy_file(playerExecutable, game, fs::copy_options::overwrite_existing, ec);
    if (ec)
        return fail("copying the player");
    // The Microsoft C++ runtime an installed Ungine has next to the player.
    for (const fs::directory_entry& e : fs::directory_iterator(playerExecutable.parent_path(), ec)) {
        std::string name = PathToUtf8(e.path().filename());
        std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
        if (name.ends_with(".dll") && (name.starts_with("msvcp") || name.starts_with("vcruntime") || name.starts_with("concrt")))
            fs::copy_file(e.path(), outputDirectory / e.path().filename(), fs::copy_options::overwrite_existing, ec);
        if (ec)
            break;
    }
    if (ec)
        return fail("copying the C++ runtime");
    step(0.01f, "Copying the shaders");
    if (Cancelled(packaging))
        return cancel();
    for (const fs::directory_entry& e : fs::directory_iterator(ShaderDirectory(), ec))
        if (e.path().extension() == ".spv")
            fs::copy_file(e.path(), outputDirectory / "shaders" / e.path().filename(), fs::copy_options::overwrite_existing, ec);
    if (ec)
        return fail("copying the shaders");
    // GLSL sources: node-graph materials compile their shaders at runtime.
    fs::copy(ShaderSourceDirectory(), outputDirectory / "shaders" / "source",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec)
        return fail("copying the shader sources");
    fs::copy_file(project.File(), outputDirectory / project.File().filename(), fs::copy_options::overwrite_existing, ec);
    if (ec)
        return fail("copying the project file");
    if (earlierBuild) {
        fs::remove_all(looseContent, ec);
        if (ec)
            return fail("removing the old Content/ folder");
    }

    // The content: cooked into one pak (+ a build report next to it).
    CookReport report;
    const bool cooked = CookPakInto(project, outputDirectory, error, &report, packaging, 0.04f, signingKey);
    if (reportOut)
        *reportOut = report;
    if (!cooked)
        return false;
    ENGINE_INFO("Packaged '{}' into '{}': {} raw files, {} cooked models, {} cooked textures, {:.1f} MB pak",
                project.settings.name, PathToUtf8(outputDirectory), report.rawFiles, report.cookedModels,
                report.cookedTextures, report.pakBytes / 1048576.0);
    return true;
}

// --- Patches -----------------------------------------------------------------------------------------

namespace {

// n of "Patch_<n>.upak", nullopt for other names.
std::optional<std::uint32_t> PatchNumber(const fs::path& file)
{
    const std::string name = PathToUtf8(file.filename());
    if (!name.starts_with("Patch_") || !name.ends_with(".upak") || name.size() <= 11 || name.size() > 16)
        return std::nullopt;
    std::uint32_t n = 0;
    for (const char ch : std::string_view(name).substr(6, name.size() - 11)) {
        if (ch < '0' || ch > '9')
            return std::nullopt;
        n = n * 10 + static_cast<std::uint32_t>(ch - '0');
    }
    return n;
}

} // namespace

std::vector<fs::path> PakPatches(const fs::path& directory)
{
    std::vector<std::pair<std::uint32_t, fs::path>> found;
    std::error_code                                 ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
        if (const auto n = PatchNumber(it->path()); n && it->is_regular_file(ec))
            found.emplace_back(*n, it->path());
    std::ranges::sort(found);
    std::vector<fs::path> files;
    for (auto& [n, file] : found)
        files.push_back(std::move(file));
    return files;
}

bool PackagePatch(const Project& project, const fs::path& outputDirectory, std::string* error, CookReport* reportOut,
                  const PackageOptions* packaging, fs::path* patchFile)
{
    if (patchFile)
        patchFile->clear();
    const auto step = [&](float value, const std::string& what) {
        if (packaging && packaging->progress)
            packaging->progress(value, what);
    };
    std::error_code ec;
    const fs::path  base = outputDirectory / "Content.upak";
    if (!fs::is_regular_file(base, ec)) {
        SetError(error, "'" + PathToUtf8(outputDirectory) + "' holds no packaged game (Content.upak); package it first");
        return false;
    }
    std::optional<PakKeyPair> signingKey;
    if (!project.settings.pakPublicKey.empty() && !(signingKey = SigningKey(project, packaging, error)))
        return false;

    // What the game has now: the newest entry per path over the base and its patches.
    struct Shipped {
        std::uint64_t hash = 0, size = 0;
        bool          deleted = false;
        std::string   path;
    };
    std::unordered_map<std::string, Shipped> shipped; // by lookup key (lowercase on Windows)
    const auto key = [](std::string_view path) {
#ifdef _WIN32
        std::string lower(path);
        std::ranges::transform(lower, lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        return lower;
#else
        return std::string(path);
#endif
    };
    std::vector<fs::path>       layers{base};
    const std::vector<fs::path> patches = PakPatches(outputDirectory);
    layers.insert(layers.end(), patches.begin(), patches.end());
    std::uint32_t next = 1;
    try {
        for (const fs::path& layer : layers) {
            if (const auto n = PatchNumber(layer))
                next = std::max(next, *n + 1);
            const auto pak = PakFile::Open(layer, signingKey ? &signingKey->publicKey : nullptr);
            for (const PakEntryInfo& e : pak->Entries())
                shipped[key(e.path)] = {e.hash, e.size, e.Deleted(), e.path};
        }
    } catch (const std::exception& e) {
        SetError(error, e.what());
        return false;
    }

    // The current content, cooked into a temporary pak.
    step(0.0f, "Cooking");
    const fs::path temporary = outputDirectory / "Patch.tmp.upak";
    CookOptions    options;
    options.textures.cacheDirectory = project.SavedDirectory() / "Cache" / "Textures";
    options.progress = [&](float value, const std::string& what) { step(0.9f * value, what); };
    if (packaging)
        options.cancelled = packaging->cancelled;
    CookReport report  = CookProjectContent(project, temporary, options);
    const auto cleanup = [&] {
        std::error_code ignored;
        fs::remove(temporary, ignored);
    };
    if (std::ranges::find(report.errors, std::string(kCookCancelled)) != report.errors.end()) {
        cleanup();
        SetError(error, "packaging was cancelled");
        return false;
    }
    if (!report.Ok()) {
        cleanup();
        if (reportOut)
            *reportOut = report;
        SetError(error, std::format("cooking failed with {} error(s), first: {}", report.errors.size(), report.errors.front()));
        return false;
    }

    step(0.92f, "Comparing with the shipped content");
    const fs::path file = outputDirectory / std::format("Patch_{}.upak", next);
    CookReport     patchReport;
    patchReport.warnings = report.warnings;
    try {
        const auto current = PakFile::Open(temporary);
        PakWriter  writer(file);
        for (const PakEntryInfo& e : current->Entries()) {
            const auto it = shipped.find(key(e.path));
            if (it != shipped.end() && !it->second.deleted && it->second.hash == e.hash && it->second.size == e.size) {
                it->second.deleted = true; // seen: not removed below
                continue;
            }
            if (it != shipped.end())
                it->second.deleted = true;
            const std::vector<std::byte> bytes = current->Read(e);
            writer.Add(e.path, bytes, e.Compressed() ? PakCompression::Auto : PakCompression::None);
            patchReport.entries.push_back({e.path, e.size, e.path.starts_with(kCookedPrefix) ? "cooked" : "changed"});
        }
        for (const auto& [lookup, s] : shipped)
            if (!s.deleted) { // shipped before, gone now
                writer.AddDeleted(s.path);
                patchReport.entries.push_back({s.path, 0, "deleted"});
            }
        if (patchReport.entries.empty()) { // nothing changed: the writer removes its file
            cleanup();
            if (reportOut)
                *reportOut = patchReport;
            step(1.0f, "No changes");
            return true;
        }
        writer.Finish(signingKey ? &*signingKey : nullptr);
        patchReport.pakBytes = writer.BytesWritten();
    } catch (const std::exception& e) {
        cleanup();
        SetError(error, e.what());
        return false;
    }
    cleanup();
    fs::copy_file(project.File(), outputDirectory / project.File().filename(), fs::copy_options::overwrite_existing, ec);
    if (ec) {
        SetError(error, "copying the project file: " + ec.message());
        return false;
    }
    std::ranges::sort(patchReport.entries, {}, &CookReport::Entry::path);
    patchReport.seconds = report.seconds;
    if (reportOut)
        *reportOut = patchReport;
    if (patchFile)
        *patchFile = file;
    if (std::string reportError;
        !WriteFileAtomic(outputDirectory / std::format("BuildReport_Patch_{}.txt", next), patchReport.Text(), &reportError)) {
        SetError(error, "the patch was written, but not its build report: " + reportError);
        return false;
    }
    ENGINE_INFO("Patched '{}': {} with {} entries, {:.2f} MB", project.settings.name, PathToUtf8(file.filename()),
                patchReport.entries.size(), patchReport.pakBytes / 1048576.0);
    step(1.0f, "Done");
    return true;
}

// --- DLC ---------------------------------------------------------------------------------------------

namespace {

constexpr std::string_view kDlcPrefix = "DLC_", kPakExtension = ".upak";

// <name> of "DLC_<name>.upak", empty for other names.
std::string DlcName(const fs::path& file)
{
    const std::string name = PathToUtf8(file.filename());
    if (!name.starts_with(kDlcPrefix) || !name.ends_with(kPakExtension) || name.size() <= kDlcPrefix.size() + kPakExtension.size())
        return {};
    const std::string dlc = name.substr(kDlcPrefix.size(), name.size() - kDlcPrefix.size() - kPakExtension.size());
    return IsValidProjectName(dlc) ? dlc : std::string();
}

bool StartsWithNoCase(std::string_view text, std::string_view prefix)
{
    const auto lower = [](char ch) { return std::tolower(static_cast<unsigned char>(ch)); };
    return text.size() >= prefix.size() &&
           std::equal(prefix.begin(), prefix.end(), text.begin(), [&](char a, char b) { return lower(a) == lower(b); });
}

// A DLC adds its own folder; it must not replace or delete files of the game.
bool OnlyOwnContent(const PakFile& pak, const std::string& dlc)
{
    const std::string folder = std::format("Content/{}/{}/", kDlcFolder, dlc);
    const std::string cooked(kCookedPrefix);
    return std::ranges::all_of(pak.Entries(), [&](const PakEntryInfo& e) {
        // Cooked textures are named by the hash of their source image.
        return !e.Deleted() && (StartsWithNoCase(e.path, folder) || StartsWithNoCase(e.path, cooked + "models/" + folder) ||
                                e.path.starts_with(cooked + "textures/"));
    });
}

} // namespace

std::vector<std::string> ProjectDlcs(const Project& project)
{
    std::vector<std::string> names;
    std::error_code          ec;
    for (fs::directory_iterator it(project.ContentDirectory() / fs::path(kDlcFolder), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if (std::string name = PathToUtf8(it->path().filename()); it->is_directory(e) && IsValidProjectName(name))
            names.push_back(std::move(name));
    }
    std::ranges::sort(names);
    return names;
}

std::vector<fs::path> DlcPaks(const fs::path& directory)
{
    std::vector<fs::path> files;
    std::error_code       ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if (!DlcName(it->path()).empty() && it->is_regular_file(e))
            files.push_back(it->path());
    }
    std::ranges::sort(files);
    return files;
}

bool PackageDlc(const Project& project, const std::string& name, const fs::path& outputDirectory, std::string* error,
                CookReport* reportOut, const PackageOptions* packaging, fs::path* dlcFile)
{
    if (dlcFile)
        dlcFile->clear();
    if (const std::vector<std::string> dlcs = ProjectDlcs(project); std::ranges::find(dlcs, name) == dlcs.end()) {
        SetError(error, std::format("the project has no DLC '{}' (folder Content/{}/{})", name, kDlcFolder, name));
        return false;
    }
    std::optional<PakKeyPair> signingKey;
    if (!project.settings.pakPublicKey.empty() && !(signingKey = SigningKey(project, packaging, error)))
        return false;
    if (!CheckOutputDirectory(project, outputDirectory, error))
        return false;
    std::error_code ec;
    fs::create_directories(outputDirectory, ec);
    if (ec) {
        SetError(error, "cannot create '" + PathToUtf8(outputDirectory) + "': " + ec.message());
        return false;
    }

    // Cooked beside the target: an earlier version of the DLC stays until the new one is complete.
    const fs::path file      = outputDirectory / PathFromUtf8(std::format("{}{}{}", kDlcPrefix, name, kPakExtension));
    const fs::path temporary = outputDirectory / "Dlc.tmp.upak";
    CookOptions    options;
    options.textures.cacheDirectory = project.SavedDirectory() / "Cache" / "Textures";
    options.dlc                     = name;
    options.signingKey              = signingKey;
    if (packaging) {
        options.progress  = packaging->progress;
        options.cancelled = packaging->cancelled;
    }
    const CookReport report = CookProjectContent(project, temporary, options);
    if (reportOut)
        *reportOut = report;
    const auto fail = [&](std::string message) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        SetError(error, std::move(message));
        return false;
    };
    if (std::ranges::find(report.errors, std::string(kCookCancelled)) != report.errors.end())
        return fail("packaging was cancelled");
    if (!report.Ok())
        return fail(std::format("cooking failed with {} error(s), first: {}", report.errors.size(), report.errors.front()));
    if (report.entries.empty())
        return fail(std::format("the DLC '{}' has no content", name));
    fs::rename(temporary, file, ec);
    if (ec)
        return fail("cannot write '" + PathToUtf8(file) + "': " + ec.message());
    if (dlcFile)
        *dlcFile = file;
    if (std::string reportError;
        !WriteFileAtomic(outputDirectory / PathFromUtf8(std::format("BuildReport_DLC_{}.txt", name)), report.Text(), &reportError)) {
        SetError(error, "the DLC was written, but not its build report: " + reportError);
        return false;
    }
    ENGINE_INFO("Packaged DLC '{}': {} with {} entries, {:.2f} MB", name, PathToUtf8(file.filename()), report.entries.size(),
                report.pakBytes / 1048576.0);
    return true;
}

// --- Pak signing / packaged content ------------------------------------------------------------------

fs::path PakKeyFile(const PakPublicKey& publicKey)
{
    return UserConfigDirectory() / "keys" / PathFromUtf8(HexString(publicKey) + ".key");
}

namespace {

// A new file that only the user can read: created 0600 (no window in which it is world-readable),
// never over an existing file. On failure nothing is left behind.
bool WritePrivateFile(const fs::path& file, const std::string& text, std::string* error)
{
#ifdef _WIN32
    std::error_code ec;
    if (fs::exists(file, ec)) {
        SetError(error, "'" + PathToUtf8(file) + "' already exists");
        return false;
    }
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out.fail())
            return true;
    }
    fs::remove(file, ec);
    SetError(error, "cannot write '" + PathToUtf8(file) + "'");
    return false;
#else
    const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        SetError(error, "cannot create '" + PathToUtf8(file) + "': " + std::strerror(errno));
        return false;
    }
    bool        ok      = true;
    std::size_t written = 0;
    while (ok && written < text.size()) {
        const ssize_t n = ::write(fd, text.data() + written, text.size() - written);
        if (n < 0 && errno == EINTR)
            continue;
        ok = n > 0;
        if (ok)
            written += static_cast<std::size_t>(n);
    }
    const int writeErrno = errno;
    ok                   = ok && ::fsync(fd) == 0;
    ok                   = ::close(fd) == 0 && ok;
    if (!ok) {
        ::unlink(file.c_str());
        SetError(error, "cannot write '" + PathToUtf8(file) + "': " + std::strerror(written < text.size() ? writeErrno : errno));
    }
    return ok;
#endif
}

} // namespace

bool CreatePakSigningKey(Project& project, std::string* error)
{
    PakKeyPair      key  = GeneratePakKey();
    const fs::path  file = PakKeyFile(key.publicKey);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) {
        key.seed.fill(0);
        SetError(error, "cannot create the key store '" + PathToUtf8(file.parent_path()) + "': " + ec.message());
        return false;
    }
    fs::permissions(file.parent_path(), fs::perms::owner_all, ec); // 0700 (POSIX); best effort
    std::string seed = HexString(key.seed) + "\n";
    key.seed.fill(0);
    const bool written = WritePrivateFile(file, seed, error);
    std::fill(seed.begin(), seed.end(), '\0');
    if (!written)
        return false;
    project.settings.pakPublicKey = HexString(key.publicKey); // only for a key that is stored
    return true;
}

std::optional<PakKeyPair> LoadPakSigningKey(const ProjectSettings& settings, const fs::path& keyFile, std::string* error)
{
    const std::optional<PakPublicKey> publicKey = ParsePakKeyHex(settings.pakPublicKey);
    if (!publicKey) {
        SetError(error, "the project has no pak signing key");
        return std::nullopt;
    }
    const fs::path file = keyFile.empty() ? PakKeyFile(*publicKey) : keyFile;
    std::ifstream  in(file, std::ios::binary);
    std::string    text;
    if (!in || !std::getline(in, text)) {
        SetError(error, "the private pak signing key is not on this machine (expected '" + PathToUtf8(file) + "')");
        return std::nullopt;
    }
    const std::optional<PakPublicKey> seed = ParsePakKeyHex(text);
    std::fill(text.begin(), text.end(), '\0');
    if (!seed) {
        SetError(error, "'" + PathToUtf8(file) + "' is not a pak signing key");
        return std::nullopt;
    }
    PakKeyPair key = PakKeyFromSeed(*seed);
    if (key.publicKey != *publicKey) {
        SetError(error, "'" + PathToUtf8(file) + "' holds another key than the project's pakPublicKey");
        return std::nullopt;
    }
    return key;
}

bool MountPackagedContent(const Project& project, std::string* error, std::vector<std::string>* dlcProblems)
{
    std::error_code ec;
    const fs::path  base = project.Root() / "Content.upak";
    if (!fs::is_regular_file(base, ec))
        return true; // development: the loose Content/
    const std::optional<PakPublicKey> required = ParsePakKeyHex(project.settings.pakPublicKey);
    std::vector<fs::path>             layers{base};
    const std::vector<fs::path>       patches = PakPatches(project.Root());
    layers.insert(layers.end(), patches.begin(), patches.end());
    std::vector<std::shared_ptr<const PakFile>> paks;
    try { // all or nothing: a refused patch must not leave a half-patched game mounted
        for (const fs::path& layer : layers)
            paks.push_back(PakFile::Open(layer, required ? &*required : nullptr));
    } catch (const std::exception& e) {
        SetError(error, e.what());
        return false;
    }
    for (const fs::path& file : DlcPaks(project.Root())) { // optional: a bad one does not stop the game
        std::string problem;
        try {
            std::shared_ptr<const PakFile> pak = PakFile::Open(file, required ? &*required : nullptr);
            if (OnlyOwnContent(*pak, DlcName(file)))
                paks.push_back(std::move(pak));
            else
                problem = std::format("holds files outside Content/{}/{}/", kDlcFolder, DlcName(file));
        } catch (const std::exception& e) {
            problem = e.what();
        }
        if (problem.empty())
            continue;
        problem = std::format("DLC '{}' was not loaded: {}", PathToUtf8(file.filename()), problem);
        if (dlcProblems)
            dlcProblems->push_back(std::move(problem));
        else
            ENGINE_WARN("{}", problem);
    }
    for (std::shared_ptr<const PakFile>& pak : paks)
        Vfs::Mount(std::move(pak), project.Root());
    return true;
}

} // namespace Engine
