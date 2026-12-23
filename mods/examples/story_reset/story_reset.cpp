#include <windows.h>
#include "mml/mml.h"
#include "mml/path.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {
const MmlHost *host;
MmlMod *mod;
int previewProfile = -1;
std::vector<std::wstring> previewFiles;

enum { kStatus = 12, kDetail = 13, kBack = 100, kReset = 101 };
// The stock story ends at 561. Free Ride starts using save slots at 570.
constexpr int kFirstFreeRideSlot = 570;

std::string ProfileLabel(const MmlProgress &profile) {
    wchar_t wide[32]{};
    char utf8[128]{};
    if (MultiByteToWideChar(CP_ACP, 0, profile.name, -1, wide, ARRAYSIZE(wide)))
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, ARRAYSIZE(utf8), nullptr, nullptr);
    return "Profile " + std::to_string(profile.profile) + " - " + utf8;
}

bool SelectedProfile(MmlProgress &profile) {
    profile.size = sizeof profile;
    return std::strcmp(host->mission_name(), "00menu") == 0 &&
           host->profile_progress(mod, &profile) && profile.profile >= 0 && profile.profile <= 999;
}

bool IsStorySave(const std::wstring &name, const wchar_t *prefix) {
    if (name.size() != 12 && name.size() != 16) return false;
    if (_wcsnicmp(name.c_str(), prefix, 9) != 0 ||
        (name.size() == 16 && _wcsicmp(name.c_str() + 12, L".mml") != 0)) return false;
    int slot = 0;
    for (size_t i = 9; i < 12; ++i) {
        if (name[i] < L'0' || name[i] > L'9') return false;
        slot = slot * 10 + (name[i] - L'0');
    }
    return slot < kFirstFreeRideSlot;
}

