// Shared validation for the stand-alone launcher and an in-game ASI host.
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <execution>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "json.hpp"
#include "hf1_profile.h"
#include "hf1_resolve.h"

namespace hf1::boot {
namespace fs = std::filesystem;
using Json = nlohmann::json;

inline bool matches(const fs::path &path, const std::string &expected) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    auto length = file.tellg();
    if (length <= 0 || length > 32 * 1024 * 1024) return false;
    std::vector<unsigned char> data(static_cast<size_t>(length));
    if (!file.seekg(0).read(reinterpret_cast<char *>(data.data()), length)) return false;
    unsigned char hash[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, data.data(), static_cast<ULONG>(data.size()),
                   hash, sizeof hash) != 0) return false;
    constexpr char digits[] = "0123456789abcdef";
    std::string actual;
    for (auto v : hash) {
        actual += digits[v >> 4];
        actual += digits[v & 15];
    }
    return actual == expected;
}

struct Options {
    bool looseFiles = false;
    bool preloadArchives = true;
    int player = -1;
};

inline std::wstring options(const fs::path &settings, Options &result) {
    auto &[looseFiles, preloadArchives, player] = result;
    if (fs::exists(settings)) {
        const auto config = Json::parse(std::ifstream(settings), nullptr, false);
        if (!config.is_object()) return L"Expected an object in mml\\launcher.json.";
        for (auto key : {"loose_files", "preload_archives"})
            if (config.contains(key) && !config.at(key).is_boolean())
                return L"Expected boolean switches in mml\\launcher.json.";
        looseFiles = config.value("loose_files", false);
        preloadArchives = config.value("preload_archives", true);
        if (player < 0 && config.contains("profile")) {
            if (!config.at("profile").is_number_unsigned() || config.at("profile") > 999u)
                return L"Expected a profile number from 0 to 999 in mml\\launcher.json.";
            player = config.at("profile").get<int>();
        }
    }

    return {};
}

inline std::string executable(const Json &manifest) {
    if (manifest.at("build") != "mafia-re-x64" || manifest.at("schema") != 1) return {};
    auto name = manifest.contains("discovery")
        ? manifest.at("discovery").at("modules").at("game").get<std::string>() : std::string("Game.exe");
    return discovery::safeLeaf(name, ".exe") ? name : std::string{};
}

// A package can explicitly support multiple *sibling* games. Never relax
// the pinned identity of the selected executable. Every sibling still has
// to satisfy the complete x64 resolver and the host's live checks.
inline std::wstring validate(const fs::path &dir, const fs::path &runtime, const Json &manifest,
                             const std::string &name, bool sibling = false, bool parallel = true) {
    struct Check {
        fs::path path;
        std::string hash;
        bool ok = false;
    };
    std::vector<Check> files;
    if (sibling || manifest.contains("discovery")) {
        // The marker names the selected game. Validate the installed
        // program and derive the dependencies before trusting the marker.
        auto read = discovery::siblings(dir.native());
        auto modules = discovery::identify(discovery::Image::parse(name, read(name)), read);
        auto plan = hf1::inspect(modules, read);
        if (plan.profile.is_null() || (!sibling && plan.identity != manifest.at("discovery")))
            return L"Game modules changed. Inspect the installation before updating the loader.";
    } else {
        const auto profile = Json::parse(hf1::profileJson);
        for (const auto &[file, hash] : profile.at("images").items())
            files.push_back({dir / file, hash.get<std::string>()});
    }
    for (auto file : {"MmlEngine.dll", "MmlD3D8.dll", "MmlD3D9.dll"})
        files.push_back({runtime / file, manifest.at("files").at(file).get<std::string>()});
    auto check = [](Check &item) noexcept {
        try { item.ok = matches(item.path, item.hash); }
        catch (...) { item.ok = false; }
    };
    if (parallel) std::for_each(std::execution::par, files.begin(), files.end(), check);
    else std::for_each(files.begin(), files.end(), check);
    for (const auto &item : files)
        if (!item.ok) return L"Unexpected or unreadable file: " + item.path.wstring();
    return {};
}
} // namespace hf1::boot
