// Read-only entry point for local installers, support reports and offline tests.
#include "discovery/image.h"
#include "discovery/retail_report.h"
#include "json.hpp"
#ifdef _WIN64
#include "hf1_resolve.h"
#endif
#include <filesystem>
#include <iostream>
#include <fcntl.h>
#include <io.h>

namespace {
namespace fs = std::filesystem;
using namespace discovery;
using Json = nlohmann::json;

uint32_t integer() {
    uint32_t n;
    if (!std::cin.read(reinterpret_cast<char *>(&n), sizeof n)) throw std::runtime_error("short module stream");
    return n;
}

// Test and archive input. Each record is length-prefixed. The first is
// the game, subsequent records supply its siblings strictly by base name.
Read supplied(std::string &game) {
    _setmode(_fileno(stdin), _O_BINARY);
    uint32_t count = integer();
    require(count && count <= 64, "invalid module count");
    std::map<std::string, Bytes> files;
    size_t budget = 128u << 20;
    for (uint32_t j = 0; j < count; ++j) {
        uint32_t n = integer(), size = integer();
        require(n && n <= 200 && size && size <= limit && size <= budget, "invalid module record");
        budget -= size;
        std::string name(n, '\0');
        std::cin.read(name.data(), n);
        require(safeLeaf(name, j ? ".dll" : ".exe"), "invalid input name");
        if (!j) game = name;
        Bytes bytes(size);
        if (!std::cin.read(reinterpret_cast<char *>(bytes.data()), size)) throw std::runtime_error("truncated module");
        require(files.emplace(lower(name), std::move(bytes)).second, "duplicate module");
    }
    return [files = std::move(files)](const std::string &name) {
        auto i = files.find(lower(name));
        require(i != files.end(), "missing input " + name);
        return i->second;
    };
}

Json inspect(const fs::path &argument, bool detail) {
    std::string game;
    Read read;
    if (argument == L"--stdin") read = supplied(game);
    else {
        const auto leaf = argument.filename().u8string();
        game.assign(reinterpret_cast<const char *>(leaf.data()), leaf.size());
        read = siblings(argument.parent_path().native());
    }
    const auto modules = identify(Image::parse(game, read(game)), read);
    if (!modules[Game].amd64) return retail::describe(modules, retail::inspect(modules), detail);
#ifdef _WIN64
    auto plan = hf1::inspect(modules, read, detail);
    auto report = std::move(plan.identity);
    report["machine"] = "x64";
    report.update(plan.report);
    return report;
#else
    throw std::runtime_error("inspect an AMD64 installation with the x64 MmlResolve build");
#endif
}
}

int wmain(int argc, wchar_t **argv) {
    try {
        bool detail = argc == 3 && std::wstring_view(argv[1]) == L"--detail";
        require(argc == 2 || detail, "usage: MmlResolve [--detail] <game executable> | --stdin");
        std::cout << inspect(argv[argc - 1], detail).dump() << "\n";
        return 0;
    } catch (const std::exception &e) {
        std::cout << Json({{"error", e.what()}}).dump(-1, ' ', false, Json::error_handler_t::replace) << "\n";
        return 1;
    }
}
