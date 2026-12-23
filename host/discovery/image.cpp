#include "image.h"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstring>
#include <set>
#include <stdexcept>

namespace discovery {
void require(bool ok, const std::string &message) {
    if (!ok) throw std::runtime_error(message);
}

Digest digest(View bytes) {
    Digest out{};
    if (bytes.size() > UINT32_MAX || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), out.data(), 32) != 0)
        throw std::runtime_error("cannot fingerprint module");
    return out;
}

std::string hex(View bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string s(bytes.size() * 2, '0');
    size_t i = 0;
    for (auto v : bytes) {
        s[i++] = digits[v >> 4];
        s[i++] = digits[v & 15];
    }
    return s;
}

std::string lower(std::string s) {
    for (char &c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}

bool safeLeaf(std::string_view s, std::string_view suffix) {
    if (s.size() <= suffix.size() || s.size() > 200 || s.front() == '.' || s.front() == ' ') return false;
    // PE import names remain ASCII. The game itself can have a UTF-8 filename.
    for (unsigned char c : s) if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || std::string_view("_. -()").find(static_cast<char>(c)) != std::string_view::npos ||
        (suffix == ".exe" && c >= 128))) return false;
    if (suffix == ".exe" && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                                  static_cast<int>(s.size()), nullptr, 0)) return false;
    const auto name = lower(std::string(s));
    const auto stem = name.substr(0, name.find('.'));
    if (stem.back() == ' ' || stem == "con" || stem == "nul" || stem == "aux" || stem == "prn" ||
        (stem.size() == 4 && (stem.starts_with("lpt") || stem.starts_with("com")) &&
         stem.back() >= '0' && stem.back() <= '9')) return false;
    return name.ends_with(suffix);
}

std::wstring wideLeaf(std::string_view name) {
    require(safeLeaf(name, ".exe") || safeLeaf(name, ".dll"), "invalid PE file name");
    std::wstring result(name.size(), L'\0');
    auto n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()),
                                 result.data(), static_cast<int>(result.size()));
    require(n > 0, "invalid UTF-8 filename");
    result.resize(n);
    return result;
}

