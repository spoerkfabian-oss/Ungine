// Cooked builds (CPU): the pak format and the virtual file system, cooked models, cooking a
// project into a pak that a "packaged game" reads, save game versioning and the user's options.
#include "BlueprintTestUtil.h"
#include "Test.h"

#include "Engine/Particles/ParticleEffect.h"

#include "Engine/Animation/AnimGraph.h"
#include "Engine/Assets/AssetPaths.h"
#include "Engine/Assets/ContentCooker.h"
#include "Engine/Assets/GltfLoader.h"
#include "Engine/Assets/Primitives.h"
#include "Engine/Assets/TextureCooker.h"
#include "Engine/Audio/Sound.h"
#include "Engine/Audio/SoundCue.h"
#include "Engine/Core/FileSystem.h"
#include "Engine/Core/GameOptions.h"
#include "Engine/Core/Input.h"
#include "Engine/Core/Platform.h"
#include "Engine/Assets/Packaging.h"
#include "Engine/Core/Project.h"
#include "Engine/Material/MaterialGraph.h"
#include "Engine/Physics/PhysicsMaterial.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Prefab.h"
#include "Engine/Scene/SceneSerializer.h"
#include "Engine/Script/ScriptRegistry.h"
#include "Engine/Terrain/TerrainData.h"

#include "../apps/player/OptionsMenu.h"

#include <nlohmann/json.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <vector>

using namespace Engine;
namespace fs = std::filesystem;

namespace {

fs::path TempDir(const char* name)
{
    const fs::path dir = fs::temp_directory_path() / std::format("ungine_{}_{}", name, std::random_device{}());
    fs::create_directories(dir);
    return dir;
}

std::vector<std::byte> Bytes(std::string_view text)
{
    const auto* p = reinterpret_cast<const std::byte*>(text.data());
    return {p, p + text.size()};
}

void WriteBytes(const fs::path& file, std::span<const std::byte> bytes)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<std::byte> ReadAll(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    const std::string s{std::istreambuf_iterator<char>(in), {}};
    return Bytes(s);
}

std::vector<std::byte> SolidPng(std::uint8_t r, std::uint8_t g, std::uint8_t b, int size = 16)
{
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(size * size * 4));
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i]     = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = 255;
    }
    std::vector<std::byte> png;
    stbi_write_png_to_func(
        [](void* context, void* data, int n) {
            auto* out = static_cast<std::vector<std::byte>*>(context);
            out->insert(out->end(), static_cast<std::byte*>(data), static_cast<std::byte*>(data) + n);
        },
        &png, size, size, 4, rgba.data(), size * 4);
    return png;
}

