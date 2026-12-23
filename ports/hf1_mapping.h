// Load-scoped read-only views of already-open Hf1 archives. No engine
// formats here: rw_data still interprets all headers and file contents.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace hf1::pack {
struct View {
    HANDLE source = nullptr;
    const unsigned char *data = nullptr;
    LONGLONG size = 0;
    View() = default;
    View(const View &) = delete;
    ~View() { close(); }
    void close() {
        if (data) UnmapViewOfFile(data);
        data = nullptr;
        source = nullptr;
    }
    void open(HANDLE f) noexcept {
        close();
        source = f;
        LARGE_INTEGER length;
        if (GetFileType(f) != FILE_TYPE_DISK || !GetFileSizeEx(f, &length) ||
            length.QuadPart <= 0 || length.QuadPart > UINT32_MAX) return;
        wchar_t path[1024];
        const auto n = GetFinalPathNameByHandleW(f, path, 1024, FILE_NAME_OPENED);
        if (n < 5 || n >= 1024 || _wcsicmp(path + n - 4, L".dta")) return;
        const HANDLE mapping = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) return;
        data = static_cast<const unsigned char *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        CloseHandle(mapping);
        size = length.QuadPart;
    }
    static bool transfer(const unsigned char *src, void *target, DWORD n, bool compare) noexcept {
        __try {
            if (compare) return !memcmp(target, src, n);
            memcpy(target, src, n);
            return true;
        } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ?
                     EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            return false;
        }
    }
};
struct Mapping {
    View views[32];
    View *cursor = nullptr;
    LONGLONG offset = 0;
    bool comparing = false, retired = false;
    unsigned requests = 0, served = 0, checked = 0, wrong = 0, failed = 0, commits = 0;
    uint64_t bytes = 0;
    View *view(HANDLE f, bool header) noexcept {
        View *free = nullptr;
        for (auto &v : views) {
            if (v.source == f) return &v;
            if (!v.source && !free) free = &v;
        }
        // An ordinary loose-file read cannot create an archive view.
        if (!header || !free || retired) return nullptr;
        free->open(f);
        return free;
    }
    void close(HANDLE f) noexcept {
        if (cursor && cursor->source == f) finish();
        if (auto *v = view(f, false)) v->close();
    }
    void forgetHandles() noexcept {
        finish();
        for (auto &v : views) if (v.source) v.close();
    }
    // The startup reader owns these temporary views. At a file boundary
    // all data has been copied and the native handle positions are current.
    // Release the compressed pages once if the resident library needs room.
    bool retireViews() noexcept {
        if (retired || cursor || wrong || failed) return false;
        for (auto &v : views) if (v.data) {
            const DWORD error = GetLastError();
            forgetHandles();
            retired = true;
            SetLastError(error);
            return true;
        }
        return false;
    }
    // The pinned reader seeks absolutely, then performs several small
    // reads under its archive critical section. Publish a single final
    // cursor before unlocking or passing control to any other operation.
    bool finish() noexcept {
        if (!cursor) return true;
        const auto error = GetLastError();
        View *v = cursor;
        cursor = nullptr;
        LARGE_INTEGER pos{}, end{};
        pos.QuadPart = comparing ? 0 : offset;
        ++commits;
        if (!SetFilePointerEx(v->source, pos, &end, comparing ? FILE_CURRENT : FILE_BEGIN)) {
            ++failed;
            return false;
        }
        if (end.QuadPart != offset) ++wrong;
        SetLastError(error);
        return true;
    }
    DWORD seek(HANDLE f, LONG dist, PLONG high, DWORD whence, bool header, bool verify) noexcept {
        if (high || whence != FILE_BEGIN || dist < 0 || failed || wrong) {
            finish();
            return SetFilePointer(f, dist, high, whence);
        }
        const auto error = GetLastError();
        auto *v = view(f, header);
        if (cursor && (v != cursor || comparing)) finish();
        SetLastError(error);
        if (!v || !v->data || dist > v->size || failed || wrong) {
            finish();
            return SetFilePointer(f, dist, high, whence);
        }
        const DWORD result = verify ? SetFilePointer(f, dist, high, whence) : static_cast<DWORD>(dist);
        if (result == static_cast<DWORD>(dist)) {
            cursor = v;
            offset = dist;
            comparing = verify;
        }
        return result;
    }
    BOOL read(HANDLE f, void *out, DWORD count, DWORD *done) noexcept {
        const auto error = GetLastError();
        ++requests;
        auto native = [&] {
            SetLastError(error);
            return ReadFile(f, out, count, done, nullptr);
        };
        auto *v = cursor;
        if (!v || v->source != f || offset > v->size - count || wrong || failed) {
            if (!finish()) { *done = 0; return FALSE; }
            return native();
        }
        const auto *src = v->data + offset;
        if (comparing) {
            const BOOL ok = native();
            const auto code = GetLastError();
            ++served;
            ++checked;
            bytes += count;
            if (!ok || *done != count || !View::transfer(src, out, count, true)) ++wrong;
            offset += count;
            SetLastError(code);
            return ok;
        }
        if (!View::transfer(src, out, count, false)) {
            ++failed;
            if (!finish()) { *done = 0; return FALSE; }
            return native();
        }
        offset += count;
        ++served;
        bytes += count;
        *done = count;
        SetLastError(error);
        return TRUE;
    }
};
} // namespace hf1::pack
