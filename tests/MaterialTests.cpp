// Phase 33 materials (CPU): node graph files, instances, code generation and compiling the
// generated shaders from the engine's templates (glslang). Rendering is covered by the GPU tests.
#include "BlueprintTestUtil.h"
#include "Test.h"

#include "Engine/Core/Platform.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Renderer/ShaderCompiler.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"
#include "../engine/src/Material/MaterialBuild.h" // engine-private: the SPIR-V cache files

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

fs::path MaterialTempDir(const char* name)
{
    const fs::path  dir = fs::temp_directory_path() / "ungine_tests" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

bool HasError(const MaterialCode& code, std::uint32_t node, std::string_view text)
{
    return std::any_of(code.problems.begin(), code.problems.end(), [&](const MaterialProblem& p) {
        return p.error && p.node == node && p.message.find(text) != std::string::npos;
    });
}

std::uint32_t OutputId(const MaterialGraph& graph)
{
    return graph.OutputNode()->id;
}

// Compiles every shader variant the material needs, whatever it is used on; returns the first failure's log.
std::string CompileVariants(const MaterialGraph& graph)
{
    const MaterialCode code = GenerateMaterialCode(graph);
    if (!code.Ok())
        return "codegen failed: " + (code.problems.empty() ? std::string{} : code.problems.front().message);
    for (const MaterialShader variant : MaterialShaderVariants(graph.settings, ~0u)) {
        ShaderCompileOptions options;
        options.defines = MaterialShaderDefines(graph.settings, code);
        options.virtualFiles.push_back({"material.generated.glsl", code.glsl});
        const ShaderCompileResult result =
            CompileEngineShader(MaterialShaderIsVertex(variant) ? ShaderStage::Vertex : ShaderStage::Fragment,
                                MaterialShaderTemplate(variant), options);
        if (!result.Ok())
            return std::string(ToString(variant)) + ": " + result.log;
    }
    return {};
}

} // namespace

