// Win32 half of the ABI adapter. A generation ends with this process, even
// when a third-party DLL leaves threads running or faults in DllMain.
#include "wire.h"
#include "../host/scene_owned.h"
#include "../sidecar/channel.h"
#include <cstdarg>
#include <cstdio>
#include <mutex>

static_assert(sizeof(void *) == 4);
struct MmlMod {};
struct MmlChannel {
    side::Channel channel;
    ~MmlChannel() { side::ChannelClose(&channel); }
};
struct MmlReply { std::string text; bool failed = false; };

namespace compat32 {
namespace {
Peer *active;
MmlMod localOwner;
MmlHost api{};
MmlModUnloadFn unloadFn;
bool modLoaded, unloading;
struct LocalRunner {
    DWORD execute(void (*fn)(void *), void *data) {
        // A fault terminates only this generation. The game reports MOD_FAULTED.
        fn(data);
        return 0;
    }
};
OwnedSceneJob<LocalRunner> owned;
uint64_t sequence;
uint64_t send_scene_owned_submit(MmlMod *m, void (*fn)(void *), void *data) {
    if (m != &localOwner || GetCurrentThreadId() != active->thread || unloading) return 0;
    return owned.submit(fn, data, sequence);
}
int send_scene_owned_join(MmlMod *m, uint64_t id, int cancel) {
    return m == &localOwner && GetCurrentThreadId() == active->thread && owned.finish(id, cancel != 0);
}
std::string build, gameDir, saveDir, modId, modDir, loadError;
uint32_t gamePid;
// Same shared mappings as a native mod. Reads and waits must work on
// arbitrary threads, even when the game thread is not in this worker.
std::mutex channelLock;
std::vector<std::unique_ptr<MmlChannel>> channels;

MmlChannel *send_channel_open(MmlMod *m, const char *name, uint32_t size) {
    if (m != &localOwner || !name || !*name) return nullptr;
    try {
        auto slot = std::make_unique<MmlChannel>();
        std::string err;
        if (!side::ChannelOpen(&slot->channel, gamePid, modId, name, size, &err)) return nullptr;
        auto *result = slot.get();
        std::lock_guard lock(channelLock);
        channels.emplace_back(std::move(slot));
        return result;
    } catch (...) { return nullptr; }
}
int send_channel_write(MmlChannel *ch, const void *data, uint32_t bytes) {
    return ch && (data || !bytes) && side::ChannelWrite(&ch->channel, data, bytes);
}
uint32_t send_channel_read(MmlChannel *ch, void *data, uint32_t cap, uint64_t *version) {
    if (version) *version = 0;
    return ch && (data || !cap) ? side::ChannelRead(&ch->channel, data, cap, version) : 0;
}
uint64_t send_channel_wait(MmlChannel *ch, uint64_t after, uint32_t timeout) {
    return ch ? side::ChannelWait(&ch->channel, after, timeout) : 0;
}
struct Posted {
    void (*fn)(void *);
    void *user;
    int level;
    std::string message;
};
std::mutex queueLock;
std::vector<Posted> queue;

Peer &current() {
    require(active && active->thread == GetCurrentThreadId(), "expected mod thread");
    return *active;
}
void workerError(const char *msg) {
    // Invalid tokens and oversize inputs are normal SDK failures. The
    // transaction was either rejected or did not enter the host at all.
    (void)msg;
}
const char *send_game_build() { return build.c_str(); }
const char *send_game_dir() { return gameDir.c_str(); }
const char *send_save_dir() { return saveDir.c_str(); }
const char *send_mod_id(const MmlMod *m) { return m == &localOwner ? modId.c_str() : ""; }
const char *send_mod_dir(const MmlMod *m) { return m == &localOwner ? modDir.c_str() : ""; }
void send_reply_append(MmlReply *r, const char *s, size_t n) {
    if (!r || !s) return;
    if (n == size_t(-1)) n = strnlen(s, limit);
    if (n > limit - r->text.size()) {
        r->text = "Win32 command result too large";
        r->failed = true;
        return;
    }
    r->text.append(s, n);
}
void send_reply_error(MmlReply *r, const char *s) {
    if (r) { r->text = s ? s : "error"; r->failed = true; }
}
void enqueue(Posted task) {
    std::lock_guard lock(queueLock);
    if (queue.size() >= 32768) return;
    queue.emplace_back(std::move(task));
    InterlockedExchange(&active->box->posted, 1);
}
void send_post(MmlMod *m, void (*fn)(void *), void *user) {
    if (m == &localOwner && fn) enqueue({fn, user, 0, {}});
}
void logText(int level, const char *message) {
    auto &peer = current();
    // Legacy mods often describe a build or SDK mismatch only through log().
    // Use the first synchronous error only if this generation refuses load.
    if (!modLoaded && level == MML_LOG_ERROR && loadError.empty() && message)
        loadError = message;
    Writer tx(peer);
    tx.field(level);
    tx.string(message);
    peer.call(logOp, tx).finish();
}
void send_log(const MmlMod *, MmlLogLevel level, const char *fmt, ...) {
    if (!fmt) return;
    char line[8192]{};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    try {
        if (GetCurrentThreadId() == active->thread) logText(level, line);
        else enqueue({nullptr, nullptr, level, line});
    } catch (const std::exception &e) { workerError(e.what()); }
}

int send_game_files(MmlMod *m, const char *pattern, MmlFileFn fn, void *user) {
    try {
        auto &peer = current();
        require(m == &localOwner);
        Writer tx(peer);
        tx.string(pattern);
        tx.field(fn != nullptr);
        auto rx = peer.call(filesOp, tx);
        rx.keepStrings = false;
        int n = 0;
        if (!fn) n = rx.get<int>();
        else while (auto name = rx.string()) {
            auto source = rx.string();
            ++n;
            if (fn(name, source, user)) return n;
            rx.local.clear();
        }
        rx.finish();
        return n;
    } catch (const std::exception &e) { workerError(e.what()); return 0; }
}
#define WORKER_CALLS
#include "compat32.inc"
#undef WORKER_CALLS

std::wstring wide(const char *s) {
    require(s && *s);
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, nullptr, 0);
    require(n > 0);
    std::wstring result(n, 0);
    require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, result.data(), n) == n);
    result.resize(n - 1);
    return result;
}
void load(Reader &rx) {
    require(!modLoaded && !api.size);
    auto path = wide(rx.string());
    build = rx.string();
    gameDir = rx.string();
    saveDir = rx.string();
    modId = rx.string();
    modDir = rx.string();
    gamePid = rx.get<uint32_t>();
    api.api_version = MML_API_VERSION;
    api.size = sizeof api;
#define COMPAT_FUNCTION(member, index) if (rx.get<uint8_t>()) api.member = send_##member;
#include "compat32.inc"
#undef COMPAT_FUNCTION
    rx.finish();
    auto dir = path.substr(0, path.find_last_of(L"\\/"));
    require(SetDllDirectoryW(dir.c_str()) != 0, "Win32 mod library folder");
    auto dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) throw std::runtime_error("Win32 LoadLibrary failed (" + std::to_string(GetLastError()) + ")");
    auto version = reinterpret_cast<MmlModApiFn>(GetProcAddress(dll, "mml_mod_api"));
    auto start = reinterpret_cast<MmlModLoadFn>(GetProcAddress(dll, "mml_mod_load"));
    unloadFn = reinterpret_cast<MmlModUnloadFn>(GetProcAddress(dll, "mml_mod_unload"));
    require(start != nullptr, "Win32 DLL has no mml_mod_load");
    require(!version || version() <= MML_API_VERSION, "Win32 DLL requires a newer MML API");
    int rc = start(&api, &localOwner);
    if (rc) {
        auto why = "Win32 mml_mod_load returned " + std::to_string(rc);
        if (!loadError.empty()) why += " (" + loadError + ")";
        throw std::runtime_error(why);
    }
    loadError.clear();
    modLoaded = true;
}
} // namespace

