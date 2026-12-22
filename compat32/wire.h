#pragma once
// Private transport. Exactly one Win32 worker for each live generation.
// No game pointer, callback address or STL object is used in the other process.
#include <windows.h>
#include "mml/mml.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace compat32 {
constexpr uint32_t limit = 16 * 1024 * 1024;
constexpr uint32_t loadOp = 500, unloadOp = 501, postedOp = 502, logOp = 503;
constexpr uint32_t filesOp = 504;
constexpr uint32_t returned = 0, rejected = 0xffffffffu;
constexpr uint32_t maxDepth = 24;
constexpr uint32_t maxObjects = 1u << 20;
struct Mailbox {
    uint64_t contract;
    volatile LONG posted;
    uint32_t op, bytes, frame;
    unsigned char body[limit];
};
inline void require(bool test, const char *why = "malformed Win32 SDK message") {
    if (!test) throw std::runtime_error(why);
}
inline uint32_t times(int64_t count, unsigned stride) {
    require(count >= 0 && count <= limit / stride, "Win32 SDK array exceeds limit");
    return static_cast<uint32_t>(count) * stride;
}
inline uint32_t writtenCount(int64_t capacity, int64_t result) {
    return times(std::max<int64_t>(0, std::min(capacity, result)), 1);
}

#define WIRE_SCHEMA
#include "compat32.inc"
#undef WIRE_SCHEMA

// Per-message storage. Nested arrays may be promoted to per-frame or per-model
// lifetime by the generated client. Enforce a total bound even on output buffers.
struct Arena {
    std::vector<std::unique_ptr<unsigned char[]>> entries;
    size_t bytes = 0;
    template<class T> T *allocate(size_t count) {
        size_t n = std::max<size_t>(count, 1);
        require(n <= (limit * 4 - bytes) / sizeof(T) && entries.size() < 262144,
                "Win32 SDK scratch limit");
        auto p = std::make_unique<unsigned char[]>(n * sizeof(T));
        auto result = reinterpret_cast<T *>(p.get());
        entries.push_back(std::move(p));
        bytes += n * sizeof(T);
        return result;
    }
    void clear() { entries.clear(); bytes = 0; }
};

struct Peer;
struct Reader;
struct Writer;
struct Slot {
    Peer *peer;
    uint32_t fn, user;
    uint32_t second = 0, third = 0;
};
struct Peer {
    HANDLE send = nullptr, receive = nullptr, other = nullptr;
    Mailbox *box = nullptr;
    uint32_t serial = 0, depth = 0;
    DWORD thread = GetCurrentThreadId();
    MmlMod *mod = nullptr;
    const MmlHost *api = nullptr;
    const MmlProjectileSegment *impactSegment = nullptr;
    std::string fault;
    void failed(const char *error) { if (fault.empty()) fault = error; }

#ifdef _WIN64
    uint64_t callbacks = 0, requests = 0;
    std::unordered_map<const void *, uint32_t> handles;
    std::unordered_map<uint32_t, void *> objects;
    std::map<std::pair<uint32_t, uint32_t>, Slot> registrations;
    std::map<std::array<uint32_t, 4>, Slot> providers;
    Slot *provider(Reader &rx);
    uint32_t nextToken = 0x10000;
    uint32_t encode(const void *p) {
        if (!p) return 0;
        auto found = handles.find(p);
        if (found != handles.end()) return found->second;
        require(handles.size() < maxObjects && nextToken < 0x7fffffffu, "Win32 SDK handle limit");
        objects[nextToken] = const_cast<void *>(p);
        return handles[p] = nextToken++;
    }
    void *decode(uint32_t token) {
        if (!token) return nullptr;
        auto it = objects.find(token);
        require(it != objects.end(), "invalid or expired Win32 SDK handle");
        return it->second;
    }
    void forget(const void *p) {
        auto it = handles.find(p);
        if (it == handles.end()) return;
        objects.erase(it->second);
        handles.erase(it);
    }
    Slot *callback(Reader &rx);
#else
    std::unordered_set<std::string> strings;
    struct CachedModel {
        Arena storage;
        std::map<std::pair<int, int>, MmlModelMesh> meshes;
    };
    std::map<int, CachedModel> models;
    bool cachedMesh(int model, int node, int lod, MmlModelMesh *out) const {
        auto m = models.find(model);
        if (m == models.end()) return false;
        auto found = m->second.meshes.find({node, lod});
        if (found == m->second.meshes.end()) return false;
        *out = found->second;
        return true;
    }
    Arena frameData, skin;
    uint32_t encode(const void *p) { return reinterpret_cast<uint32_t>(p); }
    void *decode(uint32_t token) { return reinterpret_cast<void *>(token); }
#endif
    Reader call(uint32_t op, Writer &tx);
    void dispatch(uint32_t op, Reader &rx, Writer &tx);
    void transmit(uint32_t op, const Writer &tx);
    void await(DWORD timeout);
    void answer(uint32_t op, Reader &rx);
};