TEST_CASE(Material_GraphFilesAndInstances)
{
    const fs::path dir = MaterialTempDir("material_files");
    MaterialGraph  graph = MakeDefaultMaterialGraph();
    CHECK(graph.OutputNode() != nullptr);
    CHECK(graph.parameters.size() == 3);
    CHECK(GenerateMaterialCode(graph).Ok());

    // Texture parameter + texture node with paths outside the material folder.
    MaterialParameter tex;
    tex.name        = "Albedo";
    tex.type        = MaterialParameterType::Texture;
    tex.texture     = PathToUtf8(dir / "Textures" / "albedo.png");
    tex.textureKind = TextureKind::Color;
    graph.parameters.push_back(tex);
    const std::uint32_t sample = graph.AddNode("Texture.Sample", {0.0f, 200.0f}, PathToUtf8(dir / "Textures" / "n.png"));
    graph.FindNode(sample)->textureKind = TextureKind::Normal;
    CHECK(graph.Connect(sample, "RGB", OutputId(graph), "Normal"));
    CHECK(!graph.Connect(sample, "Nope", OutputId(graph), "Normal"));
    CHECK(!graph.Connect(sample, "RGB", sample, "UV"));
    graph.settings.blendMode       = MaterialBlendMode::Masked;
    graph.settings.twoSided        = true;
    graph.settings.alphaCutoff     = 0.3f;
    graph.settings.maxDisplacement = 0.25f;
    graph.comments.push_back({graph.nextId++, "Note", {1.0f, 2.0f}, {100.0f, 50.0f}, {1.0f, 0.0f, 0.0f, 0.5f}});
    MaterialNode* output = graph.FindNode(OutputId(graph));
    graph.SetInputValue(*output, "Emissive", glm::vec4(0.5f, 0.25f, 0.0f, 0.0f));

    const fs::path file = dir / "Materials" / "Test.umat";
    std::string    error;
    CHECK(SaveMaterialGraph(file, graph, &error));
    const std::string text = MaterialGraphToJson(graph, file.parent_path());
    CHECK(text.find("../Textures/albedo.png") != std::string::npos); // relative in the file
    const std::optional<MaterialGraph> loaded = LoadMaterialGraph(file, &error);
    CHECK(loaded.has_value());
    CHECK(*loaded == graph);

    // Renaming a parameter follows its nodes.
    MaterialGraph renamed = graph;
    CHECK(renamed.RenameParameter("BaseColor", "Tint"));
    CHECK(!renamed.RenameParameter("Tint", "Roughness")); // taken
    CHECK(GenerateMaterialCode(renamed).Ok());
    CHECK(renamed.FindParameter("Tint") && !renamed.FindParameter("BaseColor"));

    // Removing a node drops its links; the output node stays.
    MaterialGraph removed = graph;
    removed.RemoveNode(sample);
    removed.RemoveNode(OutputId(removed));
    CHECK(removed.OutputNode() != nullptr);
    CHECK(!removed.LinkInto(OutputId(removed), "Normal"));

    // Broken files: missing output node is added, duplicate ids / links into one input dropped.
    const std::optional<MaterialGraph> repaired = ParseMaterialGraph(
        R"({"nodes":[{"id":3,"type":"Constant","value":[2,0,0,0]},{"id":3,"type":"Constant"}],
            "links":[{"from":[3,"Value"],"to":[9,"X"]}], "settings":{"alphaCutoff":7}})",
        dir, &error);
    CHECK(repaired.has_value());
    CHECK(repaired->nodes.size() == 2 && repaired->OutputNode());
    CHECK(repaired->links.empty());
    CHECK(repaired->settings.alphaCutoff == 1.0f);
    CHECK(repaired->nextId > 3);
    CHECK(!ParseMaterialGraph("{ not json", dir, &error).has_value());

    // Instances: parent relative, overrides by name and type.
    MaterialInstanceFile instance;
    instance.parent = PathToUtf8(file);
    instance.overrides.push_back({"Roughness", MaterialParameterType::Scalar, glm::vec4(0.9f, 0, 0, 0), {}});
    instance.overrides.push_back({"Albedo", MaterialParameterType::Texture, glm::vec4(0.0f), PathToUtf8(dir / "Textures" / "b.png")});
    instance.overrides.push_back({"BaseColor", MaterialParameterType::Scalar, glm::vec4(1.0f), {}}); // wrong type
    const fs::path instanceFile = dir / "Materials" / "Instances" / "Red.uminst";
    CHECK(SaveMaterialInstance(instanceFile, instance, &error));
    CHECK(MaterialInstanceToJson(instance, instanceFile.parent_path()).find("\"../Test.umat\"") != std::string::npos);
    const std::optional<MaterialInstanceFile> loadedInstance = LoadMaterialInstance(instanceFile, &error);
    CHECK(loadedInstance && *loadedInstance == instance);
    const std::vector<MaterialParameter> resolved = ResolveMaterialParameters(graph, instance.overrides);
    const auto find = [&](std::string_view name) {
        return *std::find_if(resolved.begin(), resolved.end(), [&](const MaterialParameter& p) { return p.name == name; });
    };
    CHECK(find("Roughness").value.x == 0.9f);
    CHECK(find("Albedo").texture == PathToUtf8(dir / "Textures" / "b.png"));
    CHECK(find("BaseColor").value == glm::vec4(0.8f, 0.8f, 0.8f, 1.0f)); // type mismatch ignored
    CHECK(IsMaterialFile("a/B.UMAT") && IsMaterialInstanceFile("x.uminst") && !IsMaterialFile("x.uminst"));
}

