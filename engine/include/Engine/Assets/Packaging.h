#pragma once
#include "Engine/Core/FileSystem.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Engine {

class Project;
struct ProjectSettings;
struct CookReport;

// --- Packaging ---------------------------------------------------------------------------------------
// Standalone game folder: the player executable renamed after the project, the shaders, the
// project file, Content.upak (everything below Content/, cooked: CookProjectContent) and
// BuildReport.txt. Texture encoding reuses the project's cache (Saved/Cache/Textures).

// `options` (optional): progress 0..1 with the current step and a cancel poll, both called on the
// packaging thread (a cancelled build fails with "packaging was cancelled" and leaves no pak), and
// the signing key file for projects with a pakPublicKey (empty: the user's key store).
struct PackageOptions {
    std::function<void(float progress, const std::string& step)> progress;
    std::function<bool()>                                        cancelled;
    std::filesystem::path                                        keyFile;
};

// The output folder must not be the project folder, lie inside its Content/ or contain the project.
// A Content/ folder in it is replaced only when the folder holds an earlier package (Content.upak or
// BuildReport.txt); otherwise a non-empty Content/ refuses the build. Returns false with a message in
// `error` (also when cooking reported errors); `report` gets the details.
bool PackageProject(const Project& project, const std::filesystem::path& playerExecutable,
                    const std::filesystem::path& outputDirectory, std::string* error = nullptr,
                    CookReport* report = nullptr, const PackageOptions* options = nullptr);

// Only the content part of PackageProject (UngineCook --pak-only): checks the output folder like
// PackageProject (nothing is deleted besides stale Patch_<n>.upak files, which would override the
// new pak), cooks Content.upak (signed with the project's key), writes BuildReport.txt and fails
// when the start scene or the loading screen did not get into the pak, when cooking reported errors
// or was cancelled, or when a file cannot be written.
bool CookPak(const Project& project, const std::filesystem::path& outputDirectory, std::string* error = nullptr,
             CookReport* report = nullptr, const PackageOptions* options = nullptr);

// Patch for a game packaged into `outputDirectory` earlier: cooks the content like PackageProject,
// compares it with the paks there (Content.upak and the patches before), and writes only the
// changed and new entries plus deleted entries for removed ones as Patch_<n>.upak (n = the highest
// existing + 1; signed like the base), with the project file. `patchFile` gets its path, empty when
// nothing changed (no file is written then). The player and shaders are not patched.
bool PackagePatch(const Project& project, const std::filesystem::path& outputDirectory, std::string* error = nullptr,
                  CookReport* report = nullptr, const PackageOptions* options = nullptr,
                  std::filesystem::path* patchFile = nullptr);
// The patches in `directory` (Patch_<n>.upak) in mount order.
[[nodiscard]] std::vector<std::filesystem::path> PakPatches(const std::filesystem::path& directory);

// --- DLC ---------------------------------------------------------------------------------------------
// Optional content: every folder Content/DLC/<name>/ is left out of the base game and its patches
// and packaged on its own as DLC_<name>.upak; the player installs it by putting that file next to
// the game. A new version of a DLC replaces its file (there are no DLC patches).

// The DLC folders of a project (names, sorted; only names IsValidProjectName accepts).
[[nodiscard]] std::vector<std::string> ProjectDlcs(const Project& project);
// Cooks Content/DLC/<name>/ into outputDirectory/DLC_<name>.upak (signed like the base game) with
// BuildReport_DLC_<name>.txt. The folder is checked like PackageProject's, needs no game in it, and
// an existing pak is only replaced by a complete one. `dlcFile` gets the path.
bool PackageDlc(const Project& project, const std::string& name, const std::filesystem::path& outputDirectory,
                std::string* error = nullptr, CookReport* report = nullptr, const PackageOptions* options = nullptr,
                std::filesystem::path* dlcFile = nullptr);
// The DLC paks in `directory` (DLC_<name>.upak), sorted by name.
[[nodiscard]] std::vector<std::filesystem::path> DlcPaks(const std::filesystem::path& directory);

// --- Pak signing (ProjectSettings::pakPublicKey) ----------------------------------------------------
// The private key never goes into the project: it is kept per user in
// UserConfigDirectory()/keys/<public key>.key (the seed as hex; on POSIX the folder is 0700 and the
// file 0600 from its creation); copy that file to build machines or pass it with UngineCook --key.
[[nodiscard]] std::filesystem::path PakKeyFile(const PakPublicKey& publicKey);
// A new key pair: the seed goes to PakKeyFile, the public key into the settings (the project is not
// saved here). False when the key file cannot be written; the settings are unchanged then.
bool CreatePakSigningKey(Project& project, std::string* error = nullptr);
// The project's key pair from `keyFile` (empty: the key store); nullopt with an error when the
// project has no key, the file is missing or holds another key.
[[nodiscard]] std::optional<PakKeyPair> LoadPakSigningKey(const ProjectSettings& settings,
                                                          const std::filesystem::path& keyFile = {},
                                                          std::string* error = nullptr);
// Packaged game: mounts <root>/Content.upak and its patches <root>/Patch_<n>.upak (in increasing n)
// at the root. With a pakPublicKey every pak must be signed by it. True without paks (loose
// Content/); false with an error when a pak is missing its base, broken or refused.
// DLC paks (DLC_<name>.upak) are mounted last. One that is broken, not signed as required or holds
// anything outside Content/DLC/<name>/ (and cooked data) is left out with a message in
// `dlcProblems` (logged when null): the game itself still starts.
bool MountPackagedContent(const Project& project, std::string* error = nullptr, std::vector<std::string>* dlcProblems = nullptr);

} // namespace Engine