using MmlProjectileQueryFn = decltype(MmlProjectileProvider::query);
using MmlProjectileImpactFn = decltype(MmlProjectileProvider::impact);
using MmlProjectileExcludeFn = decltype(MmlProjectileProvider::exclude);

// The legacy ABI tests segment identity, not merely its content. A nested
// human hit must refer to the current impact on both sides of the pipe.
struct ImpactScope {
    Peer &peer;
    const MmlProjectileSegment *previous;
    ImpactScope(Peer &p, const MmlProjectileSegment *segment) : peer(p), previous(p.impactSegment) {
        peer.impactSegment = segment;
    }
    ~ImpactScope() { peer.impactSegment = previous; }
};

struct Writer {
    Peer &peer;
    std::vector<uint8_t> data;
    explicit Writer(Peer &p) : peer(p) { data.reserve(160); }
    void bytes(const void *src, size_t n) {
        require(n <= limit - data.size(), "Win32 SDK message too large");
        if (!n) return;
        const auto *first = static_cast<const uint8_t *>(src);
        data.insert(data.end(), first, first + n);
    }
    void length(size_t n) {
        require(n <= UINT32_MAX);
        field(static_cast<uint32_t>(n));
    }
    void string(const char *s) {
        if (!s) return field(UINT32_MAX);
        size_t len = strnlen(s, limit);
        length(len);
        bytes(s, len);
    }
    void identity(uintptr_t v) { field(peer.encode(reinterpret_cast<void *>(v))); }
    // The basic prop provider predates the optional walk field. Carry
    // presence across architectures, never an offset from the other ABI.
    void version(const MmlPropPhysicsRequest &v) {
        field(static_cast<uint8_t>(v.size >= sizeof(v)));
    }
    template<class T> void version(const T &v) {
        field(static_cast<uint8_t>(v.size != 0));
    }
    template<class T> void field(const T &value) {
        if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) bytes(&value, sizeof value);
        else if constexpr (std::is_array_v<T>) {
            if constexpr (std::is_arithmetic_v<std::remove_all_extents_t<T>>) bytes(value, sizeof value);
            else for (const auto &elem : value) field(elem);
        } else if constexpr (std::is_same_v<T, const char *>) string(value);
        else if constexpr (std::is_same_v<T, const void *> || std::is_same_v<T, void *>) field(peer.encode(value));
        else fields(*this, const_cast<T &>(value));
    }
    template<class T> void output(const T *p, int64_t count) {
        if (!p) return;
        auto n = times(count, sizeof(T));
        if constexpr (std::is_arithmetic_v<T>) bytes(p, n);
        else for (int64_t i = 0; i < count; ++i) field(p[i]);
    }
    template<class T> void array(const T *p, int64_t count, bool input) {
        field(static_cast<uint8_t>(p != nullptr));
        if (!p) return;
        times(count, sizeof(T));
        if (input) output(p, count);
    }
    template<class T> void nested(const T *p, int64_t count) { array(p, count, true); }
    void nested(const void *p, int64_t count) { array(static_cast<const uint8_t *>(p), count, true); }
};