TEST_CASE(Material_CodegenProblemsAndSlots)
{
    MaterialGraph graph = MakeDefaultMaterialGraph();
    const std::uint32_t out = OutputId(graph);

    // Slot layout: parameters, node textures, alpha cutoff last.
    const std::uint32_t tex = graph.AddNode("Texture.Sample", {0, 0}, "");
    const std::uint32_t mul = graph.AddNode("Math.Multiply", {0, 0});
    graph.Connect(tex, "RGB", mul, "A");
    graph.Connect(graph.nodes[1].id, "RGB", mul, "B"); // BaseColor parameter
    graph.Connect(mul, "Result", out, "BaseColor");
    MaterialCode code = GenerateMaterialCode(graph);
    CHECK(code.Ok());
    CHECK(code.slots.size() == 5);
    CHECK(code.slots[0].kind == MaterialSlotKind::Parameter && code.slots[0].name == "BaseColor");
    CHECK(code.slots[3].kind == MaterialSlotKind::Texture && code.slots[3].node == tex);
    CHECK(code.slots[4].kind == MaterialSlotKind::AlphaCutoff);
    CHECK(code.glsl.find("MATERIAL_ALPHA_CUTOFF_SLOT 4u") != std::string::npos);
    CHECK(std::any_of(code.problems.begin(), code.problems.end(),
                      [&](const MaterialProblem& p) { return !p.error && p.node == tex; })); // no texture: warning
    CHECK(!code.worldPositionOffset && !code.normal);
    const std::uint64_t hash = code.hash;
    CHECK(GenerateMaterialCode(graph).hash == hash); // deterministic

    // Parameter values do not change the code (instances share the shaders).
    MaterialGraph valueEdit = graph;
    valueEdit.FindParameter("Roughness")->value.x = 0.1f;
    CHECK(GenerateMaterialCode(valueEdit).hash == hash);

    // Width mismatch (vec2 * vec3).
    MaterialGraph widths = graph;
    const std::uint32_t c2 = widths.AddNode("Constant2", {0, 0});
    widths.Connect(c2, "Value", mul, "A");
    CHECK(HasError(GenerateMaterialCode(widths), mul, "components"));

    // Cycle.
    MaterialGraph cycle = MakeDefaultMaterialGraph();
    const std::uint32_t a = cycle.AddNode("Math.Add", {0, 0});
    const std::uint32_t b = cycle.AddNode("Math.Add", {0, 0});
    cycle.Connect(a, "Result", b, "A");
    cycle.Connect(b, "Result", a, "A");
    cycle.Connect(a, "Result", OutputId(cycle), "Metallic");
    CHECK(HasError(GenerateMaterialCode(cycle), b, "cycle") || HasError(GenerateMaterialCode(cycle), a, "cycle"));

    // Unknown / mistyped parameter, unknown node type, pixel-only node in the vertex stage.
    MaterialGraph params = MakeDefaultMaterialGraph();
    const std::uint32_t missing = params.AddNode("Param.Scalar", {0, 0}, "Nope");
    const std::uint32_t typed   = params.AddNode("Param.Scalar", {0, 0}, "BaseColor");
    params.Connect(missing, "Value", OutputId(params), "Opacity");
    params.Connect(typed, "Value", OutputId(params), "OpacityMask");
    const MaterialCode paramCode = GenerateMaterialCode(params);
    CHECK(HasError(paramCode, missing, "unknown parameter"));
    CHECK(HasError(paramCode, typed, "Vector parameter"));
    CHECK(!paramCode.Ok() && paramCode.glsl.empty());

    MaterialGraph stages = MakeDefaultMaterialGraph();
    const std::uint32_t depth = stages.AddNode("Input.PixelDepth", {0, 0});
    stages.Connect(depth, "Depth", OutputId(stages), "WorldPositionOffset");
    CHECK(HasError(GenerateMaterialCode(stages), depth, "world position offset"));
    stages.Connect(depth, "Depth", OutputId(stages), "Emissive"); // fine in the pixel stage
    stages.Disconnect(OutputId(stages), "WorldPositionOffset");
    CHECK(GenerateMaterialCode(stages).Ok());

    MaterialGraph unknown = MakeDefaultMaterialGraph();
    MaterialNode  bogus;
    bogus.id   = unknown.nextId++;
    bogus.type = "Math.Teleport";
    unknown.nodes.push_back(bogus);
    unknown.Disconnect(OutputId(unknown), "Metallic");
    unknown.links.push_back({bogus.id, "Result", OutputId(unknown), "Metallic"});
    CHECK(HasError(GenerateMaterialCode(unknown), bogus.id, "unknown node type"));

    // Component masks.
    MaterialGraph masks = MakeDefaultMaterialGraph();
    const std::uint32_t pos  = masks.AddNode("Input.WorldPosition", {0, 0});
    const std::uint32_t mask = masks.AddNode("Math.Mask", {0, 0}, "xz");
    masks.Connect(pos, "Position", mask, "X");
    masks.Connect(mask, "Result", OutputId(masks), "Emissive");
    const MaterialCode maskCode = GenerateMaterialCode(masks);
    CHECK(maskCode.Ok() && maskCode.glsl.find(").xz") != std::string::npos);
    masks.FindNode(mask)->param = "xw";
    CHECK(HasError(GenerateMaterialCode(masks), mask, "does not exist"));

    // Variants per blend mode.
    MaterialSettings s;
    CHECK(MaterialShaderVariants(s).size() == 5); // vertex, prepass, picking, lit, shadow vertex
    s.blendMode = MaterialBlendMode::Masked;
    CHECK(MaterialShaderVariants(s).size() == 6);
    s.castShadows = false;
    CHECK(MaterialShaderVariants(s).size() == 4);
    s.blendMode = MaterialBlendMode::Additive;
    CHECK(MaterialShaderVariants(s).size() == 2);
    // Uses: only their shaders.
    CHECK(MaterialShaderVariants(s, kMaterialOnSprites) == std::vector({MaterialShader::ParticleSprite, MaterialShader::ParticlePixel}));
    CHECK(MaterialShaderVariants(s, kMaterialOnMeshes | kMaterialOnRibbons | kMaterialOnMeshParticles).size() == 5);
    CHECK(MaterialShaderVariants(s, 0).empty());

    // The particle color multiplies the material's unless the graph reads it.
    MaterialGraph particles = MakeDefaultMaterialGraph();
    CHECK(GenerateMaterialCode(particles).glsl.find("MATERIAL_READS_PARTICLE_COLOR") == std::string::npos);
    const std::uint32_t tint = particles.AddNode("Particle.Color", {0, 0});
    CHECK(GenerateMaterialCode(particles).glsl.find("MATERIAL_READS_PARTICLE_COLOR") == std::string::npos); // not connected
    CHECK(particles.Connect(tint, "RGB", OutputId(particles), "Emissive"));
    CHECK(GenerateMaterialCode(particles).glsl.find("MATERIAL_READS_PARTICLE_COLOR") != std::string::npos);
}

