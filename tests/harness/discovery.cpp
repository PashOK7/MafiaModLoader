// Synthetic layouts exercise the resolver without a game, mod or process.
#include "discovery/match.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {
using namespace discovery;

struct Example {
    Modules modules;
    Image &p = modules[Game];
    std::array<Probe, 4> probes{};
    std::array<Edge, 3> edges{};
    std::array<std::string, 4> hashes;
    Rva caller = 48, callee = 192, storage = 672;
    static constexpr unsigned width = 16;

    void operand(Rva at, Rva dest, bool absolute) {
        uint32_t value = absolute ? static_cast<uint32_t>(p.base) + dest : dest - (at + 12);
        std::memcpy(&p.mapped[at + 8], &value, sizeof value);
    }
    void place(Rva pos, unsigned index, const char *name, uint16_t id, uint8_t flags, uint16_t link) {
        Bytes pattern(width);
        for (unsigned j = 0; j < width; ++j) pattern[j] = static_cast<uint8_t>(31 * (1 + index) + j);
        if (index) std::fill(pattern.begin() + 8, pattern.begin() + 12, 0);
        std::memcpy(&p.mapped[pos], pattern.data(), pattern.size());
        uint32_t a, b;
        std::memcpy(&a, pattern.data(), 4);
        std::memcpy(&b, pattern.data() + 4, 4);
        hashes[index] = hex(digest(pattern));
        auto &rule = probes[index];
        rule = {name, Game, flags, id, 0, 0, width, 0, ((a * 0x9e3779b1u) ^ b) * 0x85ebca77u,
                static_cast<uint16_t>(index ? index - 1 : 0), static_cast<uint16_t>(index != 0),
                hashes[index].c_str()};
        if (index) {
            const bool data = flags & Capture;
            edges[index - 1] = {8, 0, data ? Write : Text, link, nullptr, data && !p.amd64};
            operand(pos, data ? storage : callee, data && !p.amd64);
        }
    }
    explicit Example(bool wide) {
        p.amd64 = wide;
        p.base = wide ? 0x123450000ull : 0x730000u;
        p.sections = {{32, 512, 512, true, false}, {640, 960, 736, false, true}};
        p.mapped.resize(1024);
        if (wide) p.functions = {{caller, 144}, {callee, 256}};
        place(callee, 0, "callee", 1, wide ? Entry : 0, 0);
        place(caller, 1, "caller", 2, wide ? Entry : 0, 1);
        place(80, 2, "storage", 3, Capture, 3);
        place(112, 3, "storage", 3, Capture, 3);
    }
    Result run() const { return resolve(modules, {probes, edges}); }

    void move(Rva next) {
        std::memcpy(&p.mapped[next], &p.mapped[callee], width);
        std::fill_n(&p.mapped[callee], width, 0);
        operand(caller, next, false);
        if (p.amd64) p.functions.back() = {next, next + 64};
        callee = next;
    }
};

void checks(bool wide) {
    Example f(wide);
    const auto first = f.run();
    require(first.complete && first.links == 1 && first.resolved.at("storage").witnesses == 2 &&
            first.get("storage", Game) == f.storage, "initial agreement");
    f.move(336);
    f.p.base += 0x170000;
    f.storage += 80;
    f.operand(80, f.storage, !wide);
    f.operand(112, f.storage, !wide);
    auto moved = f.run();
    require(moved.complete && moved.get("caller", Game) == f.caller &&
            moved.get("callee", Game) == f.callee && moved.get("storage", Game) == f.storage, "relocation");

    f.operand(80, f.storage + 4, !wide);
    require(!f.run().complete && !f.run().resolved.contains("storage"), "conflicting globals");
    f.operand(80, f.storage, !wide);
    f.operand(f.caller, f.callee + 1, false);
    require(!f.run().complete && f.run().rejected.contains("caller"), "edge validation");
    f.operand(f.caller, f.callee, false);
    f.p.sections[0].writable = true;
    require(!f.run().complete, "writable instructions");
    f.p.sections[0].writable = false;
    f.p.sections[1].writable = false;
    require(!f.run().complete, "unexpectedly read-only global");
    f.p.sections[1].writable = true;
    f.p.mapped[f.callee + 14] ^= 1;
    require(!f.run().complete, "seed alone is insufficient");
    f.p.mapped[f.callee + 14] ^= 1;
    std::memcpy(&f.p.mapped[416], &f.p.mapped[f.callee], f.width);
    if (wide) {
        require(f.run().complete, "unowned code cannot be an entry");
        f.p.functions.push_back({416, 480});
    }
    const auto duplicate = f.run();
    require(!duplicate.complete && duplicate.rejected.at("callee") == "ambiguous instructions",
            "ambiguous entry");
}

void filenames() {
    require(wideLeaf("Test Game.exe") == L"Test Game.exe" && wideLeaf("\xd0\x98.exe") == L"\u0418.exe",
            "UTF-8 game name");
    for (auto *bad : {"../game.exe", "game.exe:copy.exe", "folder\\game.exe", "NUL.exe",
                      "prn.exe", "LPT2.windows.exe", " invalid.exe", "\xff.exe", ".exe"})
        require(!safeLeaf(bad, ".exe"), "unexpected game file name");
    Image p;
    p.amd64 = true;
    p.imports = {{"Mix.dll", "Open", 1}, {"mix.DLL", "Close", 2}};
    require(p.provider({"Open", "Close"}) == "Mix.dll", "case insensitive import group");
    p.imports.back().module = "second.dll";
    try { p.provider({"Open", "Close"}); }
    catch (const std::runtime_error &) { return; }
    throw std::runtime_error("split provider accepted");
}
} // namespace

int main() {
    try {
        checks(false);
        checks(true);
        filenames();
        std::puts("Discovery checks passed");
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