struct Reader {
    Peer &peer;
    std::vector<uint8_t> data;
    size_t pos = 0;
    Arena local;
    Arena *storage = nullptr;
    bool keepStrings = false;
    explicit Reader(Peer &p) : peer(p) {
        const auto n = p.box->bytes;
        require(n <= limit);
        data.assign(p.box->body, p.box->body + n);
    }
    void finish() const { require(pos == data.size()); }
    void bytes(void *dst, size_t n) {
        require(n <= data.size() - pos);
        if (n) memcpy(dst, data.data() + pos, n);
        pos += n;
    }
    template<class T> T get() { T v{}; field(v); return v; }
    void length(size_t &n) { n = get<uint32_t>(); }
    const char *string() {
        auto n = get<uint32_t>();
        if (n == UINT32_MAX) return nullptr;
        require(n <= data.size() - pos);
#ifndef _WIN64
        if (keepStrings) {
            require(peer.strings.size() < maxObjects, "Win32 SDK string limit");
            const auto *s = peer.strings.emplace(reinterpret_cast<const char *>(data.data() + pos), n).first->c_str();
            pos += n;
            return s;
        }
#endif
        auto *s = local.allocate<char>(n + 1);
        bytes(s, n);
        s[n] = 0;
        return s;
    }
    void identity(uintptr_t &v) { v = reinterpret_cast<uintptr_t>(peer.decode(get<uint32_t>())); }
    void version(MmlPropPhysicsRequest &v) {
        v.size = get<uint8_t>() ? sizeof(v) : offsetof(MmlPropPhysicsRequest, walk);
    }
    template<class T> void version(T &v) { v.size = get<uint8_t>() ? sizeof(T) : 0; }
    template<class T> void field(T &value) {
        if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) bytes(&value, sizeof value);
        else if constexpr (std::is_array_v<T>) {
            if constexpr (std::is_arithmetic_v<std::remove_all_extents_t<T>>) bytes(value, sizeof value);
            else for (auto &elem : value) field(elem);
        } else if constexpr (std::is_same_v<T, const char *>) value = string();
        else if constexpr (std::is_same_v<T, const void *> || std::is_same_v<T, void *>) value = peer.decode(get<uint32_t>());
        else fields(*this, value);
    }
    template<class T> void prefix(T *p) {
        if (!p) return;
        auto value = get<T>();
        value.size = std::min<uint32_t>(p->size, sizeof value);
        memcpy(p, &value, value.size);
    }
    template<class T> void output(T *p, int64_t count) {
        if (!p) return;
        auto n = times(count, sizeof(T));
        if constexpr (std::is_arithmetic_v<T>) bytes(p, n);
        else for (int64_t i = 0; i < count; ++i) field(p[i]);
    }
    template<class T> T *array(int64_t count, bool input) {
        if (!get<uint8_t>()) return nullptr;
        times(count, sizeof(T));
        T *p = (storage ? *storage : local).allocate<T>(static_cast<size_t>(count));
        if (input) output(p, count);
        else if constexpr (requires(T v) { v.size; }) {
            for (int64_t i = 0; i < count; ++i) p[i].size = sizeof(T);
        }
        return p;
    }
    template<class T> void nested(const T *&p, int64_t count) { p = array<T>(count, true); }
    void nested(MmlPropWalkContact *&p, int64_t count) { p = array<MmlPropWalkContact>(count, true); }
    void nested(const void *&p, int64_t count) { p = array<uint8_t>(count, true); }
};

inline void Peer::transmit(uint32_t op, const Writer &tx) {
    box->op = op;
    box->bytes = static_cast<uint32_t>(tx.data.size());
#ifdef _WIN64
    box->frame = serial;
#endif
    if (!tx.data.empty()) memcpy(box->body, tx.data.data(), tx.data.size());
    require(SetEvent(send) != 0, "Win32 SDK send failed");
}
inline void Peer::await(DWORD timeout) {
    HANDLE wait[] = {receive, other};
    DWORD r = WaitForMultipleObjects(other ? 2 : 1, wait, FALSE, timeout);
    if (r == WAIT_TIMEOUT) throw std::runtime_error("Win32 SDK worker timed out");
    if (r != WAIT_OBJECT_0) {
        DWORD code{};
        GetExitCodeProcess(other, &code);
        throw std::runtime_error("Win32 SDK worker exited, status " + std::to_string(code));
    }
    require(box->contract == schema, "Win32 SDK worker version mismatch");
#ifndef _WIN64
    if (serial != box->frame) {
        serial = box->frame;
        frameData.clear();
    }
#endif
}
inline void Peer::answer(uint32_t op, Reader &rx) {
    Writer tx(*this);
    try {
        dispatch(op, rx, tx);
        transmit(returned, tx);
    } catch (const std::exception &e) {
        tx.data.clear();
        tx.string(e.what());
        transmit(rejected, tx);
    }
}
// The sender services nested requests until its matching response. This also
// handles a synchronous SDK operation that dispatches another event to the mod.
inline Reader Peer::call(uint32_t op, Writer &tx) {
    require(GetCurrentThreadId() == thread && depth < maxDepth && fault.empty(),
            "Win32 SDK thread, nesting or lifetime violation");
    struct Guard {
        uint32_t &d;
        explicit Guard(uint32_t &v) : d(v) { ++d; }
        ~Guard() { --d; }
    } guard(depth);
#ifdef _WIN64
    ++callbacks;
#endif
    transmit(op, tx);
    auto until = GetTickCount64() + (op == loadOp ? 15000 : 2500);
    for (;;) {
        auto now = GetTickCount64();
        require(now < until, "Win32 SDK worker timed out");
        await(static_cast<DWORD>(until - now));
        uint32_t reply = box->op;
        Reader rx(*this);
        if (reply == rejected) {
            const char *why = rx.string();
            throw std::runtime_error(why ? why : "Win32 SDK request refused");
        }
        if (reply == returned) {
#ifndef _WIN64
            rx.keepStrings = true;
#endif
            return rx;
        }
        answer(reply, rx);
    }
}
} // namespace compat32