TEST_CASE(Material_EveryNodeCompiles)
{
    // Every palette node feeds the emissive sum (via Length: any width -> float); masked + WPO
    // + shadows cover all opaque templates, a translucent unlit copy the blend template.
    MaterialGraph graph = MakeDefaultMaterialGraph();
    MaterialParameter tex;
    tex.name = "Tex";
    tex.type = MaterialParameterType::Texture;
    graph.parameters.push_back(tex);
    graph.parameters.push_back({.name = "Detail", .type = MaterialParameterType::Switch});
    graph.settings.blendMode       = MaterialBlendMode::Masked;
    graph.settings.maxDisplacement = 1.0f;
    std::uint32_t sum = 0;
    for (const MaterialNodeDesc& desc : MaterialNodeTypes()) {
        if (desc.hidden || desc.category == "Functions") // functions: Material_FunctionsAndSwitches
            continue;
        std::string param;
        if (desc.param == MaterialNodeParam::Parameter)
            param = desc.type == "Param.Scalar"   ? "Roughness"
                    : desc.type == "Param.Vector" ? "BaseColor"
                    : desc.type == "Param.Switch" ? "Detail"
                                                  : "Tex";
        else if (desc.param == MaterialNodeParam::Mask)
            param = "x";
        const std::uint32_t node   = graph.AddNode(desc.type, {0, 0}, param);
        const std::uint32_t length = graph.AddNode("Math.Length", {0, 0});
        CHECK(graph.Connect(node, desc.outputs.front().name, length, "X"));
        if (sum == 0) {
            sum = length;
        } else {
            const std::uint32_t add = graph.AddNode("Math.Add", {0, 0});
            graph.Connect(sum, "Result", add, "A");
            graph.Connect(length, "Result", add, "B");
            sum = add;
        }
    }
    const std::uint32_t out = OutputId(graph);
    graph.Connect(sum, "Result", out, "Emissive");
    graph.Connect(sum, "Result", out, "OpacityMask");
    // World position offset from vertex-safe nodes (time + noise + a texture read at LOD 0).
    const std::uint32_t time  = graph.AddNode("Input.Time", {0, 0});
    const std::uint32_t noise = graph.AddNode("Utility.Noise", {0, 0});
    const std::uint32_t texel = graph.AddNode("Param.Texture", {0, 0}, "Tex");
    const std::uint32_t up    = graph.AddNode("Math.Multiply", {0, 0});
    graph.Connect(time, "Time", noise, "Scale");
    graph.Connect(noise, "Result", up, "A");
    graph.Connect(texel, "RGB", up, "B");
    graph.Connect(up, "Result", out, "WorldPositionOffset");
    const std::uint32_t normal = graph.AddNode("Utility.NormalStrength", {0, 0});
    graph.Connect(normal, "Normal", out, "Normal");

    const MaterialCode code = GenerateMaterialCode(graph);
    for (const MaterialProblem& p : code.problems)
        if (p.error)
            std::fprintf(stderr, "  node %u: %s\n", p.node, p.message.c_str());
    CHECK(code.Ok());
    CHECK(code.worldPositionOffset && code.normal);
    const std::string masked = CompileVariants(graph);
    if (!masked.empty())
        std::fprintf(stderr, "  %s\n", masked.c_str());
    CHECK(masked.empty());

    graph.settings.blendMode    = MaterialBlendMode::Translucent;
    graph.settings.shadingModel = MaterialShadingModel::Unlit;
    graph.settings.twoSided     = true;
    graph.Connect(sum, "Result", out, "Opacity");
    const std::string blend = CompileVariants(graph);
    if (!blend.empty())
        std::fprintf(stderr, "  %s\n", blend.c_str());
    CHECK(blend.empty());
    graph.settings.blendMode    = MaterialBlendMode::Additive;
    graph.settings.shadingModel = MaterialShadingModel::Lit;
    CHECK(CompileVariants(graph).empty());

    // A compile error comes back as a log, not a crash.
    ShaderCompileOptions options;
    options.virtualFiles.push_back({"material.generated.glsl", "this is not glsl"});
    options.defines = {{"CUSTOM_MATERIAL", "1"}, {"MATERIAL_BLEND_MODE", "0"}};
    const ShaderCompileResult broken = CompileEngineShader(ShaderStage::Fragment, "mesh.frag", options);
    CHECK(!broken.Ok() && !broken.log.empty());
    CHECK(ShaderSourceHash() != 0 && ShaderSourceHash() == ShaderSourceHash());

    // Shader text from a project includes only the engine's shader sources, and a file that includes itself ends.
    const fs::path dir = MaterialTempDir("shader_includes");
    std::ofstream(dir / "private.txt") << "#error secret\n";
    const auto compile = [&](const std::string& include) {
        ShaderCompileOptions own;
        own.virtualFiles.push_back({"loop.glsl", "#include \"loop.glsl\"\n"});
        const std::string text = "#version 460\n#include \"" + include + "\"\nlayout(local_size_x = 1) in;\nvoid main() {}\n";
        return CompileGlsl(ShaderStage::Compute, {"generated.comp", text}, own);
    };
    const ShaderCompileResult outside = compile(PathToUtf8(dir / "private.txt"));
    CHECK(!outside.Ok() && outside.log.find("secret") == std::string::npos);
    CHECK(!compile("loop.glsl").Ok());
    CHECK(compile("engine_shared.h").Ok());
}