void Peer::dispatch(uint32_t op, Reader &rx, Writer &tx) {
    switch (op) {
    case loadOp:
        load(rx);
        break;
    case unloadOp:
        rx.finish();
        unloading = true;
        owned.finish(owned.ticket, true);
        if (modLoaded && unloadFn) unloadFn(&localOwner);
        modLoaded = false;
        break;
    case postedOp: {
        rx.finish();
        std::vector<Posted> run;
        {
            std::lock_guard lock(queueLock);
            queue.swap(run);
            InterlockedExchange(&box->posted, 0);
        }
        for (auto &p : run) {
            if (p.fn) p.fn(p.user);
            else logText(p.level, p.message.c_str());
        }
        break;
    }
#define WORKER_CALLBACKS
#include "compat32.inc"
#undef WORKER_CALLBACKS
    default: throw std::runtime_error("unknown Win32 callback");
    }
}
int run(int argc, wchar_t **argv) {
    if (argc != 4) return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    auto handle = [](const wchar_t *arg) { return reinterpret_cast<HANDLE>(wcstoul(arg, nullptr, 10)); };
    Peer peer;
    peer.mod = &localOwner;
    peer.receive = handle(argv[2]);
    peer.send = handle(argv[3]);
    peer.box = static_cast<Mailbox *>(MapViewOfFile(handle(argv[1]), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Mailbox)));
    if (!peer.box || peer.box->contract != schema) return 3;
    active = &peer;
    do {
        peer.await(INFINITE);
        uint32_t op = peer.box->op;
        Reader rx(peer);
        peer.answer(op, rx);
    } while (modLoaded);
    return 0;
}
} // namespace compat32

int wmain(int argc, wchar_t **argv) {
    try {
        auto result = compat32::run(argc, argv);
        // Keep the worker's C++ globals valid until the OS stops any threads
        // left behind by a mod. The mod already received its unload callback.
        ExitProcess(result);
    } catch (...) { return 4; }
}
