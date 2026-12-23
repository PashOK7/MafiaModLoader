// Read-only PE inspection. The host and the offline inspector use the same
// parser. Inspecting a package never loads the candidate game or its DLLs.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace discovery {
using Bytes = std::vector<uint8_t>;
using View = std::span<const uint8_t>;
using Digest = std::array<uint8_t, 32>;
using Rva = uint32_t;
enum Role : uint8_t { Game, Scene, Archive, Controller, Roles };
constexpr const char *names[] = {"game", "scene", "archive", "controller"};
constexpr size_t limit = 32u << 20;

struct Section {
    Rva start, end, rawEnd;
    bool code, writable;
};
struct Import {
    std::string module, name;
    Rva slot;
};
struct Range {
    Rva begin, end;
};

Digest digest(View bytes);
std::string hex(View bytes);
std::string lower(std::string s);
bool safeLeaf(std::string_view s, std::string_view suffix);
std::wstring wideLeaf(std::string_view name);
void require(bool ok, const std::string &message);

struct Image {
    std::string file, fingerprint;
    bool amd64 = false, dll = false;
    uint64_t base = 0;
    Bytes mapped;
    std::vector<Section> sections;
    std::vector<Import> imports;
    std::map<std::string, Rva, std::less<>> exports;
    std::map<std::string, std::string, std::less<>> forwarders;
    std::vector<Range> functions;

    static Image parse(std::string name, View raw);
    const Section *section(Rva at, size_t count = 1) const;
    const Range *function(Rva at) const;
    const Import *slot(Rva rva) const;
    const Import *thunk(Rva rva) const;
    View bytes(Rva at, size_t count) const;
    bool code(Rva at, size_t count = 1) const;
    std::string provider(std::initializer_list<std::string_view> symbols) const;
};

using Read = std::function<Bytes(const std::string &)>;
using Modules = std::array<Image, Roles>;
Modules identify(Image game, const Read &read);
std::string saveFolder(const Image &game);
Image dependency(const Image &from, const std::string &file, const Read &read);
Read siblings(std::wstring dir);
} // namespace discovery