// A triangle .gltf with an external buffer and an external base color texture "tex.png".
void WriteTexturedTriangle(const fs::path& dir)
{
    const float         data[]    = {0, 0, 0, 1, 0, 0, 0, 1, 0, /*uv*/ 0, 0, 1, 0, 0, 1};
    const std::uint16_t indices[] = {0, 1, 2};
    std::vector<std::byte> bin(sizeof(data) + sizeof(indices));
    std::memcpy(bin.data(), data, sizeof(data));
    std::memcpy(bin.data() + sizeof(data), indices, sizeof(indices));
    WriteBytes(dir / "tri.bin", bin);
    WriteBytes(dir / "tex.png", SolidPng(200, 40, 40));
    std::ofstream(dir / "tri.gltf") << R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": "Tri"}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1}, "indices": 2, "material": 0}]}],
  "materials": [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
  "textures": [{"source": 0}], "images": [{"uri": "tex.png"}],
  "buffers": [{"byteLength": 66, "uri": "tri.bin"}],
  "bufferViews": [{"buffer": 0, "byteLength": 36}, {"buffer": 0, "byteOffset": 36, "byteLength": 24}, {"buffer": 0, "byteOffset": 60, "byteLength": 6}],
  "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
                {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC2"},
                {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"}]})";
}

template <class T>
bool SameBytes(const std::vector<T>& a, const std::vector<T>& b)
{
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

bool SameModel(const ModelData& a, const ModelData& b)
{
    bool same = a.name == b.name && SameBytes(a.vertices, b.vertices) && SameBytes(a.indices, b.indices) && SameBytes(a.clusters, b.clusters) &&
                SameBytes(a.skinInfluences, b.skinInfluences) && a.textures.size() == b.textures.size() &&
                a.materials.size() == b.materials.size() && a.meshes.size() == b.meshes.size() &&
                a.nodes.size() == b.nodes.size() && a.skins.size() == b.skins.size() &&
                a.animations.size() == b.animations.size() && a.boundsMin == b.boundsMin && a.boundsMax == b.boundsMax;
    for (std::size_t i = 0; same && i < a.textures.size(); ++i)
        same = a.textures[i].name == b.textures[i].name && a.textures[i].kind == b.textures[i].kind &&
               a.textures[i].file == b.textures[i].file && a.textures[i].encoded == b.textures[i].encoded &&
               a.textures[i].hash == b.textures[i].hash;
    for (std::size_t i = 0; same && i < a.materials.size(); ++i) {
        const MaterialData &x = a.materials[i], &y = b.materials[i];
        same = x.name == y.name && x.baseColorFactor == y.baseColorFactor && x.emissiveFactor == y.emissiveFactor &&
               x.metallic == y.metallic && x.roughness == y.roughness && x.alphaMask == y.alphaMask &&
               x.alphaBlend == y.alphaBlend && x.doubleSided == y.doubleSided && x.baseColorTexture == y.baseColorTexture &&
               x.normalTexture == y.normalTexture && x.metallicRoughnessTexture == y.metallicRoughnessTexture;
    }
    for (std::size_t i = 0; same && i < a.meshes.size(); ++i)
        same = a.meshes[i].name == b.meshes[i].name && SameBytes(a.meshes[i].submeshes, b.meshes[i].submeshes);
    for (std::size_t i = 0; same && i < a.nodes.size(); ++i) {
        const ModelNode &x = a.nodes[i], &y = b.nodes[i];
        same = x.name == y.name && x.local == y.local && x.mesh == y.mesh && x.parent == y.parent && x.skin == y.skin &&
               x.light.has_value() == y.light.has_value();
    }
    for (std::size_t i = 0; same && i < a.skins.size(); ++i)
        same = a.skins[i].name == b.skins[i].name && a.skins[i].skeletonRoot == b.skins[i].skeletonRoot &&
               SameBytes(a.skins[i].joints, b.skins[i].joints);
    for (std::size_t i = 0; same && i < a.animations.size(); ++i) {
        const AnimationClip &x = a.animations[i], &y = b.animations[i];
        same = x.name == y.name && x.duration == y.duration && x.tracks.size() == y.tracks.size();
        for (std::size_t t = 0; same && t < x.tracks.size(); ++t)
            same = x.tracks[t].node == y.tracks[t].node && x.tracks[t].path == y.tracks[t].path &&
                   x.tracks[t].interpolation == y.tracks[t].interpolation && x.tracks[t].times == y.tracks[t].times &&
                   SameBytes(x.tracks[t].values, y.tracks[t].values);
    }
    return same;
}

} // namespace

TEST_CASE(Pak_WriteReadMountAndCorruption)
{
    const fs::path dir = TempDir("pak");
    const fs::path pakFile = dir / "Content.upak";
    {
        PakWriter writer(pakFile);
        writer.Add("Content/a.txt", Bytes("hello"));
        writer.Add("Content/Sub/b.bin", Bytes("binary data"));
        writer.Add(std::string(kCookedPrefix) + "things/x", Bytes("cooked"));
        bool duplicate = false;
        try {
            writer.Add("Content/a.txt", Bytes("again"));
        } catch (const std::invalid_argument&) {
            duplicate = true;
        }
        CHECK(duplicate);
        writer.Finish();
    }
    {
        PakWriter unfinished(dir / "Broken.upak"); // dropped without Finish: no file left behind
        unfinished.Add("x", Bytes("y"));
    }
    CHECK(!fs::exists(dir / "Broken.upak"));

    const auto pak = PakFile::Open(pakFile);
    CHECK(pak->Entries().size() == 3 && pak->Find("Content/a.txt") && !pak->Find("Content/missing"));
    CHECK(pak->Read(*pak->Find("Content/Sub/b.bin")) == Bytes("binary data"));

    // Mounted at a root: files below it come from the pak, the disk still works around it.
    const fs::path root = dir / "Game";
    WriteBytes(root / "Content" / "disk.txt", Bytes("on disk"));
    CHECK(!Vfs::Mounted());
    Vfs::Mount(pak, root);
    CHECK(Vfs::Mounted());
    CHECK(Vfs::Read(root / "Content" / "a.txt") == Bytes("hello"));
    CHECK(Vfs::Read(root / "Content" / ".." / "Content" / "Sub" / "b.bin") == Bytes("binary data"));
    CHECK(Vfs::Read(root / "Content" / "disk.txt") == Bytes("on disk"));
    CHECK(!Vfs::Read(root / "Content" / "missing.txt"));
    CHECK(Vfs::Exists(root / "Content" / "a.txt") && Vfs::IsPacked(root / "Content" / "a.txt") &&
          !Vfs::IsPacked(root / "Content" / "disk.txt"));
    const auto location = Vfs::Locate(root / "Content" / "a.txt");
    CHECK(location && location->packed && location->size == 5 && location->file == pak->File());
    CHECK(Vfs::ModifiedTime(root / "Content" / "a.txt") != fs::file_time_type::min());
    const std::vector<fs::path> direct = Vfs::ListFiles(root / "Content", false);
    const std::vector<fs::path> all    = Vfs::ListFiles(root / "Content", true);
    CHECK(direct.size() == 2 && all.size() == 3); // a.txt + disk.txt; + Sub/b.bin
    CHECK(Vfs::ReadCooked("things/x") == Bytes("cooked") && !Vfs::ReadCooked("things/y"));
    CHECK(Vfs::ReadCookedFor(root / "Content" / "a.txt", "none") == std::nullopt);
    CHECK(!Vfs::Exists(root / ":cooked" / "things" / "x")); // cooked data is not a file
    Vfs::UnmountAll();
    CHECK(!Vfs::Read(root / "Content" / "a.txt"));

    // Corruption: a changed entry fails its hash check, a changed index the whole pak.
    std::vector<std::byte> bytes = ReadAll(pakFile);
    const PakEntryInfo     entry = *pak->Find("Content/a.txt");
    bytes[entry.offset] ^= std::byte{0x20};
    WriteBytes(dir / "Corrupt.upak", bytes);
    const auto corrupt = PakFile::Open(dir / "Corrupt.upak");
    bool       mismatch = false;
    try {
        (void)corrupt->Read(*corrupt->Find("Content/a.txt"));
    } catch (const std::runtime_error& e) {
        mismatch = std::string(e.what()).find("corrupt") != std::string::npos;
    }
    CHECK(mismatch);
    CHECK(corrupt->Read(*corrupt->Find("Content/Sub/b.bin")) == Bytes("binary data"));
    bytes = ReadAll(pakFile);
    bytes[bytes.size() - 3] ^= std::byte{0x01}; // inside the index
    WriteBytes(dir / "BadIndex.upak", bytes);
    bool rejected = false;
    try {
        (void)PakFile::Open(dir / "BadIndex.upak");
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    CHECK(rejected);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Entry paths must stay below their mount root: a crafted pak with "..", absolute or drive paths is
// refused when opened (otherwise ListFiles/Read would reach files outside the game folder), and the
// writer never produces such entries.
TEST_CASE(Pak_RejectsEscapingEntryPaths)
{
    const fs::path dir = TempDir("pak_escape");
    {
        PakWriter writer(dir / "Good.upak");
        for (const char* bad : {"../outside.txt", "Content/../../x", "/abs/x", "C:/x", "Content\\x", "Content//x",
                                "Content/./x", "Content/", "", ":cooked/../x"}) {
            bool refused = false;
            try {
                writer.Add(bad, Bytes("x"));
            } catch (const std::invalid_argument&) {
                refused = true;
            }
            CHECK(refused);
        }
        writer.Add("Content/aa/bb/outside.txt", Bytes("inside"));
        writer.Finish();
    }
    // Same length, so only the index bytes change; the index hash is recomputed like a crafted pak would.
    std::vector<std::byte> bytes   = ReadAll(dir / "Good.upak");
    const std::string      inside  = "Content/aa/bb/outside.txt";
    const std::string      escaped = "Content/../../outside.txt";
    std::uint64_t          indexOffset = 0, indexSize = 0;
    std::memcpy(&indexOffset, bytes.data() + 16, sizeof(indexOffset));
    std::memcpy(&indexSize, bytes.data() + 24, sizeof(indexSize));
    const std::string all(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const std::size_t at = all.find(inside, static_cast<std::size_t>(indexOffset));
    CHECK(at != std::string::npos);
    std::memcpy(bytes.data() + at, escaped.data(), escaped.size());
    const std::uint64_t hash =
        Fnv1a64(std::span<const std::byte>(bytes.data() + indexOffset, static_cast<std::size_t>(indexSize)));
    std::memcpy(bytes.data() + 32, &hash, sizeof(hash));
    WriteBytes(dir / "Evil.upak", bytes);
    WriteBytes(dir / "Game" / "outside.txt", Bytes("secret")); // where the escaped entry points to

    bool refused = false;
    try {
        const auto evil = PakFile::Open(dir / "Evil.upak");
        Vfs::Mount(evil, dir / "Game" / "Root"); // only reached without the check
        for (const fs::path& file : Vfs::ListFiles(dir / "Game" / "Root" / "Content", true))
            CHECK(Vfs::Read(file) != Bytes("secret"));
        Vfs::UnmountAll();
    } catch (const std::runtime_error& e) {
        refused = std::string(e.what()).find("invalid entry path") != std::string::npos;
    }
    CHECK(refused);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Version 2: zstd where it pays off (never for PakCompression::None), digests checked before
// decompressing, an implausible size refused on open, deleted entries hiding older mounts, and
// version 1 paks still readable.
TEST_CASE(Pak_CompressionDeletedEntriesAndVersion1)
{
    const fs::path dir = TempDir("pak_v2");
    std::mt19937             random(7);
    std::string              repetitive(20000, ' '); // four letters: compresses well, below the ratio limit
    for (char& ch : repetitive)
        ch = "acgt"[random() % 4];
    std::vector<std::byte> noise(4096);
    for (std::byte& b : noise)
        b = static_cast<std::byte>(random());
    {
        PakWriter writer(dir / "Base.upak");
        writer.Add("Content/big.txt", Bytes(repetitive));
        writer.Add("Content/noise.bin", noise);
        writer.Add("Content/raw.txt", Bytes(repetitive), PakCompression::None);
        writer.Add("Content/zeros.bin", std::vector<std::byte>(1 << 20)); // beyond 1:1024: stored raw
        writer.Add("Content/old.txt", Bytes("old"));
        writer.Add(":cooked/models/Content/old.glb", Bytes("cooked old"));
        writer.Finish();
    }
    {
        const auto pak = PakFile::Open(dir / "Base.upak");
        const PakEntryInfo* big = pak->Find("Content/big.txt");
        CHECK(big && big->Compressed() && big->storedSize * 2 < big->size && big->size == repetitive.size());
        CHECK(!pak->Find("Content/zeros.bin")->Compressed());
        CHECK(big && pak->Read(*big) == Bytes(repetitive));
        CHECK(!pak->Find("Content/noise.bin")->Compressed() && !pak->Find("Content/raw.txt")->Compressed());
        CHECK(pak->Read(*pak->Find("Content/noise.bin")) == noise);
        CHECK(pak->Version() == kPakVersion && !pak->Signed());
    }

    // A flipped byte inside the compressed entry: the digest catches it before zstd sees it.
    std::vector<std::byte> bytes = ReadAll(dir / "Base.upak");
    {
        const auto pak = PakFile::Open(dir / "Base.upak");
        std::vector<std::byte> broken = bytes;
        broken[static_cast<std::size_t>(pak->Find("Content/big.txt")->offset) + 5] ^= std::byte{0x40};
        WriteBytes(dir / "Broken.upak", broken);
        const auto brokenPak = PakFile::Open(dir / "Broken.upak");
        bool       caught    = false;
        try {
            (void)brokenPak->Read(*brokenPak->Find("Content/big.txt"));
        } catch (const std::runtime_error& e) {
            caught = std::string(e.what()).find("corrupt") != std::string::npos;
        }
        CHECK(caught);
    }
    // An index claiming a huge decompressed size is refused on open (no allocation of that size).
    {
        std::uint64_t indexOffset = 0, indexSize = 0;
        std::memcpy(&indexOffset, bytes.data() + 16, sizeof(indexOffset));
        std::memcpy(&indexSize, bytes.data() + 24, sizeof(indexSize));
        const std::string all(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const std::size_t at = all.find("Content/big.txt", static_cast<std::size_t>(indexOffset));
        CHECK(at != std::string::npos);
        std::vector<std::byte> bomb = bytes;
        const std::uint64_t    huge = std::uint64_t{1} << 40;
        std::memcpy(bomb.data() + at + 15 + 16, &huge, sizeof(huge)); // path, offset, storedSize, then size
        const std::uint64_t hash = Fnv1a64(std::span<const std::byte>(bomb.data() + indexOffset, static_cast<std::size_t>(indexSize)));
        std::memcpy(bomb.data() + 32, &hash, sizeof(hash));
        WriteBytes(dir / "Bomb.upak", bomb);
        bool refused = false;
        try {
            (void)PakFile::Open(dir / "Bomb.upak");
        } catch (const std::runtime_error& e) {
            refused = std::string(e.what()).find("implausible size") != std::string::npos;
        }
        CHECK(refused);
    }

    // A patch: a changed file, a new one and two deletions hide the base's entries.
    {
        PakWriter writer(dir / "Patch.upak");
        writer.Add("Content/big.txt", Bytes("patched"));
        writer.Add("Content/new.txt", Bytes("new"));
        writer.AddDeleted("Content/old.txt");
        writer.AddDeleted(":cooked/models/Content/old.glb");
        writer.Finish();
    }
    const fs::path root = dir / "Game";
    fs::create_directories(root / "Content");
    WriteBytes(root / "Content" / "old.txt", Bytes("loose")); // a deleted entry hides the disk file too
    Vfs::Mount(PakFile::Open(dir / "Base.upak"), root);
    Vfs::Mount(PakFile::Open(dir / "Patch.upak"), root);
    CHECK(Vfs::Read(root / "Content" / "big.txt") == Bytes("patched"));
    CHECK(Vfs::Read(root / "Content" / "new.txt") == Bytes("new"));
    CHECK(Vfs::Read(root / "Content" / "raw.txt") == Bytes(repetitive));
    CHECK(!Vfs::Read(root / "Content" / "old.txt") && !Vfs::Exists(root / "Content" / "old.txt") &&
          !Vfs::Locate(root / "Content" / "old.txt"));
    CHECK(!Vfs::ReadCookedFor(root / "Content" / "old.glb", "models"));
    std::vector<std::string> listed;
    for (const fs::path& file : Vfs::ListFiles(root / "Content", true))
        listed.push_back(PathToUtf8(file.filename()));
    CHECK((listed == std::vector<std::string>{"big.txt", "new.txt", "noise.bin", "raw.txt", "zeros.bin"}));
    const std::optional<Vfs::Location> located = Vfs::Locate(root / "Content" / "raw.txt");
    CHECK(located && located->packed && !located->compressed && located->size == repetitive.size());
    Vfs::UnmountAll();

    // Version 1 (uncompressed, FNV-1a per entry): written by hand like an older engine did.
    {
        const std::vector<std::byte> content = Bytes("version one");
        std::vector<std::byte>       pak(40);
        while (pak.size() % 16)
            pak.push_back(std::byte{0});
        const std::uint64_t offset = pak.size();
        pak.insert(pak.end(), content.begin(), content.end());
        std::vector<std::byte> index;
        const auto put = [&](const auto& value) {
            const auto* p = reinterpret_cast<const std::byte*>(&value);
            index.insert(index.end(), p, p + sizeof(value));
        };
        const std::string path = "Content/v1.txt";
        put(static_cast<std::uint32_t>(path.size()));
        for (const char ch : path)
            index.push_back(static_cast<std::byte>(ch));
        put(offset);
        put(static_cast<std::uint64_t>(content.size()));
        put(Fnv1a64(content));
        const std::uint64_t indexOffset = pak.size(), indexSize = index.size(), indexHash = Fnv1a64(index);
        pak.insert(pak.end(), index.begin(), index.end());
        const std::uint32_t version = 1, count = 1, flags = 0;
        std::memcpy(pak.data(), "UPAK", 4);
        std::memcpy(pak.data() + 4, &version, 4);
        std::memcpy(pak.data() + 8, &count, 4);
        std::memcpy(pak.data() + 12, &flags, 4);
        std::memcpy(pak.data() + 16, &indexOffset, 8);
        std::memcpy(pak.data() + 24, &indexSize, 8);
        std::memcpy(pak.data() + 32, &indexHash, 8);
        WriteBytes(dir / "V1.upak", pak);
        const auto v1 = PakFile::Open(dir / "V1.upak");
        CHECK(v1->Version() == 1 && v1->Find("Content/v1.txt") && v1->Read(*v1->Find("Content/v1.txt")) == content);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Signed paks: the right key opens them, another key / no signature / a changed index is refused;
// a project with a pakPublicKey packages with the key from the key store (or --key file) and only
// mounts paks signed by it.
TEST_CASE(Pak_SigningAndSignedProjects)
{
    const fs::path   dir   = TempDir("pak_signing");
    const PakKeyPair key   = GeneratePakKey();
    const PakKeyPair other = GeneratePakKey();
    CHECK(key.publicKey != other.publicKey && PakKeyFromSeed(key.seed).publicKey == key.publicKey);
    CHECK(ParsePakKeyHex(HexString(key.publicKey)) == std::optional<PakPublicKey>(key.publicKey));
    CHECK(!ParsePakKeyHex("abc") && !ParsePakKeyHex(std::string(64, 'x')));
    {
        PakWriter writer(dir / "Signed.upak");
        writer.Add("Content/a.txt", Bytes("signed content"));
        writer.Finish(&key);
        PakWriter unsigned_(dir / "Unsigned.upak");
        unsigned_.Add("Content/a.txt", Bytes("signed content"));
        unsigned_.Finish();
    }
    const auto refused = [](const fs::path& file, const PakPublicKey* required, std::string_view why) {
        try {
            (void)PakFile::Open(file, required);
        } catch (const std::runtime_error& e) {
            return std::string(e.what()).find(why) != std::string::npos;
        }
        return false;
    };
    const auto pak = PakFile::Open(dir / "Signed.upak", &key.publicKey);
    CHECK(pak->Signed() && pak->SignedBy() == std::optional<PakPublicKey>(key.publicKey));
    CHECK(pak->Read(*pak->Find("Content/a.txt")) == Bytes("signed content"));
    CHECK(PakFile::Open(dir / "Signed.upak")->Signed()); // no key required: still checked, accepted
    CHECK(refused(dir / "Signed.upak", &other.publicKey, "signed by another key"));
    CHECK(refused(dir / "Unsigned.upak", &key.publicKey, "not signed"));
    // A changed index (with a fixed FNV index hash, as an attacker would) breaks the signature.
    {
        std::vector<std::byte> bytes = ReadAll(dir / "Signed.upak");
        std::uint64_t          indexOffset = 0, indexSize = 0;
        std::memcpy(&indexOffset, bytes.data() + 16, sizeof(indexOffset));
        std::memcpy(&indexSize, bytes.data() + 24, sizeof(indexSize));
        bytes[static_cast<std::size_t>(indexOffset + 4)] = static_cast<std::byte>('X'); // "Content/a.txt" -> "Xontent/a.txt"
        const std::uint64_t hash = Fnv1a64(std::span<const std::byte>(bytes.data() + indexOffset, static_cast<std::size_t>(indexSize)));
        std::memcpy(bytes.data() + 32, &hash, sizeof(hash));
        WriteBytes(dir / "Forged.upak", bytes);
        CHECK(refused(dir / "Forged.upak", nullptr, "signature is invalid"));
    }

    // A signed project: packaging needs the private key; the packaged game mounts only its paks.
    std::string            error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir / "Project", "SignedGame", t, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path fakePlayer = dir / "UnginePlayer.bin";
    std::ofstream(fakePlayer) << "player";
    project->settings.pakPublicKey = HexString(key.publicKey);
    CHECK(project->Save());
    CHECK(Project::Load(project->File())->settings.pakPublicKey == HexString(key.publicKey));
    const fs::path keyFile = dir / "build.key";
    std::ofstream(keyFile) << HexString(key.seed) << "\n";
    PackageOptions withKey;
    withKey.keyFile = dir / "missing.key";
    CHECK(!PackageProject(*project, fakePlayer, dir / "NoKey", &error, nullptr, &withKey));
    CHECK(error.find("not on this machine") != std::string::npos && !fs::exists(dir / "NoKey"));
    withKey.keyFile = keyFile;
    CHECK(PackageProject(*project, fakePlayer, dir / "Game", &error, nullptr, &withKey));
    CHECK(PakFile::Open(dir / "Game" / "Content.upak", &key.publicKey)->Signed());
    std::optional<Project> game = Project::Load(dir / "Game" / project->File().filename());
    CHECK(game.has_value() && MountPackagedContent(*game, &error) && Vfs::Mounted());
    Vfs::UnmountAll();
    game->settings.pakPublicKey = HexString(other.publicKey); // a game expecting another key
    CHECK(!MountPackagedContent(*game, &error) && error.find("signed by another key") != std::string::npos && !Vfs::Mounted());
    std::ofstream(keyFile) << HexString(other.seed) << "\n";
    CHECK(!LoadPakSigningKey(project->settings, keyFile, &error) && error.find("another key") != std::string::npos);

    // The key store: CreatePakSigningKey writes the seed below the user config directory.
    Project fresh = *project;
    fresh.settings.pakPublicKey.clear();
    CHECK(CreatePakSigningKey(fresh, &error));
    const std::optional<PakPublicKey> created = ParsePakKeyHex(fresh.settings.pakPublicKey);
    CHECK(created && fs::exists(PakKeyFile(*created)));
    CHECK(LoadPakSigningKey(fresh.settings).has_value());
    std::error_code ec;
    if (created)
        fs::remove(PakKeyFile(*created), ec);
    fs::remove_all(dir, ec);
}

// Patches: only what changed since the packaged build (changed, new and deleted files), nothing when
// nothing changed, numbered in mount order, signed like the base (a foreign patch keeps the whole
// game from mounting), and dropped by the next full packaging.
TEST_CASE(Pak_PatchesAgainstThePackagedGame)
{
    const fs::path         dir = TempDir("pak_patch");
    std::string            error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir / "Project", "PatchGame", t, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    const PakKeyPair key     = GeneratePakKey();
    const fs::path   keyFile = dir / "build.key";
    std::ofstream(keyFile) << HexString(key.seed) << "\n";
    project->settings.pakPublicKey = HexString(key.publicKey);
    CHECK(project->Save());
    PackageOptions options;
    options.keyFile = keyFile;
    const fs::path data = project->ContentDirectory() / "Data";
    WriteBytes(data / "keep.txt", Bytes("keep"));
    WriteBytes(data / "change.txt", Bytes("version 1"));
    WriteBytes(data / "remove.txt", Bytes("remove me"));
    const fs::path fakePlayer = dir / "UnginePlayer.bin";
    std::ofstream(fakePlayer) << "player";
    const fs::path game = dir / "Game";
    CHECK(PackageProject(*project, fakePlayer, game, &error, nullptr, &options));

    fs::path patch;
    CookReport report;
    CHECK(PackagePatch(*project, game, &error, &report, &options, &patch) && patch.empty()); // nothing changed
    CHECK(PakPatches(game).empty());

    WriteBytes(data / "change.txt", Bytes("version 2"));
    WriteBytes(data / "new.txt", Bytes("new"));
    fs::remove(data / "remove.txt");
    CHECK(PackagePatch(*project, game, &error, &report, &options, &patch) && patch == game / "Patch_1.upak");
    std::vector<std::string> kinds;
    for (const CookReport::Entry& e : report.entries)
        kinds.push_back(e.path + ":" + e.kind);
    CHECK((kinds == std::vector<std::string>{"Content/Data/change.txt:changed", "Content/Data/new.txt:changed",
                                             "Content/Data/remove.txt:deleted"}));
    CHECK(PakFile::Open(patch, &key.publicKey)->Entries().size() == 3);

    WriteBytes(data / "change.txt", Bytes("version 3"));
    CHECK(PackagePatch(*project, game, &error, &report, &options, &patch) && patch == game / "Patch_2.upak");
    CHECK(report.entries.size() == 1 && PakPatches(game) == (std::vector<fs::path>{game / "Patch_1.upak", game / "Patch_2.upak"}));

    std::optional<Project> shipped = Project::Load(game / project->File().filename());
    CHECK(shipped && MountPackagedContent(*shipped, &error));
    const fs::path content = shipped->Root() / "Content" / "Data";
    CHECK(Vfs::Read(content / "change.txt") == Bytes("version 3"));
    CHECK(Vfs::Read(content / "keep.txt") == Bytes("keep") && Vfs::Read(content / "new.txt") == Bytes("new"));
    CHECK(!Vfs::Exists(content / "remove.txt"));
    Vfs::UnmountAll();

    // A patch that is not signed by the project's key: the game refuses to start, nothing is mounted.
    {
        PakWriter rogue(game / "Patch_3.upak");
        rogue.Add("Content/Data/keep.txt", Bytes("rogue"));
        rogue.Finish();
    }
    CHECK(!MountPackagedContent(*shipped, &error) && error.find("not signed") != std::string::npos && !Vfs::Mounted());
    fs::remove(game / "Patch_3.upak");

    // A full packaging starts over: the old patches would override the new pak.
    CHECK(PackageProject(*project, fakePlayer, game, &error, nullptr, &options));
    CHECK(PakPatches(game).empty());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// DLC folders: left out of the base game and its patches, one optional pak each; a DLC may use base
// files, not the other way round; a DLC that is unsigned or reaches outside its folder is not
// mounted and does not stop the game.
TEST_CASE(Pak_DlcIsOptionalContent)
{
    const fs::path         dir = TempDir("pak_dlc");
    std::string            error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir / "Project", "DlcGame", t, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    const PakKeyPair key     = GeneratePakKey();
    const fs::path   keyFile = dir / "build.key";
    std::ofstream(keyFile) << HexString(key.seed) << "\n";
    project->settings.pakPublicKey = HexString(key.publicKey);
    CHECK(project->Save());
    PackageOptions options;
    options.keyFile        = keyFile;
    const fs::path content = project->ContentDirectory(), winter = content / "DLC" / "Winter";
    WriteBytes(content / "Data" / "base.txt", Bytes("base"));
    WriteBytes(content / "Sounds" / "bell.wav", Bytes("wav"));
    WriteBytes(content / "DLC" / "readme.txt", Bytes("loose")); // not in a DLC folder: base content
    WriteBytes(winter / "snow.txt", Bytes("snow"));
    fs::copy_file(fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb", winter / "Sled.glb");
    WriteBytes(winter / "jingle.wav", Bytes("wav"));
    WriteBytes(content / "DLC" / "Summer" / "sun.txt", Bytes("sun"));
    fs::create_directories(content / "DLC" / "Empty");
    // References both ways: only base -> DLC is a problem.
    CHECK(SaveSoundCue(winter / "Winter.ucue", {.variants = {{.sound = PathToUtf8(content / "Sounds" / "bell.wav")}}}));
    CHECK(SaveSoundCue(content / "Sounds" / "Menu.ucue", {.variants = {{.sound = PathToUtf8(winter / "jingle.wav")}}}));
    CHECK((ProjectDlcs(*project) == std::vector<std::string>{"Empty", "Summer", "Winter"}));

    const fs::path fakePlayer = dir / "UnginePlayer.bin", game = dir / "Game";
    std::ofstream(fakePlayer) << "player";
    CookReport report;
    const auto mentions = [&](std::string_view text) {
        return std::ranges::any_of(report.warnings, [&](const std::string& w) { return w.find(text) != std::string::npos; });
    };
    CHECK(PackageProject(*project, fakePlayer, game, &error, &report, &options));
    CHECK(mentions("Menu.ucue") && !mentions("Winter.ucue"));
    CHECK(std::ranges::none_of(report.entries, [](const CookReport::Entry& e) {
        return e.path.find("Winter") != std::string::npos || e.path.find("Summer") != std::string::npos;
    }));
    CHECK(std::ranges::any_of(report.entries, [](const CookReport::Entry& e) { return e.path == "Content/DLC/readme.txt"; }));

    fs::path file;
    CHECK(PackageDlc(*project, "Winter", game, &error, &report, &options, &file) && file == game / "DLC_Winter.upak");
    CHECK(!mentions("bell.wav") && fs::exists(game / "BuildReport_DLC_Winter.txt") && !fs::exists(game / "Dlc.tmp.upak"));
    CHECK(PackageDlc(*project, "Summer", dir / "Store", &error, nullptr, &options, &file)); // no game needed there
    CHECK(!PackageDlc(*project, "Missing", game, &error, nullptr, &options) && error.find("no DLC 'Missing'") != std::string::npos);
    CHECK(!PackageDlc(*project, "Empty", game, &error, nullptr, &options) && !fs::exists(game / "DLC_Empty.upak"));
    CHECK(DlcPaks(game) == std::vector<fs::path>{game / "DLC_Winter.upak"});
    fs::path patch; // a DLC change is no change of the game
    WriteBytes(winter / "snow.txt", Bytes("more snow"));
    CHECK(PackagePatch(*project, game, &error, nullptr, &options, &patch) && patch.empty());

    std::optional<Project> shipped = Project::Load(game / project->File().filename());
    CHECK(shipped.has_value());
    if (!shipped)
        return;
    const fs::path           shippedDlc = shipped->Root() / "Content" / "DLC";
    std::vector<std::string> problems;
    CHECK(MountPackagedContent(*shipped, &error, &problems) && problems.empty());
    CHECK(Vfs::Read(shippedDlc / "Winter" / "snow.txt") == Bytes("snow") && !Vfs::Exists(shippedDlc / "Summer" / "sun.txt"));
    CHECK(LoadCookedModel(shippedDlc / "Winter" / "Sled.glb", MeshOptimizeSettings{}).has_value());
    CHECK(Vfs::ListFiles(shippedDlc / "Winter", true).size() == 3); // the model is cooked, not raw
    Vfs::UnmountAll();

    // Bought later: the file next to the game. A foreign one and one that replaces a game file: refused.
    fs::copy_file(dir / "Store" / "DLC_Summer.upak", game / "DLC_Summer.upak");
    {
        PakWriter unsignedPak(game / "DLC_Fake.upak");
        unsignedPak.Add("Content/DLC/Fake/a.txt", Bytes("a"));
        unsignedPak.Finish();
        PakWriter greedy(game / "DLC_Greedy.upak");
        greedy.Add("Content/Data/base.txt", Bytes("replaced"));
        greedy.Finish(&key);
    }
    CHECK(MountPackagedContent(*shipped, &error, &problems) && problems.size() == 2);
    CHECK(Vfs::Read(shippedDlc / "Summer" / "sun.txt") == Bytes("sun") && !Vfs::Exists(shippedDlc / "Fake" / "a.txt"));
    CHECK(Vfs::Read(shipped->Root() / "Content" / "Data" / "base.txt") == Bytes("base"));
    Vfs::UnmountAll();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Cook_ModelDataRoundTrip)
{
    // Embedded textures (GLB), a skin with animations (the Basic template's banner) and an
    // external texture whose path moves with the model.
    const fs::path             dir = TempDir("cook_model");
    const MeshOptimizeSettings settings{};
    for (const fs::path& file : {fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb",
                                 fs::path(ENGINE_TEST_SOURCE_DIR) / "templates" / "Basic" / "Content" / "Models" / "AnimatedBanner.gltf"}) {
        ModelData data = LoadGltf(file);
        OptimizeMeshes(data, settings);
        CHECK(data.optimized);
        const std::vector<std::byte> bytes = SerializeModelData(data, file, settings);
        CHECK(SerializeModelData(data, file, settings) == bytes); // deterministic
        bool            match = false;
        const ModelData back  = DeserializeModelData(bytes, file, settings, &match);
        CHECK(match && back.optimized && SameModel(data, back));
        MeshOptimizeSettings other = settings;
        other.lodCount             = 2;
        (void)DeserializeModelData(bytes, file, other, &match);
        CHECK(!match);
        bool truncated = false;
        try {
            (void)DeserializeModelData(std::span(bytes).first(bytes.size() - 5), file, settings);
        } catch (const std::runtime_error&) {
            truncated = true;
        }
        CHECK(truncated);
    }
    WriteTexturedTriangle(dir / "A");
    ModelData tri = LoadGltf(dir / "A" / "tri.gltf");
    CHECK(tri.textures.size() == 1 && tri.textures[0].file == (dir / "A" / "tex.png").lexically_normal());
    const std::vector<std::byte> bytes = SerializeModelData(tri, dir / "A" / "tri.gltf", settings);
    const ModelData moved = DeserializeModelData(bytes, dir / "B" / "tri.gltf", settings);
    CHECK(moved.textures.size() == 1 && moved.textures[0].file == (dir / "B" / "tex.png").lexically_normal());
    CHECK(moved.dependencies.size() == 1 && moved.dependencies[0] == (dir / "B" / "tri.bin").lexically_normal());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Games packaged before models had clusters (version 2) keep loading; their models get clusters then.
TEST_CASE(Cook_ModelVersion2)
{
    const fs::path             file = TempDir("cook_v2") / "Ball.glb";
    const MeshOptimizeSettings settings{};
    ModelData data = MakeCapsule("Ball", 1.0f, 0.0f, MaterialData{}, 96, 48);
    OptimizeMeshes(data, settings);
    CHECK(!data.clusters.empty());
    const std::vector<std::byte> bytes = SerializeModelData(data, file, settings);
    CHECK(SameModel(data, DeserializeModelData(bytes, file, settings)));

    // Version 2: no cluster array, submeshes without the two cluster fields per LOD.
    std::vector<std::byte> old  = bytes;
    const auto             find = [&](const auto& items) {
        const auto wanted = std::as_bytes(std::span(items));
        return std::ranges::search(old, wanted).begin();
    };
    const auto submesh = find(data.meshes[0].submeshes);
    CHECK(submesh != old.end());
    std::vector<std::byte> v2(submesh, submesh + 44);
    for (std::size_t l = 0; l < kMaxLods; ++l)
        v2.insert(v2.end(), submesh + 44 + static_cast<std::ptrdiff_t>(l) * 20, submesh + 56 + static_cast<std::ptrdiff_t>(l) * 20);
    old.insert(old.erase(submesh, submesh + sizeof(Submesh)), v2.begin(), v2.end());
    const auto clusters = find(data.clusters);
    CHECK(clusters != old.end());
    old.erase(clusters - 8, clusters + static_cast<std::ptrdiff_t>(data.clusters.size() * sizeof(MeshCluster))); // with its count
    old[4] = std::byte{2};
    bool match = false;
    const ModelData back = DeserializeModelData(old, file, settings, &match);
    CHECK(match && back.clusters.size() > 0 && back.vertices.size() == data.vertices.size());
    CHECK(back.meshes[0].submeshes[0].lods[0].clusterCount > 0);
    CHECK(SameModel(back, DeserializeModelData(SerializeModelData(back, file, settings), file, settings))); // they are valid

    // Clusters that do not cover their level are refused.
    ModelData bad = data;
    bad.clusters[1].triangles += 1u << 7;
    bool refused = false;
    try {
        (void)DeserializeModelData(SerializeModelData(bad, file, settings), file, settings);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    CHECK(refused);
}

TEST_CASE(Cook_ProjectContentIntoPakAndPackagedView)
{
    const fs::path dir = TempDir("cook_project");
    std::string    error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir, "CookGame", t, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = project->ContentDirectory();
    fs::create_directories(content / "Models");
    fs::copy_file(fs::path(ENGINE_ASSET_DIR) / "models" / "BoxTextured.glb", content / "Models" / "Box.glb");
    WriteTexturedTriangle(content / "Models");
    WriteBytes(content / "Textures" / "logo.png", SolidPng(20, 200, 40));
    WriteBytes(content / "Textures" / "unused.png", SolidPng(20, 40, 200));
    fs::create_directories(content / "Sounds");
    WriteWav(content / "Sounds" / "beep.wav", MakeTone(440.0f, 0.25f, 48000, 1));
    std::ofstream(content / "Types.uenum") << R"({"version": 1, "enum": "Fruit", "values": ["Apple", "Pear"]})";
    fs::create_directories(content / "Scenes");
    std::ofstream(content / "Scenes" / "Main.scene.json") << R"({"version": 1, "entities": [
      {"uuid": 1, "parent": 0, "name": "Box", "transform": {}, "mesh": {"model": {"file": "../Models/Box.glb"}, "index": 0}},
      {"uuid": 2, "parent": 0, "name": "Logo", "transform": {}, "uiWidget": {"type": "image", "image": "../Textures/logo.png"}},
      {"uuid": 3, "parent": 0, "name": "Speaker", "transform": {}, "audioSource": {"sound": "../Sounds/missing.wav"}}]})";
    project->settings.startScene = "Content/Scenes/Main.scene.json";
    CHECK(project->Save());

    const fs::path   out    = dir / "Out";
    CookOptions      options;
    options.threads         = 2;
    const CookReport report = CookProjectContent(*project, out / "Content.upak", options);
    for (const std::string& e : report.errors)
        std::printf("    error: %s\n", e.c_str());
    CHECK(report.Ok() && report.cookedModels == 2 && report.replacedFiles == 3); // Box.glb, tri.gltf + tri.bin
    CHECK(report.cookedTextures == 4); // box texture, tex.png, logo.png, unused.png
    const auto warned = [&](std::string_view text) {
        return std::ranges::any_of(report.warnings, [&](const std::string& w) { return w.find(text) != std::string::npos; });
    };
    CHECK(warned("missing.wav") && warned("unused.png") && !warned("logo.png"));
    const auto inPak = [&](std::string_view path) {
        return std::ranges::any_of(report.entries, [&](const CookReport::Entry& e) { return e.path == path; });
    };
    CHECK(inPak("Content/Scenes/Main.scene.json") && inPak("Content/Textures/logo.png") && !inPak("Content/Models/Box.glb") &&
          !inPak("Content/Models/tri.bin") && inPak(":cooked/models/Content/Models/Box.glb"));
    CHECK(report.Text().find("Result: OK") != std::string::npos);
    // Reproducible: the same content gives the same bytes.
    const CookReport again = CookProjectContent(*project, out / "Again.upak", options);
    CHECK(again.Ok() && ReadAll(out / "Content.upak") == ReadAll(out / "Again.upak"));

    // The packaged game: the pak mounted at another root, no Content/ on disk.
    const auto pak = PakFile::Open(out / "Content.upak");
    Vfs::Mount(pak, out);
    const MeshOptimizeSettings meshes{};
    const std::optional<ModelData> box = LoadCookedModel(out / "Content" / "Models" / "Box.glb", meshes);
    CHECK(box.has_value() && box->optimized && !box->textures.empty());
    TextureCookSettings runtime{.compress = true, .cacheDirectory = {}, .quality = 0};
    if (box && !box->textures.empty()) {
        const CookResult r = CookTexture(box->textures[0].encoded, box->textures[0].kind, runtime);
        CHECK(r.packed && !r.encoded);
    }
    const std::optional<ModelData> tri = LoadCookedModel(out / "Content" / "Models" / "tri.gltf", meshes);
    CHECK(tri && tri->textures.size() == 1 && tri->textures[0].file == (out / "Content" / "Models" / "tex.png").lexically_normal());
    if (tri && tri->textures.size() == 1) {
        const std::optional<std::vector<std::byte>> image = Vfs::Read(tri->textures[0].file);
        CHECK(image.has_value());
        if (image)
            CHECK(CookTexture(*image, TextureKind::Color, runtime).packed);
    }
    if (const auto logo = Vfs::Read(out / "Content" / "Textures" / "logo.png"))
        CHECK(CookTexture(*logo, TextureKind::Color, runtime).packed);
    else
        CHECK(false);
    // Not cooked in that kind: encoded now (the player warns about it).
    if (const auto logo = Vfs::Read(out / "Content" / "Textures" / "logo.png"))
        CHECK(CookTexture(*logo, TextureKind::Linear, runtime).encoded);

    const SoundData packed = LoadSoundFile(out / "Content" / "Sounds" / "beep.wav", SoundLoadMode::Decode);
    const SoundData disk   = LoadSoundFile(content / "Sounds" / "beep.wav", SoundLoadMode::Decode);
    CHECK(packed.frames == disk.frames && packed.samples == disk.samples && packed.frames > 0);
    const SoundData streamed = LoadSoundFile(out / "Content" / "Sounds" / "beep.wav", SoundLoadMode::Stream);
    CHECK(streamed.Streamed() && streamed.frames == disk.frames);

    Scene scene;
    (void)LoadSceneFile(out / "Content" / "Scenes" / "Main.scene.json", scene, static_cast<AssetManager*>(nullptr));
    CHECK(scene.GetRegistry().AliveCount() == 3);
    ScriptRegistry::Clear();
    const std::vector<std::string> problems = ScriptRegistry::LoadDirectory(out / "Content");
    CHECK(problems.empty() && ScriptRegistry::FindEnum("Fruit") != nullptr);
    ScriptRegistry::Clear();
    Vfs::UnmountAll();

    // Packaging: player, shaders, project file, pak and report; no loose Content/.
    const fs::path fakePlayer = dir / "UnginePlayer.bin";
    std::ofstream(fakePlayer) << "player";
    CookReport packaged;
    CHECK(PackageProject(*project, fakePlayer, dir / "Package", &error, &packaged) && packaged.Ok());
    CHECK(fs::exists(dir / "Package" / "Content.upak") && fs::exists(dir / "Package" / "BuildReport.txt") &&
          !fs::exists(dir / "Package" / "Content"));

    // Progress from 0 to 1 (texture jobs report out of order); cancelling stops without a pak.
    std::mutex         stepsMutex;
    std::vector<float> steps;
    PackageOptions     reporting;
    reporting.progress = [&](float value, const std::string&) {
        std::scoped_lock lock(stepsMutex);
        steps.push_back(value);
    };
    CHECK(PackageProject(*project, fakePlayer, dir / "Package2", &error, nullptr, &reporting));
    CHECK(steps.size() > 4 && steps.front() == 0.0f && steps.back() == 1.0f &&
          std::ranges::all_of(steps, [](float v) { return v >= 0.0f && v <= 1.0f; }));
    for (const int pollsBeforeCancel : {0, 3}) { // before anything is copied / inside the cook
        std::atomic<int> polls{0};
        PackageOptions   cancelling;
        cancelling.cancelled = [&] { return ++polls > pollsBeforeCancel; };
        const fs::path   cancelledOut = dir / std::format("Cancelled{}", pollsBeforeCancel);
        CookReport       partial;
        error.clear();
        CHECK(!PackageProject(*project, fakePlayer, cancelledOut, &error, &partial, &cancelling));
        CHECK(error == "packaging was cancelled" && !fs::exists(cancelledOut / "Content.upak"));
        CHECK((pollsBeforeCancel == 0) == partial.errors.empty()); // the cook ran and reported the cancel
    }
    CookOptions stopAtOnce;
    stopAtOnce.cancelled = [] { return true; };
    const CookReport stopped = CookProjectContent(*project, dir / "Stopped.upak", stopAtOnce);
    CHECK(stopped.errors == std::vector<std::string>{std::string(kCookCancelled)} && !fs::exists(dir / "Stopped.upak"));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// UngineCook --pak-only (CookPak): the checks of PackageProject without the player and shaders.
TEST_CASE(Cook_PakOnlyChecksLikePackaging)
{
    const fs::path dir = TempDir("cook_pak_only");
    std::string    error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir, "PakOnly", t, &error);
    CHECK(project.has_value() && !project->settings.startScene.empty());
    if (!project)
        return;
    // Never into the project folder, below Content/ or into a folder that contains the project.
    CHECK(!CookPak(*project, project->Root(), &error) && error.find("project folder") != std::string::npos);
    CHECK(!CookPak(*project, project->ContentDirectory() / "Build", &error));
    CHECK(!CookPak(*project, dir, &error));
    CHECK(!fs::exists(project->Root() / "Content.upak") && !fs::exists(project->ContentDirectory() / "Build") &&
          !fs::exists(dir / "Content.upak"));

    const fs::path out = dir / "Pak";
    CookReport     report;
    CHECK(CookPak(*project, out, &error, &report) && report.Ok());
    CHECK(fs::exists(out / "Content.upak") && fs::exists(out / "BuildReport.txt") && !fs::exists(out / "shaders"));
    CHECK(PakFile::Open(out / "Content.upak")->Find(project->settings.startScene) != nullptr);

    // A cancelled cook fails and leaves no pak.
    PackageOptions cancel;
    cancel.cancelled = [] { return true; };
    CHECK(!CookPak(*project, dir / "Cancelled", &error, nullptr, &cancel) && error == "packaging was cancelled");
    CHECK(!fs::exists(dir / "Cancelled" / "Content.upak"));

    // The start scene must be in the pak (a missing one made the old --pak-only build an unusable game).
    Project missing = *project;
    missing.settings.startScene = "Content/Scenes/Missing.scene.json";
    CHECK(!CookPak(missing, dir / "Missing", &error) && error.find("Missing.scene.json") != std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// A file symlink inside Content/ that points elsewhere on the machine must not be packaged (it would
// leak that file into the game); links that stay inside Content/ are fine.
TEST_CASE(Cook_SymlinksOutsideContentAreNotPackaged)
{
    const fs::path dir = TempDir("cook_symlink");
    std::string    error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir, "LinkGame", t, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = project->ContentDirectory();
    WriteBytes(dir / "private.txt", Bytes("secret"));
    WriteBytes(content / "Notes" / "real.txt", Bytes("inside"));
    std::error_code ec;
    fs::create_symlink(dir / "private.txt", content / "Notes" / "leak.txt", ec);
    if (!ec)
        fs::create_symlink(content / "Notes" / "real.txt", content / "Notes" / "alias.txt", ec);
    if (ec) { // e.g. Windows without the symlink privilege
        std::printf("  (skipped: cannot create symlinks: %s)\n", ec.message().c_str());
        fs::remove_all(dir, ec);
        return;
    }
    CookOptions options;
    options.threads = 2;
    const CookReport report = CookProjectContent(*project, dir / "Out" / "Content.upak", options);
    CHECK(report.Ok());
    const auto pak = PakFile::Open(dir / "Out" / "Content.upak");
    CHECK(!pak->Find("Content/Notes/leak.txt"));
    CHECK(pak->Find("Content/Notes/real.txt") && pak->Find("Content/Notes/alias.txt"));
    CHECK(std::ranges::any_of(report.warnings, [](const std::string& w) {
        return w.find("Notes/leak.txt") != std::string::npos && w.find("outside Content") != std::string::npos;
    }));
    for (const PakEntryInfo& e : pak->Entries())
        CHECK(pak->Read(e) != Bytes("secret"));
    fs::remove_all(dir, ec);
}

TEST_CASE(Cook_ParticleEffectReferences)
{
    // Effect textures are cooked as color textures; missing / outside meshes and textures are reported;
    // the packaged game reads the effect from the pak.
    const fs::path dir = TempDir("cook_particles");
    std::string    error;
    std::optional<Project> project;
    for (const ProjectTemplate& t : ProjectTemplates())
        if (t.id == "Blank")
            project = Project::Create(dir, "FxGame", t, &error);
    CHECK(project.has_value());
    if (!project)
        return;
    const fs::path content = project->ContentDirectory();
    WriteBytes(content / "Textures" / "spark.png", SolidPng(250, 200, 60));
    WriteBytes(dir / "outside.png", SolidPng(10, 10, 10));
    ParticleEffect effect = MakeDefaultParticleEffect();
    effect.emitters[0].render.texture = PathToUtf8(content / "Textures" / "spark.png");
    ParticleEmitter rocks = MakeDefaultParticleEmitter("Rocks");
    rocks.render.type     = ParticleRenderType::Mesh;
    rocks.render.mesh     = PathToUtf8(content / "Models" / "rock.glb");
    effect.emitters.push_back(rocks);
    ParticleEmitter dark = MakeDefaultParticleEmitter("Dark");
    dark.render.texture  = PathToUtf8(dir / "outside.png");
    effect.emitters.push_back(dark);
    CHECK(SaveParticleEffect(content / "Effects" / "Fire.uparticle", effect));

    const fs::path   out = dir / "Out";
    CookOptions      options;
    options.threads      = 2;
    const CookReport report = CookProjectContent(*project, out / "Content.upak", options);
    const auto warned = [&](std::string_view text) {
        return std::ranges::any_of(report.warnings, [&](const std::string& w) { return w.find(text) != std::string::npos; });
    };
    CHECK(report.Ok() && report.cookedTextures == 2); // spark + outside (cooked, but not packaged)
    CHECK(warned("missing mesh") && warned("outside.png' is outside Content/") && !warned("spark.png"));

    const auto pak = PakFile::Open(out / "Content.upak");
    Vfs::Mount(pak, out);
    const auto packed = LoadParticleEffect(out / "Content" / "Effects" / "Fire.uparticle", &error);
    CHECK(packed && packed->emitters.size() == 3 &&
          packed->emitters[0].render.texture == PathToUtf8((out / "Content" / "Textures" / "spark.png").lexically_normal()));
    TextureCookSettings runtime{.compress = true, .cacheDirectory = {}, .quality = 0};
    if (const auto spark = Vfs::Read(out / "Content" / "Textures" / "spark.png"))
        CHECK(CookTexture(*spark, TextureKind::Color, runtime).packed);
    else
        CHECK(false);
    Vfs::UnmountAll();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(SaveGame_VersionMigrationAndNewerSlots)
{
    using namespace BlueprintTest;
    const fs::path dir = TempDir("save_versions");
    using json         = nlohmann::json;
    std::ofstream(dir / "Old.sav") << json{{"version", 1}, {"values", {{"Points", {{"type", "int"}, {"value", 5}}}}}}.dump();
    std::ofstream(dir / "New.sav") << json{{"version", 1}, {"gameVersion", 5}, {"values", json::object()}}.dump();
    const std::string newBefore = std::string(reinterpret_cast<const char*>(ReadAll(dir / "New.sav").data()), ReadAll(dir / "New.sav").size());

    Graph g;
    // Migration: records the versions and adds a value.
    const auto migrate = g.Node("Event.MigrateSaveGame");
    const auto mark    = g.Node("SaveGame.SetValue", "bool");
    g.Link(migrate, "Out", mark, "In");
    g.Link(migrate, "Slot", mark, "Slot");
    g.Set(mark, "Key", std::string("Migrated"));
    g.Set(mark, "Value", true);
    const auto printFrom = g.Node("Debug.Print");
    g.Link(mark, "Then", printFrom, "In");
    g.Link(migrate, "From Version", printFrom, "Text");
    const auto printTo = g.Node("Debug.Print");
    g.Link(printFrom, "Then", printTo, "In");
    g.Link(migrate, "To Version", printTo, "Text");
    // BeginPlay: load both slots, save both, report.
    std::uint32_t last = g.Node("Event.BeginPlay");
    const char*   lastPin = "Out";
    const auto step = [&](const char* type, const char* slot) {
        const auto n = g.Node(type);
        g.Set(n, "Slot", std::string(slot));
        g.Link(last, lastPin, n, "In");
        const auto p = g.Node("Debug.Print");
        g.Link(n, "Then", p, "In");
        g.Link(n, "Success", p, "Text");
        last    = p;
        lastPin = "Then";
    };
    step("SaveGame.Load", "Old");
    step("SaveGame.Load", "New");
    step("SaveGame.Save", "Old");
    step("SaveGame.Save", "New");
    const auto version = g.Node("SaveGame.SlotVersion");
    g.Set(version, "Slot", std::string("New"));
    const auto printVersion = g.Node("Debug.Print");
    g.Link(last, lastPin, printVersion, "In");
    g.Link(version, "Version", printVersion, "Text");
    const auto printCompatible = g.Node("Debug.Print");
    g.Link(printVersion, "Then", printCompatible, "In");
    g.Link(version, "Compatible", printCompatible, "Text");
    CHECK(g.Valid());

    Runner r;
    r.scripts.SetSaveDirectory(dir);
    r.scripts.SetSaveVersion(2);
    r.Add("Saver", "saver.ugraph", g.g);
    r.scripts.Begin(r.scene);
    r.Run(0.2f);
    std::vector<std::string> texts;
    for (const ScriptMessage& m : r.scripts.Messages())
        texts.push_back(m.text);
    const std::vector<std::string> expected{"1", "2", "true", "false", "true", "false", "5", "false"};
    std::vector<std::string> printed;
    for (const std::string& t : texts)
        if (t == "1" || t == "2" || t == "5" || t == "true" || t == "false")
            printed.push_back(t);
    CHECK(printed == expected);
    if (printed != expected)
        for (const std::string& t : texts)
            std::printf("    message: %s\n", t.c_str());
    CHECK(std::ranges::any_of(texts, [](const std::string& t) { return t.find("newer game version") != std::string::npos; }));

    std::ifstream oldIn(dir / "Old.sav");
    const json    old = json::parse(oldIn);
    CHECK(old.value("gameVersion", 0) == 2 && old["values"].contains("Migrated") && old["values"].contains("Points"));
    const std::vector<std::byte> newAfter = ReadAll(dir / "New.sav");
    CHECK(std::string(reinterpret_cast<const char*>(newAfter.data()), newAfter.size()) == newBefore); // not overwritten
    r.scripts.End(r.scene);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Options_StoreRemapBlueprintsAndMenu)
{
    using namespace BlueprintTest;
    const fs::path  dir = TempDir("options");
    ProjectSettings project;
    project.fullscreen = false;
    project.audio.volume[static_cast<std::size_t>(AudioBus::Music)] = 0.5f;
    project.input.actions = {{"Jump", {"Space"}}, {"Fire", {"MouseLeft"}}};
    project.input.axes    = {{"MoveForward", {{"W", 1.0f}, {"S", -1.0f}}}};

    GameOptions options(project, dir / "Settings.json");
    CHECK(options.Values() == options.Defaults() && options.Values().audio.volume[static_cast<std::size_t>(AudioBus::Music)] == 0.5f);
    int applied = 0;
    options.SetApply([&](const GameOptions&) { ++applied; });

    CHECK(options.RemapAction("Jump", 0, "J") && options.Input().FindAction("Jump")->keys == std::vector<std::string>{"J"});
    CHECK(!options.RemapAction("Missing", 0, "J"));
    CHECK(options.Conflicts("W", "Jump") == std::vector<std::string>{"MoveForward"});
    CHECK(options.RemapAxis("MoveForward", 1, "Down") && options.Input().FindAxis("MoveForward")->keys[1].key == "Down" &&
          options.Input().FindAxis("MoveForward")->keys[1].scale == -1.0f);
    CHECK(options.RemapAxis("MoveForward", 1, "S") && options.Values().axes.empty()); // back to the project's: not stored
    options.Edit().shadowQuality = 1;
    options.Edit().vsync         = false;
    options.Edit().details[GraphicsTopic::Fog]        = DetailLevel::Off;
    options.Edit().details[GraphicsTopic::MeshDetail] = DetailLevel::Medium;
    options.Changed();
    CHECK(applied == 1);
    CHECK(options.Save());
    GameOptions reloaded(project, dir / "Settings.json");
    CHECK(reloaded.Values() == options.Values() && reloaded.Input().FindAction("Jump")->keys[0] == "J");
    // A binding for an action the project no longer has is dropped; a broken file gives the defaults.
    {
        ProjectSettings changed = project;
        changed.input.actions.erase(changed.input.actions.begin());
        GameOptions without(changed, dir / "Settings.json");
        CHECK(without.Values().actions.empty() && without.Values().shadowQuality == 1);
    }
    std::ofstream(dir / "Broken.json") << "{ not json";
    CHECK(GameOptions(project, dir / "Broken.json").Values() == options.Defaults());
    CHECK(GameOptions::ShadowResolution(0) == 0 && GameOptions::ShadowResolution(3) == 4096);

    // Blueprint nodes.
    {
        Graph g;
        const auto begin = g.Node("Event.BeginPlay");
        const auto remap = g.Node("Input.RemapAction", "Jump");
        g.Set(remap, "Key", std::string("W"));
        g.Link(begin, "Out", remap, "In");
        const auto count = g.Node("Array.Length", "string");
        g.Link(remap, "Conflicts", count, "Array");
        const auto print = g.Node("Debug.Print");
        g.Link(remap, "Then", print, "In");
        g.Link(count, "Length", print, "Text");
        const auto quality = g.Node("Options.SetShadowQuality");
        g.Set(quality, "Quality", 2);
        g.Link(print, "Then", quality, "In");
        const auto detail = g.Node("Options.SetDetail", "reflections");
        g.Set(detail, "Level", 1);
        g.Link(quality, "Then", detail, "In");
        const auto shown = g.Node("Options.GetDetail", "reflections");
        const auto level = g.Node("Debug.Print");
        g.Link(detail, "Then", level, "In");
        g.Link(shown, "Shown Level", level, "Text");
        const auto save = g.Node("Options.Save");
        g.Link(level, "Then", save, "In");
        const auto saved = g.Node("Debug.Print");
        g.Link(save, "Then", saved, "In");
        g.Link(save, "Success", saved, "Text");
        CHECK(g.Valid());
        Runner r;
        r.scripts.SetGameOptions(&options);
        r.Add("Menu", "menu.ugraph", g.g);
        r.scripts.Begin(r.scene);
        r.Run(0.2f);
        CHECK(r.Printed("1") && r.Printed("true")); // W is also MoveForward's
        CHECK(options.Values().details[GraphicsTopic::Reflections] == DetailLevel::Low);
        CHECK(options.Values().shadowQuality == 2 && options.Input().FindAction("Jump")->keys[0] == "W");
        r.scripts.End(r.scene);
        r.scripts.SetGameOptions(nullptr);
    }

    // The player's Options page.
    {
        EventBus  bus;
        Input     input(bus);
        Scene     scene;
        const Entity canvas = scene.CreateEntity("Pause Menu");
        scene.GetRegistry().Emplace<UiCanvas>(canvas, UiCanvas{.designSize = {1280.0f, 720.0f}});
        OptionsMenu menu;
        menu.Create(scene, canvas);
        menu.Show(scene, options, true);
        const auto named = [&](const std::string& name) {
            std::vector<Entity> found;
            scene.GetRegistry().ViewOf<Name>().Each([&](Entity e, const Name& n) {
                if (n.value == name)
                    found.push_back(e);
            });
            std::ranges::sort(found, {}, [](Entity e) { return EntityIndex(e); });
            return found;
        };
        bool closed = false;
        CHECK(menu.Handle(scene, options, {named("Options Fullscreen").at(0), UiEventType::CheckedChanged, 0.0f, true}, closed));
        CHECK(options.Values().fullscreen);
        const std::uint32_t before = options.Values().shadowQuality;
        CHECK(menu.Handle(scene, options, {named("Options Shadows").at(0), UiEventType::Clicked}, closed));
        CHECK(options.Values().shadowQuality == (before + 1) % 4);
        CHECK(menu.Handle(scene, options, {named("Options Quality").at(0), UiEventType::Clicked}, closed));
        CHECK(options.Values().graphicsQuality == 0);
        CHECK(menu.Handle(scene, options, {named("Options Render resolution").at(0), UiEventType::Clicked}, closed));
        CHECK(options.Values().dynamicFps == 30);
        for (const DetailLevel expected : {DetailLevel::High, DetailLevel::Auto, DetailLevel::Off}) { // it was off; no low, no medium
            CHECK(menu.Handle(scene, options, {named("Options Light fog").at(0), UiEventType::Clicked}, closed));
            CHECK(options.Values().details[GraphicsTopic::Fog] == expected);
        }
        CHECK(scene.GetRegistry().Get<UiWidget>(named("Options Light fog").at(0)).text == "Light fog: Off");
        CHECK(scene.GetRegistry().Get<UiWidget>(named("Options Distant detail").at(0)).text == "Distant detail: Medium");
        CHECK(options.Save());
        {
            const GameOptions stored(project, options.File());
            CHECK(stored.Values().graphicsQuality == 0 && stored.Values().dynamicFps == 30);
        }
        CHECK(scene.GetRegistry().Get<UiWidget>(named("Options Shadows").at(0)).text.starts_with("Shadows: "));
        CHECK(menu.Handle(scene, options, {named("Volume Music").at(0), UiEventType::ValueChanged, 0.25f}, closed));
        CHECK(options.Values().audio.volume[static_cast<std::size_t>(AudioBus::Music)] == 0.25f);
        // Controls: rows Jump, Fire, MoveForward (+1), MoveForward (-1); remap Fire to K.
        CHECK(menu.Handle(scene, options, {named("Options Controls").at(0), UiEventType::Clicked}, closed));
        CHECK(scene.GetRegistry().Get<UiWidget>(named("Controls Page").at(0)).visible);
        const std::vector<Entity> keys = named("Options Key");
        CHECK(keys.size() == OptionsMenu::kRowsPerPage);
        CHECK(menu.Handle(scene, options, {keys.at(1), UiEventType::Clicked}, closed) && menu.Capturing());
        input.NewFrame();
        bus.Publish(KeyEvent{Key::K, 0, InputAction::Press, 0});
        menu.Update(scene, options, input);
        CHECK(!menu.Capturing() && options.Input().FindAction("Fire")->keys[0] == "K");
        CHECK(scene.GetRegistry().Get<UiWidget>(keys.at(1)).text == "K");
        // Remap to a key in use: allowed, with a hint; Escape cancels a capture.
        CHECK(menu.Handle(scene, options, {keys.at(1), UiEventType::Clicked}, closed));
        input.NewFrame();
        bus.Publish(KeyEvent{Key::K, 0, InputAction::Release, 0});
        bus.Publish(KeyEvent{Key::S, 0, InputAction::Press, 0});
        menu.Update(scene, options, input);
        CHECK(options.Input().FindAction("Fire")->keys[0] == "S");
        CHECK(scene.GetRegistry().Get<UiWidget>(named("Controls Hint").at(0)).text.find("MoveForward") != std::string::npos);
        CHECK(menu.Handle(scene, options, {keys.at(0), UiEventType::Clicked}, closed) && menu.Capturing());
        input.NewFrame();
        bus.Publish(KeyEvent{Key::S, 0, InputAction::Release, 0});
        bus.Publish(KeyEvent{Key::Escape, 0, InputAction::Press, 0});
        menu.Update(scene, options, input);
        CHECK(!menu.Capturing() && options.Input().FindAction("Jump")->keys[0] == "W");
        // The gamepad column adds a button to an action that has none; keyboard keys do not count there.
        const std::vector<Entity> pads = named("Options Gamepad");
        CHECK(pads.size() == OptionsMenu::kRowsPerPage && scene.GetRegistry().Get<UiWidget>(pads.at(0)).text == "Pad: none");
        CHECK(menu.Handle(scene, options, {pads.at(0), UiEventType::Clicked}, closed) && menu.Capturing());
        input.NewFrame();
        bus.Publish(KeyEvent{Key::Escape, 0, InputAction::Release, 0});
        bus.Publish(KeyEvent{Key::K, 0, InputAction::Press, 0});
        menu.Update(scene, options, input);
        CHECK(menu.Capturing());
        GamepadStateEvent pad{.connected = true};
        pad.axes[GamepadAxis::LeftTrigger] = pad.axes[GamepadAxis::RightTrigger] = -1.0f;
        pad.buttons[GamepadButton::South]  = 1;
        input.NewFrame();
        bus.Publish(pad);
        menu.Update(scene, options, input);
        CHECK(!menu.Capturing() && options.Input().FindAction("Jump")->keys.back() == "GamepadA" && options.Input().FindAction("Jump")->keys[0] == "W");
        CHECK(scene.GetRegistry().Get<UiWidget>(pads.at(0)).text == "Pad A");
        // The same press also clicks the widget with the focus: it does not ask again until the button is let go.
        CHECK(menu.Handle(scene, options, {pads.at(0), UiEventType::Clicked}, closed) && !menu.Capturing());
        pad.buttons[GamepadButton::South] = 0;
        for (int frame = 0; frame < 2; ++frame) {
            input.NewFrame();
            bus.Publish(pad);
            menu.Update(scene, options, input);
        }
        CHECK(menu.Handle(scene, options, {pads.at(0), UiEventType::Clicked}, closed) && menu.Capturing());
        // The keys of the ready-made figure: only in a level that has one, and only then in conflicts.
        const auto label = [&](std::size_t row) { return scene.GetRegistry().Get<UiWidget>(named(std::format("Binding {}", row)).at(0)).text; };
        CHECK(options.Conflicts("Space", "Jump").empty() && options.Conflicts("Space", "Jump", true) == std::vector<std::string>{"Figure Jump"});
        menu.Show(scene, options, true);
        CHECK(menu.Handle(scene, options, {named("Options Controls").at(0), UiEventType::Clicked}, closed));
        CHECK(label(2).starts_with("MoveForward"));
        scene.GetRegistry().Emplace<PlayerController>(scene.CreateEntity("Figure"));
        menu.Show(scene, options, true);
        CHECK(menu.Handle(scene, options, {named("Options Controls").at(0), UiEventType::Clicked}, closed));
        CHECK(label(2) == "Forward");
        // Two keys for one direction: only the first row takes the gamepad, so a choice shows where it was made.
        CHECK(options.RemapAxis("MoveForward", options.Input().FindAxis("MoveForward")->keys.size(), "I", 1.0f));
        CHECK(options.RemapAxis("MoveForward", options.Input().FindAxis("MoveForward")->keys.size(), "GamepadUp", 1.0f));
        menu.Show(scene, options, true);
        CHECK(menu.Handle(scene, options, {named("Options Controls").at(0), UiEventType::Clicked}, closed));
        std::size_t axisRows = 0, padRows = 0;
        for (int page = 0; page < 3; ++page) { // 2 actions, 7 of the figure, 3 keys of the axis
            for (std::size_t row = 0; row < OptionsMenu::kRowsPerPage; ++row)
                if (scene.GetRegistry().Get<UiWidget>(named(std::format("Binding {}", row)).at(0)).visible && label(row).starts_with("MoveForward (+1)")) {
                    const UiWidget& column = scene.GetRegistry().Get<UiWidget>(pads.at(row));
                    ++axisRows;
                    padRows += column.visible;
                    CHECK(!column.visible || column.text == "Pad Up");
                }
            CHECK(menu.Handle(scene, options, {named("Options >").at(0), UiEventType::Clicked}, closed));
        }
        CHECK(axisRows == 2 && padRows == 1);
        options.ResetInput();
        CHECK(options.RemapAction("Figure Forward", 0, "K") && options.Save());
        CHECK(GameOptions(project, options.File()).Input().FindAction("Figure Forward")->keys[0] == "K");
        // Reset keys, then Back saves.
        CHECK(menu.Handle(scene, options, {named("Options Reset keys").at(0), UiEventType::Clicked}, closed));
        CHECK(options.Values().actions.empty() && options.Values().axes.empty());
        CHECK(menu.Handle(scene, options, {named("Options Back").at(0), UiEventType::Clicked}, closed) && closed);
        CHECK(GameOptions(project, dir / "Settings.json").Values() == options.Values());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(AssetPaths_EveryPathDocumentTypeIsListed)
{
    // Content moves repair the paths of the documents AssetPaths lists (StoredPathDocumentOf). Every
    // serializer that stores asset paths writes one document with all of its path fields set; every
    // such value in the file must be visited for the file's type (a terrain's paths sit in the JSON
    // settings of its binary file). Formats without paths must stay out of the list.
    const fs::path dir   = TempDir("storedpaths");
    const auto     asset = [&](const char* name) { return PathToUtf8(dir / "Assets" / (std::string(name) + ".marker")); };
    std::vector<fs::path> files;

    SoundCue cue;
    cue.variants.push_back({.sound = asset("cue_sound")});
    files.push_back(dir / "Cue.ucue");
    CHECK(SaveSoundCue(files.back(), cue));

    ParticleEffect effect = MakeDefaultParticleEffect();
    effect.emitters.front().render.texture = asset("particle_texture");
    effect.emitters.front().render.mesh    = asset("particle_mesh");
    effect.emitters.front().render.material = asset("particle_material");
    files.push_back(dir / "Fx.uparticle");
    CHECK(SaveParticleEffect(files.back(), effect));

    AnimGraph anim = MakeDefaultAnimGraph();
    anim.previewModel = asset("anim_preview");
    anim.animationSources.push_back({.path = asset("anim_source")});
    anim.animationSources.push_back({.path = asset("anim_mapped"), .mode = AnimRetargetMode::ModelSpace});
    CHECK(!anim.layers.empty() && !anim.layers.front().states.empty());
    if (!anim.layers.empty() && !anim.layers.front().states.empty())
        anim.layers.front().states.front().notifies.push_back({.name = "Step", .sound = asset("notify_sound"), .effect = asset("notify_effect")});
    files.push_back(dir / "Anim.uanim");
    CHECK(SaveAnimGraph(files.back(), anim));

    MaterialGraph material = MakeDefaultMaterialGraph();
    material.parameters.push_back({.name = "Grain", .type = MaterialParameterType::Texture, .texture = asset("material_parameter")});
    (void)material.AddNode("Texture.Sample", {0.0f, 0.0f}, asset("material_node"));
    (void)material.AddNode(kMaterialFunctionCallNode, {0.0f, 0.0f}, asset("material_function"));
    files.push_back(dir / "Fn.umatfn");
    CHECK(SaveMaterialGraph(files.back(), material));
    files.push_back(dir / "Mat.umat");
    CHECK(SaveMaterialGraph(files.back(), material));

    MaterialInstanceFile instance;
    instance.parent = asset("instance_parent");
    instance.overrides.push_back({.name = "Grain", .type = MaterialParameterType::Texture, .texture = asset("instance_texture")});
    files.push_back(dir / "Inst.uminst");
    CHECK(SaveMaterialInstance(files.back(), instance));

    TerrainData terrain = MakeFlatTerrain(17, 16.0f);
    terrain.layers.front().albedo = asset("terrain_albedo");
    terrain.layers.front().normal = asset("terrain_normal");
    terrain.layers.front().orm    = asset("terrain_orm");
    terrain.foliage.resize(2);
    terrain.foliage[0].texture = asset("foliage_texture");
    terrain.foliage[1].kind    = FoliageKind::Mesh;
    terrain.foliage[1].mesh    = asset("foliage_mesh");
    terrain.foliage[1].material = asset("foliage_material");
    terrain.material            = asset("terrain_material");
    files.push_back(dir / "Land.uterrain");
    CHECK(SaveTerrain(files.back(), terrain));

    ScriptGraph graph;
    graph.parent = "Parent.marker.ugraph";
    (void)graph.AddNode("Class.IsA", {}, "Content/Enemy.marker.ugraph");
    const std::uint32_t play = graph.AddNode("Audio.PlaySound", {});
    graph.FindNode(play)->defaults["Sound"] = std::string("Content/pin_sound.marker");
    files.push_back(dir / "Graph.ugraph");
    SaveScriptGraph(files.back(), graph);

    const std::size_t markers = 27; // path values written above
    std::size_t       found   = 0;
    for (const fs::path& file : files) {
        const auto bytes = Vfs::Read(file);
        CHECK(bytes.has_value());
        if (!bytes)
            continue;
        const StoredPathDocument type = StoredPathDocumentOf(file);
        CHECK(type != StoredPathDocument::None);
        std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        if (type == StoredPathDocument::Terrain) {
            const auto settings = TerrainFileSettings(*bytes);
            CHECK(settings.has_value());
            text = settings.value_or("{}");
        }
        nlohmann::json document = nlohmann::json::parse(text, nullptr, false);
        CHECK(!document.is_discarded());
        std::vector<std::string> stored; // every string naming a marker file
        const std::function<void(const nlohmann::json&)> collect = [&](const nlohmann::json& j) {
            if (j.is_string() && j.get_ref<const std::string&>().find(".marker") != std::string::npos)
                stored.push_back(j.get<std::string>());
            if (j.is_structured())
                for (const auto& child : j)
                    collect(child);
        };
        collect(document);
        found += stored.size();
        std::vector<std::string> visited;
        VisitDocumentPaths(type, document, [&](nlohmann::json& value, const StoredPathInfo&) {
            if (value.is_string())
                visited.push_back(value.get<std::string>());
        });
        for (const std::string& path : stored) {
            const bool listed = std::ranges::find(visited, path) != visited.end();
            if (!listed)
                std::printf("  %s: stored path '%s' is not visited\n", PathToUtf8(file.filename()).c_str(), path.c_str());
            CHECK(listed);
        }
    }
    CHECK(found == markers);

    // Every asset extension the engine reads: the ones above (and scenes, prefabs, glTF) store
    // paths, the others do not.
    for (const char* name : {"Level.scene.json", "Thing.uprefab", "Model.gltf", "Cue.ucue", "Fx.uparticle", "Anim.uanim", "Mat.umat",
                             "Inst.uminst", "Land.uterrain", "Graph.ugraph", "LAND.UTERRAIN"})
        CHECK(StoredPathDocumentOf(dir / name) != StoredPathDocument::None);
    CHECK(StoredPathDocumentOf(dir / "Scenes" / "Old.json") == StoredPathDocument::Scene);
    CHECK(StoredPathDocumentOf(dir / "Prefabs" / (std::string("Thing") + std::string(kPrefabExtension))) == StoredPathDocument::Scene);
    for (const std::string& name : {std::string("Ice") + std::string(kPhysicsMaterialExtension), std::string("Kind.uenum"),
                                   std::string("Data.ustruct"), std::string("Api.uinterface"), std::string("Level.unav"),
                                   std::string("Model.glb"), std::string("Tex.png"), std::string("Game.ungineproj")})
        CHECK(StoredPathDocumentOf(dir / name) == StoredPathDocument::None);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE(Terrain_FileSettingsRewriteKeepsThePayload)
{
    // Reference repair rewrites the JSON settings of a .uterrain in place: heights, splat weights,
    // holes and foliage maps after it must survive byte for byte; damaged files are refused.
    const fs::path dir  = TempDir("terrainsettings");
    const fs::path file = dir / "Land.uterrain";
    TerrainData    terrain = MakeFlatTerrain(17, 16.0f);
    for (std::size_t i = 0; i < terrain.heights.size(); ++i)
        terrain.heights[i] = static_cast<std::uint16_t>(i * 97);
    terrain.layers.front().albedo = PathToUtf8(dir / "Textures" / "grass.png");
    CHECK(SaveTerrain(file, terrain));
    const auto bytes = Vfs::Read(file);
    CHECK(bytes.has_value());
    if (!bytes)
        return;
    const auto settings = TerrainFileSettings(*bytes);
    CHECK(settings.has_value());
    nlohmann::json doc = nlohmann::json::parse(settings.value_or("{}"), nullptr, false);
    CHECK(doc["layers"][0]["albedo"] == "Textures/grass.png");
    doc["layers"][0]["albedo"] = "Ground/Long/Folder/Name/grass.png"; // longer: the payload moves
    const auto rewritten = ReplaceTerrainFileSettings(*bytes, doc.dump());
    CHECK(rewritten.has_value());
    if (!rewritten)
        return;
    WriteBytes(file, *rewritten);
    const auto loaded = LoadTerrain(file);
    CHECK(loaded.has_value());
    if (loaded) {
        CHECK(PathFromUtf8(loaded->layers.front().albedo) == (dir / "Ground" / "Long" / "Folder" / "Name" / "grass.png").lexically_normal());
        CHECK(loaded->heights == terrain.heights && loaded->splat == terrain.splat);
    }
    CHECK(TerrainFileSettings(std::span(*bytes).first(11)) == std::nullopt);  // no header
    CHECK(TerrainFileSettings(std::span(*bytes).first(20)) == std::nullopt);  // settings cut off
    CHECK(ReplaceTerrainFileSettings(Bytes("not a terrain file"), "{}") == std::nullopt);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Single topics replace the quality level, in both directions, but never exceed the scene.
TEST_CASE(GraphicsDetails_OnTopOfTheQuality)
{
    const auto limited = [](GraphicsQuality quality, const GraphicsDetails& details, SceneFeatures f = {}) {
        LimitQuality(f, quality, details);
        return f;
    };
    SceneFeatures scene;
    scene.ssr.enabled = scene.ao.enabled = scene.shadows.enabled = scene.fog.volumetric = true;
    GraphicsDetails details;
    CHECK(!limited(GraphicsQuality::Low, details, scene).ssr.enabled && !limited(GraphicsQuality::Low, details, scene).fog.volumetric);
    details[GraphicsTopic::Reflections] = DetailLevel::High;
    details[GraphicsTopic::Shadows]     = DetailLevel::Medium;
    SceneFeatures f = limited(GraphicsQuality::Low, details, scene);
    CHECK(f.ssr.enabled && f.ssr.maxSteps == scene.ssr.maxSteps && !f.ao.enabled);
    CHECK(f.shadows.resolution == std::min(scene.shadows.resolution, 2048u) && f.shadows.sunAngle == scene.shadows.sunAngle);
    SceneFeatures without = scene;
    without.ssr.enabled   = false; // the scene has none: stays so
    CHECK(!limited(GraphicsQuality::High, details, without).ssr.enabled);
    for (GraphicsTopic topic : {GraphicsTopic::Shadows, GraphicsTopic::AmbientOcclusion, GraphicsTopic::Reflections, GraphicsTopic::Fog, GraphicsTopic::AntiAliasing})
        details[topic] = DetailLevel::Off;
    f = limited(GraphicsQuality::High, details, scene);
    CHECK(!f.shadows.enabled && !f.localShadows.enabled && !f.ao.enabled && !f.ssr.enabled && !f.fog.volumetric && !f.taa.enabled);
    CHECK(f.culling.lodPixelError == scene.culling.lodPixelError);

    for (std::size_t i = 0; i < kGraphicsTopicCount; ++i) {
        const auto topic = static_cast<GraphicsTopic>(i);
        CHECK(GraphicsTopicFromString(ToString(topic)) == topic && HasLevel(topic, DetailLevel::Auto) && HasLevel(topic, DetailLevel::High));
        for (int l = 0; l < 9; ++l)
            CHECK(HasLevel(topic, Sanitized(topic, static_cast<DetailLevel>(l))));
        for (std::uint32_t q = 0; q < kGraphicsQualityCount; ++q) {
            const DetailLevel level = LevelOf(topic, static_cast<GraphicsQuality>(q));
            CHECK(level != DetailLevel::Auto && HasLevel(topic, level) && DetailLevelFromString(ToString(level)) == level);
            GraphicsDetails same; // Auto and the level it stands for draw the same
            same[topic]           = level;
            const SceneFeatures a = limited(static_cast<GraphicsQuality>(q), {}, scene), b = limited(static_cast<GraphicsQuality>(q), same, scene);
            CHECK(a.shadows.resolution == b.shadows.resolution && a.ao.enabled == b.ao.enabled && a.ao.stepsPerSide == b.ao.stepsPerSide &&
                  a.ssr.enabled == b.ssr.enabled && a.ssr.maxSteps == b.ssr.maxSteps && a.fog.volumetric == b.fog.volumetric &&
                  a.culling.lodPixelError == b.culling.lodPixelError && a.localShadows.maxLights == b.localShadows.maxLights);
        }
    }
    CHECK(!GraphicsTopicFromString("nothing") && !DetailLevelFromString(""));
}