bool StoryFiles(int profile, std::wstring &folder, std::vector<std::wstring> &files) {
    wchar_t path[1024];
    if (!mml_widen(host->save_dir(), path, ARRAYSIZE(path))) return false;
    folder = path;
    if (folder.size() <= 3 || folder.back() != L'\\') return false;
    folder.pop_back();
    const DWORD folderFlags = GetFileAttributesW(folder.c_str());
    if (folderFlags == INVALID_FILE_ATTRIBUTES || !(folderFlags & FILE_ATTRIBUTE_DIRECTORY) ||
        (folderFlags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;

    wchar_t prefix[10];
    swprintf_s(prefix, L"mafia%03d.", profile);
    WIN32_FIND_DATAW entry{};
    const auto search = folder + L"\\" + prefix + L"*";
    HANDLE handle = FindFirstFileW(search.c_str(), &entry);
    if (handle == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (!IsStorySave(entry.cFileName, prefix)) continue;
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            FindClose(handle);
            return false;
        }
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files.emplace_back(entry.cFileName);
    } while (FindNextFileW(handle, &entry));
    const DWORD error = GetLastError();
    FindClose(handle);
    std::sort(files.begin(), files.end());
    return error == ERROR_NO_MORE_FILES;
}

std::string NewBackup(const std::wstring &folder, int profile) {
    SYSTEMTIME time;
    GetLocalTime(&time);
    for (int attempt = 0; attempt < 100; ++attempt) {
        char name[64];
        sprintf_s(name, "story-reset-%03d-%04u%02u%02u-%02u%02u%02u-%02d",
                  profile, time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, attempt);
        const auto path = folder + L"\\" + std::wstring(name, name + std::strlen(name));
        if (CreateDirectoryW(path.c_str(), nullptr)) return name;
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    return {};
}

void Finish(const char *status, const char *detail = "") {
    previewProfile = -1;
    previewFiles.clear();
    host->menu_set_text(mod, kStatus, status);
    host->menu_set_text(mod, kDetail, detail);
    host->menu_set_text(mod, kBack, "Back");
    host->menu_set_text(mod, kReset, "Done");
}

void OnPage(int id, void *) {
    if (id == kBack || (id == kReset && previewProfile < 0)) {
        host->menu_close(mod);
        return;
    }
    if (id != kReset) return;

    MmlProgress profile{};
    std::wstring folder;
    std::vector<std::wstring> files;
    if (!SelectedProfile(profile) || profile.profile != previewProfile ||
        !StoryFiles(profile.profile, folder, files) || files != previewFiles) {
        Finish("The profile or saves changed. Open this page again.");
        return;
    }
    const auto backupName = NewBackup(folder, profile.profile);
    if (backupName.empty()) {
        Finish("Could not create a backup. Saves are unchanged.");
        return;
    }
    const auto backup = folder + L"\\" + std::wstring(backupName.begin(), backupName.end());
    size_t moved = 0;
    for (; moved < files.size(); ++moved) {
        const auto &name = files[moved];
        if (!MoveFileW((folder + L"\\" + name).c_str(), (backup + L"\\" + name).c_str())) break;
    }
    if (moved == files.size()) {
        host->log(mod, MML_LOG_INFO, "story_reset: moved %u files to %s%s",
                  static_cast<unsigned>(moved), host->save_dir(), backupName.c_str());
        Finish("Story saves cleared. Choose New Game.", backupName.c_str());
        return;
    }

    bool restored = true;
    while (moved > 0) {
        const auto &name = files[--moved];
        if (!MoveFileW((backup + L"\\" + name).c_str(), (folder + L"\\" + name).c_str())) restored = false;
    }
    if (restored) {
        RemoveDirectoryW(backup.c_str());
        Finish("Could not move a save. Saves are unchanged.");
    } else {
        host->log(mod, MML_LOG_ERROR, "story_reset: rollback incomplete, see %s%s", host->save_dir(), backupName.c_str());
        Finish("Reset stopped. Some files are in the backup.", backupName.c_str());
    }
}

void OpenPage(int, void *) {
    MmlProgress profile{};
    std::wstring folder;
    std::vector<std::wstring> files;
    const bool selected = SelectedProfile(profile);
    const bool readable = selected && StoryFiles(profile.profile, folder, files);
    const bool canReset = readable && !files.empty();
    const auto label = selected ? ProfileLabel(profile) : "Choose a profile first.";
    const auto saves = std::count_if(files.begin(), files.end(),
                                     [](const auto &name) { return name.size() == 12; });
    const auto status = !readable ? "Story saves are unavailable." :
        !canReset ? "There are no story saves to clear." :
        !saves ? "Move leftover story-save data to a backup?" :
        std::to_string(saves) + " story saves. Move them to a backup?";
    const MmlMenuControl page[] = {
        {1, "wind", 232, 207, 470, 185, "Reset Story Saves", 0},
        {10, "stxt", 20, 12, 430, 20, label.c_str(), MML_MENU_FONT_BIG},
        {kStatus, "stxt", 20, 43, 430, 20, status.c_str(), 0},
        {kDetail, "stxt", 20, 68, 430, 20,
         canReset ? "Keeps profile settings, unlocks and Free Ride saves." : "", 0},
        {kBack, "butt", 25, 106, 190, 24, canReset ? "Cancel" : "Back", 0},
        {kReset, "butt", 240, 106, 205, 24, "Reset Story Saves", 0},
    };
    if (host->menu_open(mod, "confirm", page, ARRAYSIZE(page) - (canReset ? 0 : 1), OnPage, nullptr)) {
        previewProfile = canReset ? profile.profile : -1;
        previewFiles = std::move(files);
    }
}
}

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }

MML_EXPORT int mml_mod_load(const MmlHost *api, MmlMod *self) {
    if (!MML_HAS(api, profile_progress) || !MML_HAS(api, save_dir)) return 1;
    host = api;
    mod = self;
    return host->menu_item(mod, "mainmenu", 990104, "Reset Story Saves", OpenPage, nullptr) ? 0 : 1;
}
