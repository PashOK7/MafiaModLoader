// Native half of the one-way mod adapter. Only game-thread SDK calls enter
// this object. No thread in the game executes instructions from the Win32 DLL.
#include "host.h"
#include "server.h"
#include "wire.h"
#include <fstream>

static_assert(sizeof(void *) == 8);
namespace compat32 {
namespace {
std::string program() { return host::MmlDir() + "compat32\\mml-compat32.exe"; }

struct Handle {
    HANDLE value{};
    ~Handle() { if (value) CloseHandle(value); }
    Handle() = default;
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
};
struct Attributes {
    std::vector<unsigned char> data;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    ~Attributes() { if (list) DeleteProcThreadAttributeList(list); }
    void setup(HANDLE (&handles)[3], HANDLE &job) {
        SIZE_T n = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &n);
        data.resize(n);
        auto p = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(data.data());
        require(InitializeProcThreadAttributeList(p, 2, 0, &n) != 0, "Win32 process attributes");
        list = p;
        require(UpdateProcThreadAttribute(p, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof handles,
                                          nullptr, nullptr) != 0, "Win32 process handles");
        require(UpdateProcThreadAttribute(p, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof job,
                                          nullptr, nullptr) != 0, "Win32 process job");
    }
};
#define HOST_CALLBACKS
#include "compat32.inc"
#undef HOST_CALLBACKS
} // namespace

Slot *Peer::callback(Reader &rx) {
    auto fn = rx.get<uint32_t>();
    auto user = rx.get<uint32_t>();
    if (!fn) return nullptr;
    require(registrations.size() < 65536, "Win32 callback limit");
    auto key = std::make_pair(fn, user);
    return &registrations.try_emplace(key, Slot{this, fn, user}).first->second;
}
Slot *Peer::provider(Reader &rx) {
    // All callbacks of a provider share one user pointer. A host may
    // retain a previous registration until a nested callback returns.
    std::array<uint32_t, 4> key{};
    for (auto &id : key) id = rx.get<uint32_t>();
    require(providers.size() < 65536, "Win32 provider limit");
    return &providers.try_emplace(key, Slot{this, key[0], key[3], key[1], key[2]}).first->second;
}
void Peer::dispatch(uint32_t op, Reader &rx, Writer &tx) {
    Peer &peer = *this;
    require(thread == host::MainThread() && fault.empty());
    ++requests;
    switch (op) {
    case filesOp: {
        require(api->game_files != nullptr);
        auto pattern = rx.string();
        bool names = rx.get<bool>();
        rx.finish();
        // Enumeration already snapshots the list. Send one batch and run
        // callbacks on the worker, preserving early stop and reentrancy.
        MmlFileFn emit = [](const char *name, const char *source, void *data) -> int {
            auto &out = *static_cast<Writer *>(data);
            out.string(name);
            out.string(source);
            return 0;
        };
        int n = api->game_files(mod, pattern, names ? emit : nullptr, &tx);
        if (!names) tx.field(n);
        else tx.string(nullptr);
        break;
    }
    case logOp: {
        auto level = rx.get<int>();
        auto message = rx.string();
        rx.finish();
        require(level >= MML_LOG_DEBUG && level <= MML_LOG_ERROR && message);
        api->log(mod, static_cast<MmlLogLevel>(level), "%s", message);
        break;
    }
#define HOST_CALLS
#include "compat32.inc"
#undef HOST_CALLS
    default: throw std::runtime_error("unknown Win32 SDK method");
    }
}

// Registration, callbacks and native release notifications share the game
// thread. An empty list makes release independent of native mod count.
static Instance *first;
struct Instance {
    Instance *next = first;
    Instance() { first = this; }
    Peer endpoint;
    Handle mapping, request, response, process, job;
    DWORD processId = 0;
    bool started = false;
    ~Instance() {
        auto **link = &first;
        while (*link && *link != this) link = &(*link)->next;
        if (*link) *link = next;
        if (process.value && WaitForSingleObject(process.value, 0) != WAIT_OBJECT_0) {
            TerminateJobObject(job.value, 1);
            WaitForSingleObject(process.value, 1000);
        }
        if (endpoint.box) UnmapViewOfFile(endpoint.box);
    }
    void launch() {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        mapping.value = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Mailbox), nullptr);
        request.value = CreateEventW(&sa, FALSE, FALSE, nullptr);
        response.value = CreateEventW(&sa, FALSE, FALSE, nullptr);
        require(mapping.value && request.value && response.value, "Win32 worker channel");
        endpoint.box = static_cast<Mailbox *>(MapViewOfFile(mapping.value, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Mailbox)));
        require(endpoint.box != nullptr, "Win32 worker channel mapping");
        endpoint.box->contract = schema;
        endpoint.send = request.value;
        endpoint.receive = response.value;

        job.value = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION policy{};
        policy.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(job.value && SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &policy,
                                                     sizeof policy), "Win32 worker lifetime");
        HANDLE inherited[] = {mapping.value, request.value, response.value};
        Attributes attributes;
        attributes.setup(inherited, job.value);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.lpAttributeList = attributes.list;
        PROCESS_INFORMATION pi{};
        auto path = host::Wide(program());
        std::wstring command = L"\"" + path + L"\"";
        for (auto h : inherited) command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(h));
        if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                            host::Wide(host::GameDir()).c_str(), &si.StartupInfo, &pi)) {
            throw std::runtime_error("Win32 SDK process creation failed (" + std::to_string(GetLastError()) + ")");
        }
        for (auto h : inherited) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
        CloseHandle(pi.hThread);
        endpoint.other = process.value = pi.hProcess;
        processId = pi.dwProcessId;
    }
};

