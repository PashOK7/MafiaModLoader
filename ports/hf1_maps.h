// Loose texture probes for the pinned Hf1 readers. The only cached
// answer is a missing file. Never supply metadata or data for a hit.
#pragma once
#include <windows.h>
#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace hf1::maps {
inline bool plain(std::string_view s) {
    if (s.empty() || s.back() == ' ' || s.back() == '.') return false;
    for (unsigned char c : s)
        if (c < 32 || c >= 127 || strchr("<>:\"/\\|?*", c)) return false;
    auto stem = s.substr(0, s.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.remove_suffix(1);
    if (stem == "NUL" || stem == "CON" || stem == "PRN" || stem == "AUX" ||
        stem == "CONIN$" || stem == "CONOUT$" ||
        (stem.size() == 4 && (stem.substr(0, 3) == "COM" || stem.substr(0, 3) == "LPT")))
        return false;
    return !stem.empty();
}

inline void upper(std::string &name) {
    for (char &c : name) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
}

struct Watch {
    HANDLE value = INVALID_HANDLE_VALUE;
    void close() {
        if (value != INVALID_HANDLE_VALUE) FindCloseChangeNotification(value);
        value = INVALID_HANDLE_VALUE;
    }
    bool open(const char *directory, DWORD notify) {
        close();
        value = FindFirstChangeNotificationA(directory, FALSE, notify);
        return value != INVALID_HANDLE_VALUE;
    }
    Watch() = default;
    Watch(const Watch &) = delete;
    ~Watch() { close(); }
};

class Directory {
    std::string folder, root;
    std::unordered_set<std::string> present;
    Watch parent, files;
    DWORD failure = 0;

    // An upper-case path is not a unique directory identity in a
    // case-sensitive tree. Check every ancestor before using that key.
    static bool insensitive(const std::string &path) {
        HANDLE h = CreateFileA(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        FILE_CASE_SENSITIVE_INFO mode{};
        BY_HANDLE_FILE_INFORMATION info{};
        const bool ok = GetFileInformationByHandle(h, &info) &&
            (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            GetFileInformationByHandleEx(h, FileCaseSensitiveInfo, &mode, sizeof mode) && !mode.Flags;
        CloseHandle(h);
        return ok;
    }

    // Include aliases. A case fold outside ASCII, a link, a large directory
    // or an incomplete directory listing all mean use the real file system.
    bool remember(const wchar_t *s) {
        std::string key;
        for (; *s; ++s) {
            if (*s >= 127) return false;
            key.push_back(static_cast<char>(*s));
        }
        upper(key);
        if (!key.empty()) present.insert(std::move(key));
        return present.size() <= 65536;
    }
    bool snapshot() {
        failure = 0;
        present.clear();
        files.close();
        if (!insensitive(root.substr(0, 3))) return false;
        for (size_t j = 3; j < root.size();) {
            j = root.find('\\', j);
            if (!insensitive(root.substr(0, j))) return false;
            if (j == std::string::npos) break;
            ++j;
        }
        if (!parent.open(root.c_str(), FILE_NOTIFY_CHANGE_DIR_NAME)) return false;
        const DWORD a = GetFileAttributesA(folder.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
            failure = ERROR_PATH_NOT_FOUND;
            return true;
        }
        if (!(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT) || !insensitive(folder)) return false;
        if (!files.open(folder.c_str(), FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME)) return false;
        std::wstring pattern(folder.begin(), folder.end());
        pattern += L"\\*";
        WIN32_FIND_DATAW entry;
        struct Search {
            HANDLE h;
            ~Search() { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
        } listing{FindFirstFileW(pattern.c_str(), &entry)};
        if (listing.h == INVALID_HANDLE_VALUE) return false;
        do {
            if (!remember(entry.cFileName) || !remember(entry.cAlternateFileName)) return false;
        } while (FindNextFileW(listing.h, &entry));
        if (GetLastError() != ERROR_NO_MORE_FILES) return false;
        failure = ERROR_FILE_NOT_FOUND;
        return true;
    }
    bool current() const {
        HANDLE checks[]{ parent.value, files.value };
        return WaitForMultipleObjects(failure == ERROR_FILE_NOT_FOUND ? 2 : 1, checks, FALSE, 0) == WAIT_TIMEOUT;
    }
public:
    bool unchanged() const { return failure && current(); }
    // All four detached-resource directories keep the same watch handles
    // for the lifetime of a pool. Test them together on the owner thread.
    bool appendWatches(HANDLE (&handles)[8], DWORD &count) const noexcept {
        if (!failure || count > 6) return false;
        handles[count++] = parent.value;
        if (failure == ERROR_FILE_NOT_FOUND) handles[count++] = files.value;
        return true;
    }
    // Exclude loose images and all of their presaved forms, including
    // short aliases. An opaque name.DX1 can also come from name_N[L].DX1.
    void exclusions(std::unordered_set<std::string> &stems) const {
        for (const auto &name : present) {
            const auto dot = name.find_last_of('.');
            stems.insert(name.substr(0, dot));
            const auto split = name.rfind('_', dot);
            if (split != std::string::npos) stems.insert(name.substr(0, split));
        }
    }
    bool prepare(const std::string &base, std::string_view leaf = "MAPS") {
        root = base;
        if (root.size() < 3 || root.size() + leaf.size() + 4 >= MAX_PATH || root[1] != ':' || root[2] != '\\') return false;
        for (unsigned char c : root) if (c < 32 || c >= 127) return false;
        char drive[]{root[0], ':', '\\', 0};
        if (GetDriveTypeA(drive) != DRIVE_FIXED) return false;
        folder = root;
        if (folder.back() != '\\') folder += '\\';
        folder += leaf;
        upper(folder);
        return snapshot();
    }
    DWORD missing(std::string_view path, std::string_view name) {
        if (!failure || path != folder) return 0;
        if (!current() && (!snapshot() || !current())) return 0;
        return present.count(std::string(name)) ? 0 : failure;
    }
};

inline std::string absolute(const char *name) {
    if (!name || !*name) return {};
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(name); *p; ++p)
        if (*p >= 127 || *p < 32 || *p == '*' || *p == '?' || *p == '"' || p - reinterpret_cast<const unsigned char *>(name) >= MAX_PATH - 1)
            return {};
    char path[MAX_PATH];
    const DWORD n = GetFullPathNameA(name, MAX_PATH, path, nullptr);
    if (!n || n >= MAX_PATH) return {};
    std::string result(path, n);
    upper(result);
    return result;
}

struct Catalog {
    Directory local, assets;
    std::string cwd, dataRoot;
    std::unordered_map<std::string, Directory> resources;
    void prepare() {
        local.prepare(cwd = absolute("."));
        char root[MAX_PATH];
        const DWORD n = GetEnvironmentVariableA("MAFIA_RE_ROOT", root, MAX_PATH);
        if (n && n < MAX_PATH) assets.prepare(dataRoot = absolute(root));
    }
    DWORD missing(const char *path) {
        // GetFullPathName normalizes '..', trailing dots and spaces.
        // Such names, drive-relative paths and device paths must always
        // reach Win32 so the caller sees its exact error code.
        if (!path || !*path) return 0;
        const auto sep = [](char c) { return c == '\\' || c == '/'; };
        if (sep(path[0]) || (path[1] == ':' && !sep(path[2]))) return 0;
        for (const char *p = path; *p; ++p) {
            if (p - path >= MAX_PATH - 1 || (*p == ':' && p != path + 1)) return 0;
            if ((*p == '.' || *p == ' ') && (!p[1] || sep(p[1]))) return 0;
        }
        const auto normalized = absolute(path);
        const auto pos = normalized.rfind('\\');
        if (pos == std::string::npos || pos <= 3) return 0;
        const std::string_view full(normalized);
        const auto dir = full.substr(0, pos), name = full.substr(pos + 1);
        if (!plain(name)) return 0;
        if (dir.ends_with("\\MAPS")) {
            if (DWORD error = local.missing(dir, name)) return error;
            return assets.missing(dir, name);
        }
        // Only single-component game asset directories. No user paths,
        // save data, mod folders or nested directories.
        const auto slash = dir.rfind('\\');
        if (slash == std::string_view::npos) return 0;
        const auto leaf = dir.substr(slash + 1);
        if (leaf != "ANIMS" && leaf != "MODELS" && leaf != "SOUNDS" && leaf != "TABLES") return 0;
        const auto parent = dir.substr(0, (std::max)(size_t{3}, slash));
        if (parent != cwd && parent != dataRoot) return 0;
        auto [it, fresh] = resources.try_emplace(std::string(dir));
        if (fresh && !it->second.prepare(std::string(parent), leaf)) return 0;
        return it->second.missing(dir, name);
    }
};
} // namespace hf1::maps