Read siblings(std::wstring dir) {
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    return [dir = std::move(dir)](const std::string &file) {
        const auto path = dir + wideLeaf(file);
        // Inspect the same handle we read. Never follow a sibling symlink.
        struct Handle {
            HANDLE value;
            ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
        } input{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        require(input.value != INVALID_HANDLE_VALUE && GetFileType(input.value) == FILE_TYPE_DISK &&
                GetFileInformationByHandle(input.value, &info) &&
                !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
                "missing or linked module " + file);
        require(!info.nFileSizeHigh && info.nFileSizeLow && info.nFileSizeLow <= limit,
                "invalid file length for " + file);
        Bytes data(info.nFileSizeLow);
        DWORD received = 0;
        require(ReadFile(input.value, data.data(), info.nFileSizeLow, &received, nullptr) &&
                received == info.nFileSizeLow, "short file " + file);
        return data;
    };
}

const Section *Image::section(Rva at, size_t count) const {
    for (const auto &s : sections)
        if (s.start <= at && at < s.end && count <= s.end - at) return &s;
    return nullptr;
}

bool Image::code(Rva at, size_t count) const {
    const auto *s = section(at, count);
    return s && s->code && !s->writable && at < s->rawEnd && count <= s->rawEnd - at;
}

View Image::bytes(Rva at, size_t count) const {
    auto *s = section(at, count);
    if (!s || at >= s->rawEnd || count > s->rawEnd - at)
        throw std::runtime_error(file + " contains an invalid PE reference");
    return View(mapped).subspan(at, count);
}

const Range *Image::function(Rva at) const {
    auto i = std::upper_bound(functions.begin(), functions.end(), at,
                              [](Rva x, const Range &f) { return x < f.begin; });
    if (i == functions.begin()) return nullptr;
    --i;
    return at < i->end ? &*i : nullptr;
}

const Import *Image::slot(Rva rva) const {
    auto i = std::lower_bound(imports.begin(), imports.end(), rva,
                              [](const Import &s, Rva x) { return s.slot < x; });
    return i != imports.end() && i->slot == rva ? &*i : nullptr;
}

const Import *Image::thunk(Rva rva) const {
    if (!code(rva, 6) || mapped[rva] != 0xff || mapped[rva + 1] != 0x25) return nullptr;
    Rva value;
    memcpy(&value, mapped.data() + rva + 2, 4);
    return slot(amd64 ? rva + 6 + value : value - static_cast<Rva>(base));
}

namespace {
template<class T> T get(View bytes, size_t pos = 0) {
    if (pos > bytes.size() || sizeof(T) > bytes.size() - pos) throw std::runtime_error("truncated PE");
    T t;
    memcpy(&t, bytes.data() + pos, sizeof t);
    return t;
}

std::string stringAt(const Image &p, Rva at) {
    auto *s = p.section(at);
    if (!s || at >= s->rawEnd) throw std::runtime_error(p.file + " has an invalid PE name RVA");
    const auto *a = reinterpret_cast<const char *>(p.mapped.data() + at);
    const auto *b = static_cast<const char *>(memchr(a, 0, (std::min)(s->rawEnd - at, 1024u)));
    if (!b || b == a) throw std::runtime_error(p.file + " has an invalid PE name");
    return {a, b};
}

void readImports(Image &p, IMAGE_DATA_DIRECTORY d) {
    if (!d.Size) return;
    auto list = p.bytes(d.VirtualAddress, d.Size);
    Rva step = p.amd64 ? 8 : 4;
    for (size_t j = 0; j < 256; ++j) {
        auto imp = get<IMAGE_IMPORT_DESCRIPTOR>(list, j * sizeof(IMAGE_IMPORT_DESCRIPTOR));
        if (!imp.Name && !imp.FirstThunk && !imp.OriginalFirstThunk) {
            std::sort(p.imports.begin(), p.imports.end(), [](const auto &a, const auto &b) { return a.slot < b.slot; });
            for (size_t n = 1; n < p.imports.size(); ++n)
                if (p.imports[n - 1].slot == p.imports[n].slot) throw std::runtime_error("duplicate PE import slot");
            return;
        }
        auto file = stringAt(p, imp.Name);
        Rva name = imp.OriginalFirstThunk ? imp.OriginalFirstThunk : imp.FirstThunk;
        Rva slot = imp.FirstThunk;
        if (!name || !slot || (slot % step)) throw std::runtime_error("invalid PE imports");
        for (;; name += step, slot += step) {
            if (p.imports.size() >= 8192) throw std::runtime_error("too many PE imports");
            auto data = p.bytes(name, step);
            auto value = p.amd64 ? get<uint64_t>(data) : get<uint32_t>(data);
            if (!value) break;
            p.bytes(slot, step);
            std::string symbol;
            if (value & (1ull << (step * 8 - 1))) symbol = "#" + std::to_string(value & 65535);
            else {
                if (value >= p.mapped.size()) throw std::runtime_error("invalid PE import RVA");
                symbol = stringAt(p, static_cast<Rva>(value) + 2);
            }
            p.imports.push_back({file, std::move(symbol), slot});
        }
    }
    throw std::runtime_error("unterminated PE imports");
}

void readExports(Image &p, IMAGE_DATA_DIRECTORY d) {
    if (!d.Size) return;
    auto exp = get<IMAGE_EXPORT_DIRECTORY>(p.bytes(d.VirtualAddress, d.Size));
    if (!exp.NumberOfNames) return;
    require(exp.NumberOfFunctions <= 65536 && exp.NumberOfNames <= 65536, "too many PE exports");
    auto namesIn = p.bytes(exp.AddressOfNames, exp.NumberOfNames * 4);
    auto ordinals = p.bytes(exp.AddressOfNameOrdinals, exp.NumberOfNames * 2);
    auto functions = p.bytes(exp.AddressOfFunctions, exp.NumberOfFunctions * 4);
    for (size_t i = 0; i < exp.NumberOfNames; ++i) {
        auto name = stringAt(p, get<Rva>(namesIn, 4 * i));
        auto address = get<Rva>(functions, get<uint16_t>(ordinals, 2 * i) * 4u);
        if (!p.exports.emplace(name, address).second) throw std::runtime_error("duplicate PE export");
        if (address >= d.VirtualAddress && address - d.VirtualAddress < d.Size)
            p.forwarders.emplace(name, stringAt(p, address));
    }
}

template<class Opt> void inspect(Image &p, View raw, size_t at, const IMAGE_FILE_HEADER &fh) {
    auto o = get<Opt>(raw, at);
    require(fh.SizeOfOptionalHeader >= sizeof o && o.NumberOfRvaAndSizes >= 4 &&
            o.Magic == (p.amd64 ? IMAGE_NT_OPTIONAL_HDR64_MAGIC : IMAGE_NT_OPTIONAL_HDR32_MAGIC),
            "machine and optional header disagree");
    size_t entries = at + fh.SizeOfOptionalHeader;
    require(o.SizeOfImage && o.SizeOfImage <= (64u << 20) && fh.NumberOfSections &&
            fh.NumberOfSections <= 96 && o.SizeOfHeaders >= entries + fh.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) &&
            o.SizeOfHeaders <= raw.size(), "invalid PE section table");
    p.base = o.ImageBase;
    p.mapped.resize(o.SizeOfImage);
    for (size_t j = 0; j < fh.NumberOfSections; ++j) {
        auto s = get<IMAGE_SECTION_HEADER>(raw, entries + j * sizeof(IMAGE_SECTION_HEADER));
        Rva start = s.VirtualAddress, off = s.PointerToRawData, size = s.SizeOfRawData;
        Rva length = s.Misc.VirtualSize ? s.Misc.VirtualSize : size;
        if (!length) continue;
        require(start >= o.SizeOfHeaders && start < o.SizeOfImage && length <= o.SizeOfImage - start &&
                (!size || (off >= o.SizeOfHeaders && off <= raw.size() && size <= raw.size() - off)),
                p.file + " has an invalid PE section");
        for (auto &other : p.sections)
            require(start >= other.end || start + length <= other.start, "overlapping virtual sections");
        auto copied = (std::min)(length, size);
        if (copied) memcpy(p.mapped.data() + start, raw.data() + off, copied);
        p.sections.push_back({start, start + length, start + copied,
            (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0, (s.Characteristics & IMAGE_SCN_MEM_WRITE) != 0});
    }
    readImports(p, o.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]);
    readExports(p, o.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT]);
    auto d = o.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (p.amd64 && d.Size) {
        require(d.Size % 12 == 0 && d.Size <= 12 * 256 * 1024, "invalid AMD64 function table");
        View rows = p.bytes(d.VirtualAddress, d.Size);
        for (size_t i = 0; i < d.Size; i += 12) {
            Rva begin = get<Rva>(rows, i), end = get<Rva>(rows, i + 4), info = get<Rva>(rows, i + 8);
            if (end <= begin || (!p.functions.empty() && p.functions.back().end > begin) ||
                !p.code(begin, end - begin) || !p.section(info, 4))
                throw std::runtime_error(p.file + " has an invalid AMD64 function range");
            p.functions.push_back({begin, end});
        }
    }
}