TEST_CASE(Material_OverridesFilesNodesAndTemplate)
{
    const fs::path dir = MaterialTempDir("material_overrides");
    fs::create_directories(dir / "Scenes");
    // Scene files: material paths relative to the scene, parameters kept; undo snapshots.
    {
        Scene        scene;
        const Entity e = scene.CreateEntity("Mesh");
        scene.GetRegistry().Emplace<MaterialOverrides>(
            e, MaterialOverrides{.materials  = {PathToUtf8(dir / "Materials" / "A.umat"), ""},
                                 .parameters = {{"Glow", glm::vec4(2.0f, 0.0f, 0.0f, 0.0f), -1},
                                                {"Tint", glm::vec4(1.0f, 0.5f, 0.0f, 1.0f), 1}}});
        const fs::path file = dir / "Scenes" / "S.scene.json";
        SaveSceneFile(file, scene, nullptr);
        std::ifstream     in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text.find("../Materials/A.umat") != std::string::npos);
        Scene loaded;
        CHECK(LoadSceneFile(file, loaded, nullptr).empty());
        bool found = false;
        loaded.GetRegistry().ViewOf<MaterialOverrides>().Each([&](Entity, const MaterialOverrides& m) {
            // Paths compared normalized (Windows: the loaded path uses other separators).
            const MaterialOverrides& original = scene.GetRegistry().Get<MaterialOverrides>(e);
            found = m.parameters == original.parameters && m.materials.size() == original.materials.size();
            for (std::size_t i = 0; found && i < m.materials.size(); ++i)
                found = PathFromUtf8(m.materials[i]).lexically_normal() == PathFromUtf8(original.materials[i]).lexically_normal();
        });
        CHECK(found);
        const std::string before = SnapshotEntityState(scene, e);
        scene.GetRegistry().Remove<MaterialOverrides>(e);
        ApplyEntityState(scene, e, before);
        CHECK(scene.GetRegistry().Has<MaterialOverrides>(e));
    }

    // Blueprint nodes reach every mesh below the target.
    {
        using namespace BlueprintTest;
        Runner     r;
        Graph      b;
        const auto begin  = b.Node("Event.BeginPlay");
        const auto scalar = b.Node("Material.SetScalar");
        b.Set(scalar, "Name", std::string("Glow"));
        b.Set(scalar, "Value", 3.0f);
        const auto vector = b.Node("Material.SetVector");
        b.Set(vector, "Name", std::string("Tint"));
        b.Set(vector, "Color", glm::vec3(1.0f, 0.0f, 0.0f));
        b.Set(vector, "Submesh", std::int32_t{0});
        const auto set = b.Node("Material.Set");
        b.Set(set, "Material", PathToUtf8(dir / "Materials" / "B.uminst"));
        const auto wrong = b.Node("Material.Set");
        b.Set(wrong, "Material", std::string("Textures/x.png"));
        b.Link(begin, "Out", scalar, "In");
        b.Link(scalar, "Then", vector, "In");
        b.Link(vector, "Then", set, "In");
        b.Link(set, "Then", wrong, "In");
        CHECK(b.Valid());
        const Entity holder = r.Add("Holder", "materials.ugraph", b.g);
        const Entity mesh   = r.scene.CreateEntity("Mesh", holder);
        r.scene.GetRegistry().Emplace<MeshRenderer>(mesh, MeshRenderer{});
        r.scripts.Begin(r.scene);
        r.Run(0.1f);
        CHECK(r.scripts.Stats().errors >= 1); // the png is no material
        const MaterialOverrides* o = r.scene.GetRegistry().TryGet<MaterialOverrides>(mesh);
        CHECK(o != nullptr);
        if (o) {
            CHECK(o->parameters.size() == 2);
            CHECK(o->parameters[0].name == "Glow" && o->parameters[0].value.x == 3.0f && o->parameters[0].submesh == -1);
            CHECK(o->parameters[1].value == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f) && o->parameters[1].submesh == 0);
            CHECK(o->materials.size() == 1 && o->materials[0].ends_with("B.uminst"));
        }
        CHECK(!r.scene.GetRegistry().Has<MaterialOverrides>(holder)); // no mesh: untouched

        Runner     c;
        Graph      g;
        const auto start = g.Node("Event.BeginPlay");
        const auto clear = g.Node("Material.ClearParameters");
        g.Link(start, "Out", clear, "In");
        const Entity owner = c.Add("Owner", "clear.ugraph", g.g);
        c.scene.GetRegistry().Emplace<MeshRenderer>(owner, MeshRenderer{});
        c.scene.GetRegistry().Emplace<MaterialOverrides>(owner, MaterialOverrides{.materials = {"x.umat"}, .parameters = {{"Glow", glm::vec4(1.0f), -1}}});
        c.scripts.Begin(c.scene);
        c.Run(0.1f);
        CHECK(c.scene.GetRegistry().Get<MaterialOverrides>(owner).parameters.empty());
        CHECK(c.scene.GetRegistry().Get<MaterialOverrides>(owner).materials.size() == 1);
    }

    // The Basic template's example material and instance.
    const fs::path materials = TemplateDirectory() / "Basic" / "Content" / "Materials";
    const auto     pulse     = LoadMaterialGraph(materials / "Pulse.umat");
    CHECK(pulse.has_value());
    if (pulse) {
        CHECK(GenerateMaterialCode(*pulse).Ok());
        CHECK(CompileVariants(*pulse).empty());
    }
    const auto warm = LoadMaterialInstance(materials / "Pulse_Warm.uminst");
    CHECK(warm && fs::exists(PathFromUtf8(warm->parent)));
    if (pulse && warm) {
        const std::vector<MaterialParameter> resolved = ResolveMaterialParameters(*pulse, warm->overrides);
        CHECK(std::any_of(resolved.begin(), resolved.end(), [](const MaterialParameter& p) {
            return p.name == "BaseColor" && p.value == glm::vec4(1.0f, 0.45f, 0.1f, 1.0f);
        }));
    }
}