bool isWin32(const std::string &path, bool dll) {
    std::ifstream file(host::Wide(path), std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS32 nt{};
    return file.read(reinterpret_cast<char *>(&dos), sizeof dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
           dos.e_lfanew >= sizeof dos && file.seekg(dos.e_lfanew) &&
           file.read(reinterpret_cast<char *>(&nt), sizeof nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
           nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
           nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
           ((nt.FileHeader.Characteristics & IMAGE_FILE_DLL) != 0) == dll;
}
bool available() { return isWin32(program(), false); }

std::vector<std::string> surface(const MmlHost &api) {
    std::vector<std::string> result;
#define COMPAT_FUNCTION(member, index) if (MML_HAS(&api, member)) result.push_back(#member);
#include "compat32.inc"
#undef COMPAT_FUNCTION
    return result;
}

bool start(Worker &worker, const MmlHost &api, MmlMod *owner, const std::string &path, std::string *error) {
    try {
        require(isWin32(path), "Win32 DLL changed while loading");
        require(available(), "install mml/compat32/mml-compat32.exe from this x64 package");
        worker = std::make_shared<Instance>();
        auto &peer = worker->endpoint;
        peer.mod = owner;
        peer.api = &api;
        worker->launch();
        Writer tx(peer);
        tx.string(path.c_str());
        tx.string(api.game_build());
        tx.string(api.game_dir());
        tx.string(MML_HAS(&api, save_dir) ? api.save_dir() : "");
        tx.string(api.mod_id(owner));
        tx.string(api.mod_dir(owner));
        tx.field(static_cast<uint32_t>(GetCurrentProcessId()));
#define COMPAT_FUNCTION(member, index) tx.field(static_cast<uint8_t>(MML_HAS(&api, member)));
#include "compat32.inc"
#undef COMPAT_FUNCTION
        peer.call(loadOp, tx).finish();
        require(peer.fault.empty(), "Win32 worker failed in load callback");
        worker->started = true;
        return true;
    } catch (const std::exception &e) {
        *error = e.what();
        return false;
    }
}
void stop(const Worker &worker, bool faulted) {
    auto &peer = worker->endpoint;
    if (faulted || !worker->started || !peer.fault.empty()) return;
    try {
        Writer tx(peer);
        peer.call(unloadOp, tx).finish();
        WaitForSingleObject(worker->process.value, 500);
    } catch (const std::exception &e) {
        host::Log(MML_LOG_ERROR, peer.api->mod_id(peer.mod), "Win32 unload: %s", e.what());
    }
}
uint32_t pid(const Worker &worker) { return worker->processId; }
uint64_t entries(const Worker &worker) { return worker->endpoint.callbacks; }
uint64_t requests(const Worker &worker) { return worker->endpoint.requests; }
bool poll(const Worker &worker, std::string *error) {
    auto &peer = worker->endpoint;
    ++peer.serial;
    if (peer.fault.empty()) {
        try {
            if (WaitForSingleObject(worker->process.value, 0) == WAIT_OBJECT_0)
                throw std::runtime_error("Win32 worker exited");
            if (InterlockedCompareExchange(&peer.box->posted, 0, 0)) {
                Writer tx(peer);
                peer.call(postedOp, tx).finish();
            }
        } catch (const std::exception &e) { peer.failed(e.what()); }
    }
    if (peer.fault.empty()) return true;
    *error = peer.fault;
    return false;
}
void released(void *object) {
    for (auto *it = first; it; it = it->next) it->endpoint.forget(object);
}
void retire(const Worker &worker, const MmlEvent &ev) {
    auto &peer = worker->endpoint;
    if (ev.type == MML_EVENT_MISSION_CLOSE) {
        peer.handles.clear();
        peer.objects.clear();
    } else if (ev.type == MML_EVENT_ACTOR_DESTROYED) {
        peer.forget(ev.actor);
    }
}
} // namespace compat32