std::string_view undecorate(std::string_view name, bool amd64) {
    if (amd64 || name.empty() || name.front() != '_') return name;
    auto at = name.rfind('@');
    if (at == name.npos || at < 2 || at + 1 == name.size() || name.find_first_not_of("0123456789", at + 1) != name.npos)
        return name;
    return name.substr(1, at - 1);
}
} // namespace

Image Image::parse(std::string name, View raw) {
    Image p;
    p.file = std::move(name);
    require(raw.size() <= limit && get<uint16_t>(raw) == IMAGE_DOS_SIGNATURE, p.file + " is not a PE file");
    auto nt = get<Rva>(raw, 0x3c);
    require(nt >= 64 && get<Rva>(raw, nt) == IMAGE_NT_SIGNATURE, "invalid NT header");
    auto fh = get<IMAGE_FILE_HEADER>(raw, nt + 4);
    p.dll = (fh.Characteristics & IMAGE_FILE_DLL) != 0;
    p.amd64 = fh.Machine == IMAGE_FILE_MACHINE_AMD64;
    require((p.amd64 || fh.Machine == IMAGE_FILE_MACHINE_I386) &&
            (fh.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE), "expected an x86 or x64 executable image");
    auto at = nt + 4 + sizeof fh;
    if (p.amd64) inspect<IMAGE_OPTIONAL_HEADER64>(p, raw, at, fh);
    else inspect<IMAGE_OPTIONAL_HEADER32>(p, raw, at, fh);
    p.fingerprint = hex(digest(raw));
    return p;
}