// Shader cache files carry length and checksum: a file cut short (crash, full disk) or a plain
// SPIR-V file of the old format is a cache miss, not SPIR-V for the pipeline. Writers on several
// threads use their own temporaries, so readers only ever see whole files.
TEST_CASE(Material_ShaderCacheFiles)
{
    const fs::path dir = fs::temp_directory_path() / "ungine_shader_cache_files";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    std::vector<std::uint32_t> spirv(300);
    for (std::size_t i = 0; i < spirv.size(); ++i)
        spirv[i] = static_cast<std::uint32_t>(i * 2654435761u);
    spirv[0] = 0x07230203u;
    const fs::path file = dir / "a.spv";
    CHECK(WriteSpirvCacheFile(file, spirv));
    std::vector<std::uint32_t> read;
    CHECK(ReadSpirvCacheFile(file, read) && read == spirv);

    const auto bytes = [&] {
        std::ifstream in(file, std::ios::binary);
        return std::vector<char>(std::istreambuf_iterator<char>(in), {});
    }();
    const auto write = [&](const std::vector<char>& b) {
        std::ofstream(file, std::ios::binary | std::ios::trunc).write(b.data(), static_cast<std::streamsize>(b.size()));
    };
    write(std::vector<char>(bytes.begin(), bytes.end() - 64)); // truncated
    CHECK(!ReadSpirvCacheFile(file, read) && read.empty());
    std::vector<char> flipped = bytes; // a damaged word
    flipped[flipped.size() / 2] ^= 0x10;
    write(flipped);
    CHECK(!ReadSpirvCacheFile(file, read));
    write(std::vector<char>(reinterpret_cast<const char*>(spirv.data()), reinterpret_cast<const char*>(spirv.data() + 100)));
    CHECK(!ReadSpirvCacheFile(file, read)); // headerless (old format, or cut SPIR-V)

    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t)
        writers.emplace_back([&] {
            for (int i = 0; i < 25; ++i)
                (void)WriteSpirvCacheFile(file, spirv);
        });
    for (std::thread& w : writers)
        w.join();
    CHECK(ReadSpirvCacheFile(file, read) && read == spirv);
    std::size_t leftovers = 0;
    for (const auto& entry : fs::directory_iterator(dir))
        leftovers += entry.path().extension() == ".tmp" ? 1u : 0u;
    CHECK(leftovers == 0);
    fs::remove_all(dir, ec);
}

