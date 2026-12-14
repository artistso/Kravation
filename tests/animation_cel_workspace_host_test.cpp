#include "animation/cel_workspace_session.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>

using namespace animation;
namespace fs = std::filesystem;

static std::vector<std::uint8_t> tile(unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<char> raw(TILE_BYTE_SIZE);
    for (auto& byte : raw) byte = static_cast<char>(rng());
    std::vector<std::uint8_t> result(LZ4_compressBound(static_cast<int>(raw.size())));
    int n = LZ4_compress_default(raw.data(), reinterpret_cast<char*>(result.data()),
                                  static_cast<int>(raw.size()), static_cast<int>(result.size()));
    assert(n > 0); result.resize(static_cast<std::size_t>(n));
    return result;
}

int main() {
    char temp[] = "/tmp/kravation-cel-workspace-XXXXXX";
    assert(mkdtemp(temp));
    fs::path root(temp);
    ProjectIndex initial;
    initial.width = 512; initial.height = 256; initial.settings = {120, 24, 1};
    initial.tracks = {{1, "Ink", {}}, {2, "Color", {}}};
    assert(commitCelProject(root, initial) == CommitResult::Committed);
    auto original = tile(1), edited = tile(2), collision = tile(3);
    auto setup = CelEditSession::open(root);
    assert(setup && setup->createCel(10));
    assert(setup->setTile(10, 0, 0, 100, original));
    assert(setup->setExposure(1, 0, 4, 10));
    assert(setup->setExposure(2, 0, 1, 10));
    assert(setup->commit() == EditCommitResult::Committed);
    setup.reset();
    assert(!CelWorkspaceSession::open(root, 99, 0));
    assert(!CelWorkspaceSession::open(root, 1, 120));
    auto work = CelWorkspaceSession::open(root, 1, 1);
    assert(work && work->usable() && !work->dirty());
    ResolvedCel active; std::vector<std::uint8_t> bytes;
    assert(work->activeCel(active) && active.id == 10);
    assert(work->readTile(0, 0, bytes) && bytes == original);
    assert(!work->makeCel(10, true) && !work->dirty());
    // Split one frame from the hold; duplicate is copy-on-write.
    assert(work->makeCel(11, true) && work->dirty());
    assert(work->activeCel(active) && active.id == 11);
    assert(work->readTile(0, 0, bytes) && bytes == original);
    assert(!work->setTile(3, 0, 101, edited));
    assert(work->setTile(0, 0, 101, edited));
    assert(work->switchTo(9, 0) == SwitchResult::InvalidTarget);
    assert(work->frame() == 1 && work->dirty());
    // A valid switch persists the previous cel before selecting another one.
    assert(work->switchTo(1, 2) == SwitchResult::Switched && !work->dirty());
    assert(work->activeCel(active) && active.id == 10);
    assert(work->readTile(0, 0, bytes) && bytes == original);
    auto check = CelEditSession::open(root);
    assert(check && check->resolve(1, 1, active) && active.id == 11);
    assert(check->readTile(11, 0, 0, bytes) && bytes == edited);
    assert(check->resolve(1, 0, active) && active.id == 10);
    assert(check->resolve(1, 2, active) && active.id == 10);
    assert(check->resolve(2, 0, active) && active.id == 10);
    check.reset();
    assert(work->switchTo(1, 4) == SwitchResult::Switched);
    assert(work->activeCel(active) && active.id == kBlankCel);
    bytes = {42};
    assert(!work->readTile(0, 0, bytes) && bytes == std::vector<std::uint8_t>{42});
    assert(!work->makeCel(12, true) && !work->setTile(0, 0, 102, edited));
    assert(work->makeCel(12, false));
    assert(work->activeCel(active) && active.id == 12 && active.tiles.empty());
    assert(work->readTile(0, 0, bytes) && bytes.empty());
    assert(work->setTile(1, 0, 102, edited));
    // A failed commit retains selection and staged pixels for retry.
    assert(putCelBlob(root, 102, collision));
    assert(work->switchTo(1, 0) == SwitchResult::SaveFailed);
    assert(work->frame() == 4 && work->dirty());
    assert(work->readTile(1, 0, bytes) && bytes == edited);
    assert(work->setTile(1, 0, 103, edited));
    assert(work->switchTo(1, 0) == SwitchResult::Switched);
    assert(work->switchTo(1, 4) == SwitchResult::Switched);
    assert(work->readTile(1, 0, bytes) && bytes == edited);
    assert(work->eraseTile(1, 0));
    assert(work->save() == EditCommitResult::Committed && !work->dirty());
    assert(work->readTile(1, 0, bytes) && bytes.empty());
    // Corrupt destination is refused before pending source is published.
    assert(work->setTile(1, 0, 104, edited));
    { std::ofstream file(root / "animation/blobs/100.lz4", std::ios::binary | std::ios::trunc); file << "bad"; }
    assert(work->switchTo(1, 0) == SwitchResult::InvalidTarget);
    assert(work->frame() == 4 && work->dirty());
    assert(work->readTile(1, 0, bytes) && bytes == edited);
    fs::remove(root / "animation/blobs/100.lz4");
    assert(putCelBlob(root, 100, original));
    assert(work->switchTo(1, 0) == SwitchResult::Switched);
    work.reset();
    auto reopened = CelWorkspaceSession::open(root, 1, 4);
    assert(reopened && reopened->activeCel(active) && active.id == 12);
    assert(reopened->readTile(1, 0, bytes) && bytes == edited);
    // The optimistic conflict guard detects an independently changed index.
    assert(reopened->setTile(1, 0, 105, original));
    auto other = CelEditSession::open(root);
    assert(other && other->createCel(13) && other->commit() == EditCommitResult::Committed);
    assert(reopened->switchTo(1, 0) == SwitchResult::Conflict);
    assert(reopened->frame() == 4 && reopened->dirty());
    assert(reopened->readTile(1, 0, bytes) && bytes == original);
    auto last = CelEditSession::open(root);
    assert(last && last->readTile(12, 1, 0, bytes) && bytes == edited);
    fs::remove_all(root);
    std::cout << "animation cel workspace tests passed\n";
}
