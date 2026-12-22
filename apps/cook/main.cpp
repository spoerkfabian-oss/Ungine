// UngineCook: packages a project from the command line (CI, build scripts, smoke tests).
//   UngineCook <project.ungineproj> <outputDirectory>             player + shaders + Content.upak
//   UngineCook <project.ungineproj> <outputDirectory> --pak-only  only Content.upak + BuildReport.txt
//   UngineCook <project.ungineproj> <outputDirectory> --patch     Patch_<n>.upak against the game there
//   UngineCook <project.ungineproj> <outputDirectory> --dlc <name>  DLC_<name>.upak from Content/DLC/<name>/
//   --key <file>  the pak signing key (projects with a pakPublicKey; default: the user's key store)
// Exit code 0: packaged; 1: bad arguments or project; 2: cooking / packaging failed.
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace Engine;
namespace fs = std::filesystem;

int main(int argc, char** argv)
{
    const std::vector<std::string> args = CommandLineUtf8(argc, argv);
    std::vector<std::string>       positional;
    bool                           pakOnly = false, patch = false;
    std::string                    dlc;
    PackageOptions                 packaging;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--pak-only")
            pakOnly = true;
        else if (args[i] == "--patch")
            patch = true;
        else if (args[i] == "--dlc" && i + 1 < args.size())
            dlc = args[++i];
        else if (args[i] == "--key" && i + 1 < args.size())
            packaging.keyFile = PathFromUtf8(args[++i]);
        else
            positional.push_back(args[i]);
    }
    if (positional.size() != 2 || int(pakOnly) + int(patch) + int(!dlc.empty()) > 1) {
        std::fprintf(stderr, "usage: UngineCook <project.ungineproj> <outputDirectory> [--pak-only | --patch | --dlc <name>] [--key <file>]\n");
        return 1;
    }
    std::string                  error;
    const std::optional<Project> project = Project::Load(PathFromUtf8(positional[0]), &error);
    if (!project) {
        ENGINE_ERROR("Cannot load the project: {}", error);
        return 1;
    }
    const fs::path out = PathFromUtf8(positional[1]);
    CookReport     report;
    if (patch) {
        fs::path file;
        if (!PackagePatch(*project, out, &error, &report, &packaging, &file)) {
            ENGINE_ERROR("Patching '{}' failed: {}", project->settings.name, error);
            return 2;
        }
        if (file.empty())
            ENGINE_INFO("'{}': no changes since the last build, no patch written", project->settings.name);
        return 0;
    }
    if (!dlc.empty()) {
        const bool ok = PackageDlc(*project, dlc, out, &error, &report, &packaging);
        for (const std::string& w : report.warnings)
            ENGINE_WARN("Cook: {}", w);
        if (!ok)
            ENGINE_ERROR("Packaging the DLC '{}' failed: {}", dlc, error);
        return ok ? 0 : 2;
    }
    const bool packaged = pakOnly ? CookPak(*project, out, &error, &report, &packaging)
                                  : PackageProject(*project, SiblingExecutable("UnginePlayer"), out, &error, &report, &packaging);
    for (const std::string& w : report.warnings)
        ENGINE_WARN("Cook: {}", w);
    if (!packaged) {
        ENGINE_ERROR("Packaging '{}' failed: {}", project->settings.name, error);
        return 2;
    }
    ENGINE_INFO("Cooked '{}': {} raw files, {} models, {} textures, {:.2f} MB pak in {:.1f} s", project->settings.name,
                report.rawFiles, report.cookedModels, report.cookedTextures, report.pakBytes / 1048576.0, report.seconds);
    return 0;
}
