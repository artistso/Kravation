#include "animation/cel_store.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <random>

using namespace animation;
namespace fs = std::filesystem;

static void putFile(const fs::path& p, const std::vector<std::uint8_t>& data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    assert(f.good());
}
int main() {
    char dir[] = "/tmp/kravation-cel-XXXXXX";
    assert(mkdtemp(dir));
    fs::path root(dir);
    std::vector<char> raw(TILE_BYTE_SIZE);
    std::mt19937 random(8);
    for (auto& c : raw) c = static_cast<char>(random());
    std::vector<std::uint8_t> blob(LZ4_compressBound(static_cast<int>(raw.size())));
    int size = LZ4_compress_default(raw.data(), reinterpret_cast<char*>(blob.data()), static_cast<int>(raw.size()), static_cast<int>(blob.size()));
    assert(size > 0); blob.resize(static_cast<std::size_t>(size));
    assert(putCelBlob(root, 7, blob));
    assert(putCelBlob(root, 7, blob));
    auto different = blob; different[5] ^= 1;
    assert(!putCelBlob(root, 7, different));
    assert(!putCelBlob(root, 8, {1, 2, 3}));
    ProjectIndex project;
    project.width = 300; project.height = 256;
    project.settings = {60, 24000, 1001};
    project.cels = {{42, {{1, 0, 7, static_cast<std::uint32_t>(blob.size()), animationCrc32(blob.data(), blob.size())}}}, {43, {{0, 0, 7, static_cast<std::uint32_t>(blob.size()), animationCrc32(blob.data(), blob.size())}}}};
    project.tracks = {{4, "Ink", {{0, 4, 42}, {7, 15, 43}}}};
    assert(commitCelProject(root, project) == CommitResult::Committed);
    ProjectIndex loaded;
    assert(loadCelProject(root, loaded));
    assert(loaded.width == 300 && loaded.settings.fpsDenominator == 1001 && loaded.cels.size() == 2);
    assert(loaded.tracks[0].exposures[1].start == 7 && loaded.tracks[0].exposures[1].cel == 43);
    auto bad = project; bad.tracks[0].exposures[1].cel = 99;
    assert(commitCelProject(root, bad) == CommitResult::NotCommitted);
    assert(loadCelProject(root, loaded) && loaded.tracks[0].exposures[1].cel == 43);
    bad = project; bad.cels[0].tiles[0].x = 2; assert(!validProjectIndex(bad));
    bad = project; bad.cels[1].tiles[0].checksum++; assert(!validProjectIndex(bad));
    bad = project; bad.tracks[0].exposures[1].start = 3; assert(!validProjectIndex(bad));
    std::vector<std::uint8_t> encoded;
    assert(encodeProjectIndex(project, encoded));
    for (std::size_t n = 0; n < encoded.size(); ++n) {
        std::vector<std::uint8_t> truncated(encoded.begin(), encoded.begin() + n);
        assert(!decodeProjectIndex(truncated, loaded));
    }
    auto corrupt = encoded; corrupt[9] ^= 1;
    assert(!decodeProjectIndex(corrupt, loaded));
    auto future = encoded; future[7] = '2';
    assert(!decodeProjectIndex(future, loaded));
    putFile(root / "animation" / "index.bin", future);
    assert(!loadCelProject(root, loaded));
    assert(commitCelProject(root, project) == CommitResult::NotCommitted);
    putFile(root / "animation" / "index.bin", encoded);
    putFile(root / "animation" / "blobs" / "7.lz4", different);
    assert(!loadCelProject(root, loaded));
    assert(commitCelProject(root, project) == CommitResult::NotCommitted);
    putFile(root / "animation" / "blobs" / "7.lz4", blob);
    project.tracks[0].exposures[0].end = 5;
    assert(commitCelProject(root, project) == CommitResult::Committed);
    assert(loadCelProject(root, loaded) && loaded.tracks[0].exposures[0].end == 5);
    fs::remove_all(root);
    std::cout << "animation storage tests passed\n";
}