std::string Image::provider(std::initializer_list<std::string_view> symbols) const {
    std::string fileName;
    for (auto symbol : symbols) {
        const Import *found = nullptr;
        for (const auto &i : imports) {
            if (undecorate(i.name, amd64) != symbol) continue;
            if (found) throw std::runtime_error(file + " imports an ambiguous " + std::string(symbol));
            found = &i;
        }
        require(found && safeLeaf(found->module, ".dll"), file + " lacks a local provider for " + std::string(symbol));
        if (fileName.empty()) fileName = found->module;
        require(lower(found->module) == lower(fileName), file + " splits an engine import group");
    }
    return fileName;
}

namespace {
void checkImports(const Image &from, const Image &to) {
    const auto key = lower(to.file);
    for (auto &i : from.imports) if (lower(i.module) == key) {
        auto e = to.exports.find(i.name);
        require(e != to.exports.end() && to.code(e->second), to.file + " lacks a local export for " + i.name);
    }
}
} // namespace

Image dependency(const Image &from, const std::string &file, const Read &read) {
    require(safeLeaf(file, ".dll"), "unsafe library name");
    auto p = Image::parse(file, read(file));
    require(p.dll && p.amd64 == from.amd64, "machine or DLL mismatch for " + file);
    checkImports(from, p);
    return p;
}

std::string saveFolder(const Image &game) {
    std::string folder;
    for (std::string_view suffix : {"\\mafia%03d.sav", "\\mafia%03d.%03d", game.amd64 ? "\\quick64.tmp" : "\\mr%03u.sav"}) {
        std::set<std::string> candidates;
        for (auto &section : game.sections) {
            if (section.code || section.start == section.rawEnd) continue;
            std::string_view s(reinterpret_cast<const char *>(game.mapped.data() + section.start),
                               section.rawEnd - section.start);
            size_t pos = 0;
            while ((pos = s.find(suffix, pos)) != s.npos) {
                size_t start = pos;
                while (start && s[start - 1] && pos - start <= 64) --start;
                auto part = s.substr(start, pos - start);
                pos += suffix.size();
                if (pos == s.size() || s[pos] || part.size() > 64 || part.empty() ||
                    part.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789-") != part.npos)
                    continue;
                if (safeLeaf(std::string(part) + ".dll", ".dll")) candidates.emplace(part);
            }
        }
        require(candidates.size() == 1 && (folder.empty() || folder == *candidates.begin()),
                "missing or conflicting game save paths");
        folder = *candidates.begin();
    }
    return folder;
}

Modules identify(Image game, const Read &read) {
    require(!game.dll && safeLeaf(game.file, ".exe"), "expected a game executable");
    const auto scene = game.provider({"I3DGetDriver", "ISndGetDriver", "GetIGraph"});
    const auto archive = game.provider({"dtaOpen", "dtaRead", "dtaClose", "dtaSeek"});
    const auto controller = game.provider({"CreateJoyBase"});
    require(std::set{lower(scene), lower(archive), lower(controller)}.size() == 3, "overlapping engine module roles");
    auto ls = dependency(game, scene, read);
    auto rw = dependency(game, archive, read);
    require(lower(ls.provider({"dtaOpen", "dtaRead", "dtaClose", "dtaSeek"})) == lower(archive),
            "game and renderer use different archive libraries");
    checkImports(ls, rw);
    auto joy = dependency(game, controller, read);
    return {std::move(game), std::move(ls), std::move(rw), std::move(joy)};
}
} // namespace discovery
