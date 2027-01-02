// Private working copies of entry64 modules. The retail host can end
// the whole job before the sidecar gets an unload callback.
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <iterator>
#include <string>
#include <vector>

namespace live64 {
using Path = std::wstring;
inline constexpr wchar_t Marker[] = L".mml-live64-v1";

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};

// Pin each directory while visiting its children. Never follow a junction
// or a symbolic link, including a replacement of live64 itself.
inline HANDLE Open(const Path &path, bool directory, bool remove) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | (remove ? DELETE : 0),
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return h;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

inline bool Erase(HANDLE h) {
    FILE_DISPOSITION_INFO disposition{TRUE};
    return SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof disposition) != FALSE;
}

inline bool List(const Path &dir, std::vector<WIN32_FIND_DATAW> &items) {
    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) items.push_back(fd);
    } while (FindNextFileW(f, &fd));
    DWORD error = GetLastError();
    FindClose(f);
    return error == ERROR_NO_MORE_FILES;
}

inline bool Number(const Path &s, DWORD &out) {
    if (s.empty() || s.size() > 10 || (s.size() > 1 && s.front() == L'0')) return false;
    ULONGLONG n = 0;
    for (wchar_t c : s) {
        if (c < L'0' || c > L'9') return false;
        n = n * 10 + (c - L'0');
    }
    if (n > MAXDWORD) return false;
    out = static_cast<DWORD>(n);
    return true;
}

inline bool Parse(const Path &name, Path &id, DWORD &pid) {
    auto gen = name.rfind(L'_');
    if (!gen || gen == Path::npos) return false;
    auto mid = name.rfind(L'_', gen - 1);
    if (!mid || mid == Path::npos) return false;
    id = name.substr(0, mid);
    DWORD generation;
    return id != L"." && id != L".." && id.find_first_of(L"\\/:*?\"<>|") == Path::npos &&
        Number(name.substr(mid + 1, gen - mid - 1), pid) && pid &&
        Number(name.substr(gen + 1), generation);
}

// A recycled PID may now belong to a protected Windows service. The host
// always starts mml-sidecar64.exe. Keep anything we cannot disambiguate.
inline bool UnownedPid(DWORD pid) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) return false;
    PROCESSENTRY32W entry{sizeof entry};
    if (Process32FirstW(snapshot.value, &entry)) {
        do {
            if (entry.th32ProcessID == pid)
                return _wcsicmp(entry.szExeFile, L"mml-sidecar64.exe") != 0;
        } while (Process32NextW(snapshot.value, &entry));
        // A terminated process object can still deny OpenProcess while
        // another program holds a handle. Only trust a complete snapshot.
        return GetLastError() == ERROR_NO_MORE_FILES;
    }
    return false;
}

inline bool Inactive(DWORD pid, const WIN32_FIND_DATAW &dir) {
    // At the first hello this process has not created a working copy yet.
    if (pid == GetCurrentProcessId()) return true;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) {
        DWORD error = GetLastError();
        return error == ERROR_INVALID_PARAMETER || (error == ERROR_ACCESS_DENIED && UnownedPid(pid));
    }
    Handle process(h);
    if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) return true;
    // Windows recycles PIDs. Require BOTH timestamps to predate the new
    // process (a recently reused directory name can inherit a creation time).
    FILETIME start, end, kernel, user;
    if (!GetProcessTimes(h, &start, &end, &kernel, &user) ||
        CompareFileTime(&dir.ftCreationTime, &start) >= 0 ||
        CompareFileTime(&dir.ftLastWriteTime, &start) >= 0) return false;
    return UnownedPid(pid);
}

inline bool Ends(const Path &s, const wchar_t *suffix) {
    auto n = wcslen(suffix);
    return s.size() >= n && !_wcsicmp(s.c_str() + s.size() - n, suffix);
}

inline bool DeleteFileCopy(const Path &path) {
    Handle h(Open(path, false, true));
    return h && Erase(h.value);
}

// Only marked trees are recursive. For pre-marker copies require the mod's
// matching DLL and a flat directory of known runtime files. Keep the proof
// of ownership until the last file so a sharing violation can be retried.
inline bool Remove(const Path &dir, const Path &id, bool nested = false) {
    Handle folder(Open(dir, true, true));
    if (!folder) return false;
    std::vector<WIN32_FIND_DATAW> items;
    if (!List(dir, items)) return false;
    Path proof;
    bool legacy = true;
    for (const auto &item : items) {
        if (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        Path name = item.cFileName;
        if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { legacy = false; continue; }
        if (name == Marker) proof = name;
        else if (!Ends(name, L".dll") && !Ends(name, L".pdb") &&
                 name.find(L".dll.before-") == Path::npos) legacy = false;
    }
    if (!nested && proof.empty()) {
        if (!legacy) return false;
        for (const auto &item : items)
            if (!_wcsicmp(item.cFileName, (id + L".dll").c_str())) proof = item.cFileName;
        if (proof.empty()) return false;
    }
    bool ok = true;
    for (const auto &item : items) {
        if (proof == item.cFileName) continue;
        Path p = dir + L"\\" + item.cFileName;
        if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok &= Remove(p, id, true);
        else ok &= DeleteFileCopy(p);
    }
    if (!ok || (!proof.empty() && !DeleteFileCopy(dir + L"\\" + proof))) return false;
    return Erase(folder.value);
}

struct Result { unsigned removed = 0, busy = 0, kept = 0; };

inline Result Recover(const Path &root) {
    Result result;
    Handle parent(Open(root, true, false));
    std::vector<WIN32_FIND_DATAW> items;
    if (!parent || !List(root, items)) return result;
    for (const auto &item : items) {
        if (!(item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        Path id;
        DWORD pid;
        if (!Parse(item.cFileName, id, pid)) continue;
        if (!Inactive(pid, item)) ++result.busy;
        else if (Remove(root + L"\\" + item.cFileName, id)) ++result.removed;
        else ++result.kept;
    }
    return result;
}

inline Path Create(const Path &root, const Path &id, DWORD generation) {
    if (!CreateDirectoryW(root.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    Handle parent(Open(root, true, false));
    if (!parent) return {};
    const Path prefix = id + L"_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const Path name = prefix + std::to_wstring(generation + attempt);
        DWORD pid;
        Path parsed;
        if (!Parse(name, parsed, pid) || parsed != id) return {};
        Path dir = root + L"\\" + name;
        if (!CreateDirectoryW(dir.c_str(), nullptr)) {
            if (GetLastError() == ERROR_ALREADY_EXISTS) continue;
            return {};
        }
        Handle folder(Open(dir, true, true));
        if (!folder) return {};
        Handle marker(CreateFileW((dir + L"\\" + Marker).c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, nullptr));
        if (marker) return dir;
        Erase(folder.value);
        return {};
    }
    return {};
}
} // namespace live64