// Material functions: a graph used as a node, nested, with defaults, values and links from the
// caller; problems inside show at the call. Static switches compile only the branch taken.
TEST_CASE(Material_FunctionsAndSwitches)
{
    const fs::path dir   = MaterialTempDir("material_functions");
    const fs::path tint  = dir / "Functions" / "Tint.umatfn";
    const fs::path layer = dir / "Functions" / "Layer.umatfn";
    CHECK(IsMaterialFunctionFile(tint) && !IsMaterialFile(tint) && !IsMaterialInstanceFile(tint));

    // Tint: Result = Color * Strength.
    CHECK(SaveMaterialGraph(tint, MakeDefaultMaterialFunction()));
    CHECK(GenerateMaterialCode(MakeDefaultMaterialFunction()).Ok()); // previews itself
    CHECK(CompileVariants(MakeDefaultMaterialFunction()).empty());

    // Layer: calls Tint, a noise (default: world position) and a texture; two outputs.
    MaterialGraph fn = MakeDefaultMaterialFunction();
    fn.nodes.clear(), fn.links.clear();
    (void)fn.AddNode(kMaterialOutputNode, {600.0f, 0.0f});
    const std::uint32_t position = fn.AddNode("Function.InputVector3", {0.0f, 100.0f}, "Position");
    const std::uint32_t color    = fn.AddNode("Function.InputVector3", {0.0f, 0.0f}, "Color");
    const std::uint32_t world    = fn.AddNode("Input.WorldPosition", {-200.0f, 100.0f});
    const std::uint32_t noise    = fn.AddNode("Utility.Noise", {200.0f, 100.0f});
    const std::uint32_t inner    = fn.AddNode(kMaterialFunctionCallNode, {300.0f, 0.0f}, PathToUtf8(tint));
    const std::uint32_t texel    = fn.AddNode("Texture.Sample", {200.0f, 300.0f}, PathToUtf8(dir / "Rust.png"));
    const std::uint32_t outColor = fn.AddNode(kMaterialFunctionOutputNode, {500.0f, 0.0f}, "Tinted");
    const std::uint32_t outMask  = fn.AddNode(kMaterialFunctionOutputNode, {500.0f, 100.0f}, "Mask");
    CHECK(fn.Connect(world, "Position", position, kMaterialFunctionDefaultPin));
    CHECK(fn.Connect(position, "Value", noise, "Position"));
    CHECK(fn.Connect(color, "Value", inner, "Color"));
    CHECK(fn.Connect(noise, "Result", inner, "Strength"));
    CHECK(fn.Connect(inner, "Result", outColor, "Value"));
    CHECK(fn.Connect(texel, "R", outMask, "Value"));
    CHECK(SaveMaterialGraph(layer, fn));
    CHECK(CompileVariants(fn).empty()); // nothing on the preview: shows the first output

    const MaterialNodeDesc pins = MaterialFunctionDesc(PathToUtf8(layer), &fn);
    CHECK(pins.title == "Layer.umatfn" && pins.inputs.size() == 2 && pins.outputs.size() == 2);
    if (pins.inputs.size() == 2 && pins.outputs.size() == 2)
        CHECK(pins.inputs[0].name == "Color" && pins.inputs[0].width == 3 && pins.inputs[1].name == "Position" &&
              !pins.inputs[1].implicit.empty() && pins.outputs[0].name == "Tinted" && pins.outputs[1].name == "Mask");

    // A material calling Layer twice: once with a value, once with a link.
    const fs::path file  = dir / "Materials" / "Wall.umat";
    MaterialGraph  graph = MakeDefaultMaterialGraph();
    const std::uint32_t out   = OutputId(graph);
    const std::uint32_t first = graph.AddNode(kMaterialFunctionCallNode, {200.0f, 300.0f}, PathToUtf8(layer));
    graph.SetInputValue(*graph.FindNode(first), "Color", glm::vec4(0.25f, 0.5f, 0.75f, 0.0f));
    const std::uint32_t second = graph.AddNode(kMaterialFunctionCallNode, {200.0f, 500.0f}, PathToUtf8(layer));
    const std::uint32_t red    = graph.AddNode("Constant3", {0.0f, 500.0f});
    graph.FindNode(red)->value = glm::vec4(0.125f, 0.0f, 0.0f, 0.0f);
    CHECK(graph.Connect(red, "Value", second, "Color"));
    CHECK(graph.Connect(first, "Tinted", out, "BaseColor") && graph.Connect(second, "Tinted", out, "Emissive"));
    CHECK(graph.Connect(second, "Mask", out, "AmbientOcclusion"));
    CHECK(SaveMaterialGraph(file, graph));
    const std::string text = MaterialGraphToJson(graph, file.parent_path());
    CHECK(text.find("\"../Functions/Layer.umatfn\"") != std::string::npos); // relative, like textures
    const auto loaded = LoadMaterialGraph(file);
    CHECK(loaded && *loaded == graph);

    const MaterialCode code = GenerateMaterialCode(graph);
    CHECK(code.Ok());
    CHECK(code.glsl.find("vec3(0.25, 0.5, 0.75)") != std::string::npos && code.glsl.find("vec3(0.125, 0.0, 0.0)") != std::string::npos);
    CHECK(std::ranges::count(code.slots, MaterialSlotKind::Texture, &MaterialSlot::kind) == 1); // only the second's mask is read
    CHECK(GenerateMaterialCode(graph).hash == code.hash);
    const std::string failure = CompileVariants(graph);
    if (!failure.empty())
        std::fprintf(stderr, "  %s\n", failure.c_str());
    CHECK(failure.empty());

    // Problems: at the call, with the function's name.
    MaterialGraph broken = graph;
    broken.FindNode(first)->param = PathToUtf8(dir / "Missing.umatfn");
    CHECK(HasError(GenerateMaterialCode(broken), first, "cannot be loaded"));
    broken = graph;
    broken.links.push_back({first, "Gone", out, "Roughness"});
    std::erase_if(broken.links, [&](const MaterialLink& l) { return l.toPin == "Roughness" && l.fromPin != "Gone"; });
    CHECK(HasError(GenerateMaterialCode(broken), first, "has no output 'Gone'"));
    const auto with = [&](const MaterialGraph& function) { // `function` instead of every file
        return GenerateMaterialCode(graph, [&](const std::string&, std::string*) { return std::make_shared<const MaterialGraph>(function); });
    };
    CHECK(HasError(with(fn), first, "calls itself"));
    MaterialGraph bad = MakeDefaultMaterialFunction();
    for (MaterialNode& n : bad.nodes) { // the pins the material uses, but adding vec3 + vec2 inside
        if (n.type == kMaterialFunctionOutputNode)
            n.param = "Tinted";
        else if (n.param == "Strength")
            n.type = "Function.InputVector2";
    }
    CHECK(HasError(with(bad), first, "in 'Layer.umatfn': Multiply: "));
    (void)bad.AddNode("Param.Scalar", {0.0f, 0.0f}, "Roughness");
    CHECK(HasError(with(bad), first, "uses the parameter 'Roughness'"));
    MaterialGraph twice = MakeDefaultMaterialFunction();
    const std::uint32_t copy = twice.AddNode("Function.InputScalar", {0.0f, 0.0f}, "Color");
    CHECK(HasError(GenerateMaterialCode(twice), copy, "is taken"));

    // Static switch: only the branch taken is code, no parameter slot; an instance flips it.
    MaterialGraph switched = MakeDefaultMaterialGraph();
    switched.parameters.push_back({.name = "Wet", .type = MaterialParameterType::Switch});
    const std::uint32_t wet = switched.AddNode("Param.Switch", {200.0f, 300.0f}, "Wet");
    const std::uint32_t sampled = switched.AddNode("Texture.Sample", {0.0f, 300.0f}, PathToUtf8(dir / "Puddle.png"));
    CHECK(switched.Connect(sampled, "R", wet, "True"));
    CHECK(switched.Connect(wet, "Result", OutputId(switched), "Metallic"));
    const MaterialCode dry = GenerateMaterialCode(switched);
    CHECK(dry.Ok() && dry.slots.size() == 4 && dry.glsl.find("MaterialTexture") == std::string::npos);
    switched.parameters = ResolveMaterialParameters(switched, {{"Wet", MaterialParameterType::Switch, glm::vec4(1.0f), {}}});
    const MaterialCode soaked = GenerateMaterialCode(switched);
    CHECK(soaked.Ok() && soaked.slots.size() == 5 && soaked.glsl.find("MaterialTexture(") != std::string::npos);
    CHECK(soaked.hash != dry.hash);
    const auto reread = ParseMaterialGraph(MaterialGraphToJson(switched, dir), dir);
    CHECK(reread && *reread == switched);
}
