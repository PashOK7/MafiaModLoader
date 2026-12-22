// The game's own script machine for agents and mods: programs in the mission scripts' language, compiled and run by
// the game's interpreter (C_program), as the missions run theirs (mml.h script_*, docs/SCRIPTS.md).
//
// A program is a standalone C_program of the loader's: the game's operator new, its constructor (the standalone
// vtable, whose Process is the full opcode switch), the source compiled by the game's own Compile (each line by the
// vtable's DecodeInstruction and DecodeParams; the loader stops at the first line that does not compile and says
// which), its registers given before it starts (256 floats, 64 actors, 64 frames: allocated with the game's new, as
// its dim_* would), then CallProcess once a mission tick, after the mission's own tick: what the game's entities do
// with theirs in their AI. It ends at END (the game leaves it standing on it) or after its last instruction; a fault
// in a command stops it (the guard says where); the mission's close stops every program (their actors go); an
// actor deleted is taken out of every program's act[] (the game's own InvalidateActorReg). A finished program is
// freed by the game's Done and deleting destructor.
//
// Init is not called: it frees the registers and compiles again; the loader does its work itself (the counters a
// constructed program has, the line before set to -1, the compile).
//
// Bridge methods (game thread): script.run {code, owner, act: {"0": "player" | "car" | "0x..."}, flt: {"0": 1.5}, timeout_ms},
// script.state {id}, script.stop {id | "all"}, script.list.
#include "host.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include "json.hpp"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#include "mml/engine_scripts.h"
#else
#include "mml/game/game.h"
#include "mml/game/game_build.h"
#endif

using json = nlohmann::json;

namespace host {
namespace {

#ifdef MML_ENGINE_PORT
MmlEngineScripts vm{};
const unsigned &kPc = vm.pc, &kLineBefore = vm.previous, &kCallHead = vm.saved, &kOwner = vm.actor,
               &kFlt = vm.floats, &kFltCount = vm.float_count, &kFrm = vm.frames, &kFrmCount = vm.frame_count,
               &kAct = vm.actors, &kActCount = vm.actor_count, &kSwitchAt = vm.priority;
#else
enum { kProgSize = 0x80, kInstrBegin = 0x10, kInstrEnd = 0x14, kPc = 0x1C, kLineBefore = 0x20, kCallHead = 0x40, kOwner = 0x44,
       kFlt = 0x48, kFltCount = 0x4C, kFrm = 0x50, kFrmCount = 0x54, kAct = 0x58, kActCount = 0x5C, kSwitchAt = 0x60 };
#endif
enum { kOpEnd = 6, kFlts = 256, kActs = 64, kFrms = 64 };
enum { kSlotDecodeInstruction = 6 };

using ThisFn = void(__fastcall *)(uintptr_t self, void *edx);
using SetSourceFn = void(__fastcall *)(uintptr_t self, void *edx, const char *text);
using CompileFn = int(__fastcall *)(uintptr_t self, void *edx, char *text, int stop, int *at, int *len);
using ProcessFn = char(__fastcall *)(uintptr_t self, void *edx, int ms);
using ActorFn = void(__fastcall *)(uintptr_t self, void *edx, uintptr_t actor);
using DeleteFn = void(__fastcall *)(uintptr_t self, void *edx, int flags);
using DecodeFn = int(__fastcall *)(uintptr_t self, void *edx, const char *line, int *len);
using NewFn = void *(__cdecl *)(size_t size);

uint32_t R32(uintptr_t a) { uint32_t v = 0; MemRead(a, &v, 4); return v; }
uintptr_t RP(uintptr_t a) { uintptr_t v = 0; MemRead(a, &v, sizeof v); return v; }
void WP(uintptr_t a, uintptr_t v) { MemWrite(a, &v, sizeof v); }
void W32(uintptr_t a, uint32_t v) { MemWrite(a, &v, 4); }

uintptr_t g_faultAt;
int Note(EXCEPTION_POINTERS *e) {
    g_faultAt = reinterpret_cast<uintptr_t>(e->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_EXECUTE_HANDLER;
}
template <class F> DWORD Guarded(F &f) {
    __try { f(); return 0; } __except (Note(GetExceptionInformation())) { return GetExceptionCode(); }
}

#ifdef MML_ENGINE_PORT
bool Known() { return vm.size && EngineWorldReady(); }
bool InMission() { return engine::ready(); }
#else
const game::ExeBuild &E() { return game::Exe(); }
bool Known() { return game::g_exe && E().progCtor && E().gameNew; }
bool InMission() { return game::Mission() != nullptr; }
#endif

struct Script {
    int id;
    MmlMod *mod = nullptr;      // null: the bridge's
    MmlScriptFn fn = nullptr;
    void *user = nullptr;
    uintptr_t prog = 0;
    std::vector<int> lines;     // the source line (1-based) of each instruction
    int state = MML_SCRIPT_RUNNING;
    std::string error;
    int line = 0;
    DWORD started = 0, timeout = 30000, ended = 0;
    unsigned ticks = 0;
    json result;                // the registers as it ended
};
std::vector<std::unique_ptr<Script>> g_scripts;   // running, and the last finished ones (for script.state)
int g_nextId = 1;

uintptr_t Commands(uintptr_t prog, unsigned *n) {
#ifdef MML_ENGINE_PORT
    const MmlEngineCommand *p = nullptr;
    *n = vm.commands(reinterpret_cast<void *>(prog), &p);
    return reinterpret_cast<uintptr_t>(p);
#else
    const auto b = RP(prog + kInstrBegin), e = RP(prog + kInstrEnd);
    *n = b && e >= b ? static_cast<unsigned>((e - b) / 8) : 0;
    return b;
#endif
}
unsigned Instructions(uintptr_t prog) {
    unsigned n = 0;
    Commands(prog, &n);
    return n;
}
uintptr_t Instruction(uintptr_t prog, unsigned pc) {
    unsigned n = 0;
    const auto base = Commands(prog, &n);
    return pc < n && base ? base + sizeof(void *) * 2 * pc : 0;
}
void RunStep(uintptr_t prog, int ms) {
#ifdef MML_ENGINE_PORT
    vm.process(reinterpret_cast<void *>(prog), ms);
#else
    reinterpret_cast<ProcessFn>(E().progCallProcess)(prog, nullptr, ms);
#endif
}
void Done(uintptr_t prog) {
#ifdef MML_ENGINE_PORT
    vm.done(reinterpret_cast<void *>(prog));
#else
    reinterpret_cast<ThisFn>(E().progDone)(prog, nullptr);
#endif
}

void *GameNew(size_t n) {
    void *p = nullptr;
#ifdef MML_ENGINE_PORT
    auto call = [&] { p = vm.allocate(static_cast<unsigned>(n)); };
#else
    auto call = [&] { p = reinterpret_cast<NewFn>(E().gameNew)(n); };
#endif
    if (Guarded(call) || !p) return nullptr;
    memset(p, 0, n);
    return p;
}

std::string Hex(uintptr_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%0*llX", static_cast<int>(2 * sizeof v), static_cast<unsigned long long>(v));
    return b;
}
#ifdef MML_ENGINE_PORT
std::string FrameName(uintptr_t frame) {
    char buf[128]{};
    if (frame && Known()) engine::attempt([&] {
        if (const char *name = engine::world.name(reinterpret_cast<void *>(frame))) strncpy_s(buf, name, _TRUNCATE);
    });
    return buf;
}
uintptr_t ActorFrame(uintptr_t a) {
    void *frame = nullptr;
    if (a && Known()) engine::attempt([&] { frame = engine::world.frame(reinterpret_cast<void *>(a)); });
    return reinterpret_cast<uintptr_t>(frame);
}
int ActorType(uintptr_t a) {
    int type = 0;
    if (a && Known()) engine::attempt([&] { type = engine::world.type(reinterpret_cast<void *>(a)); });
    return type;
}
#else
std::string FrameName(uintptr_t frame) {
    char buf[96] = {};
    uintptr_t p = R32(frame + game::kFrameName);
    if (!p) return "";
    for (size_t i = 0; i + 1 < sizeof buf; i++)
        if (!MemRead(p + i, buf + i, 1) || !buf[i]) { buf[i] = 0; break; }
    return buf;
}
uintptr_t ActorFrame(uintptr_t a) { return RP(a + game::kActorFrame); }
int ActorType(uintptr_t a) { return static_cast<int>(R32(a + game::kActorType)); }
#endif

// Retail builds leave debug_text unwired. Store its operand in the instruction itself, so the
// interpreter owns its lifetime in exactly the same way as the operands of its other commands.
constexpr uint32_t kOpDebugText = 0x4D4C;
struct DebugOperand { char text[160]; int reg; };
#ifndef MML_ENGINE_PORT
using DecodeParamsFn = char(__fastcall *)(uintptr_t, void *, const char *, uint32_t *);
DecodeFn oDebugDecode;
DecodeParamsFn oDebugParams;
#endif
struct DebugMessage { void *owner; std::string text; };
std::deque<DebugMessage> g_debugMessages;

const char *SkipSpaces(const char *s) {
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

int DebugName(const char *line, int *len) {
    constexpr char keyword[] = "debug_text";
    constexpr size_t length = sizeof keyword - 1;
    if (line && !_strnicmp(line, keyword, length) &&
        (!line[length] || line[length] == ' ' || line[length] == '\t')) {
        if (len) *len = static_cast<int>(length);
        return kOpDebugText;
    }
    return 0;
}

int DebugParams(const char *args, void **out) {
    if (!out) return 0;
    if (!args) return 0;
    const char *start = SkipSpaces(args);
    const char *end;
    int reg = -1;
    if (*start == '"') {
        end = strchr(++start, '"');
        if (!end) return 0;
        const char *rest = SkipSpaces(end + 1);
        if (*rest == ',') {
            const char *number = SkipSpaces(rest + 1);
            char *tail;
            const long index = strtol(number, &tail, 10);
            if (tail == number || index < 0 || index > 65535) return 0;
            reg = static_cast<int>(index);
            rest = SkipSpaces(tail);
        }
        if (*rest && *rest != '\r' && *rest != '\n') return 0;
    } else {
        end = start + strcspn(start, "\r\n");
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
    }
    if (static_cast<size_t>(end - start) >= sizeof(DebugOperand::text)) return 0;
    auto *operand = static_cast<DebugOperand *>(GameNew(sizeof(DebugOperand)));
    if (!operand) return 0;
    memcpy(operand->text, start, end - start);
    operand->reg = reg;
    *out = operand;
    return 1;
}

std::string ExpandDebugValue(uintptr_t prog, char kind, int reg) {
    if (reg < 0) return "?";
    if (kind == 'n') {
        const uintptr_t base = RP(prog + kFlt);
        float value;
        if (!base || static_cast<unsigned>(reg) >= R32(prog + kFltCount) ||
            !MemRead(base + 4 * reg, &value, sizeof value)) return "?";
        char number[32];
        snprintf(number, sizeof number, "%.7g", static_cast<double>(value));
        return number;
    }
    const uintptr_t base = RP(prog + kAct);
    if (!base || static_cast<unsigned>(reg) >= R32(prog + kActCount)) return "?";
    const uintptr_t actor = RP(base + sizeof(void *) * reg);
    if (!actor) return "(null)";
    const std::string name = FrameName(ActorFrame(actor));
    return name.empty() ? "?" : name;
}

void DebugExecute(uintptr_t prog) {
    if (g_debugMessages.size() >= 256) return;
    const unsigned pc = R32(prog + kPc);
    const uintptr_t instr = Instruction(prog, pc);
    if (!instr) return;
    if (R32(instr) != kOpDebugText) return;
    DebugOperand operand{};
    if (!MemRead(RP(instr + sizeof(void *)), &operand, sizeof operand)) return;
    operand.text[sizeof operand.text - 1] = 0;
    std::string expanded;
    for (const char *p = operand.text; *p; ++p) {
        if (*p == '%' && p[1] == '%') { expanded += *++p; continue; }
        if (*p == '%' && (p[1] == 'n' || p[1] == 'a')) { expanded += ExpandDebugValue(prog, *++p, operand.reg); continue; }
        expanded += *p;
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, expanded.c_str(), -1, nullptr, 0))
        expanded = AcpToUtf8(expanded.c_str());
    g_debugMessages.push_back({reinterpret_cast<void *>(RP(prog + kOwner)), std::move(expanded)});
}

#ifndef MML_ENGINE_PORT
int __fastcall DecodeDebug(uintptr_t prog, void *edx, const char *line, int *len) {
    return DebugName(line, len) ? kOpDebugText : oDebugDecode(prog, edx, line, len);
}
char __fastcall DecodeDebugParams(uintptr_t prog, void *edx, const char *args, uint32_t *instr) {
    if (!instr || instr[0] != kOpDebugText) return oDebugParams(prog, edx, args, instr);
    void *operand = nullptr;
    if (!DebugParams(args, &operand)) return 0;
    instr[1] = reinterpret_cast<uintptr_t>(operand);
    return 1;
}
void RunDebugText(MmlMidContext *ctx, void *) {
    if (ctx->eax == kOpDebugText - 1) DebugExecute(ctx->ebp);
}
#endif

void DispatchDebugText() {
    // Deliver after the interpreter returns. Subscribers may stop scripts or remove their actors.
    for (size_t count = g_debugMessages.size(); count && !g_debugMessages.empty(); --count) {
        auto message = std::move(g_debugMessages.front());
        g_debugMessages.pop_front();
        MmlEvent ev{};
        ev.type = MML_EVENT_SCRIPT_DEBUG_TEXT;
        ev.actor = message.owner;
        ev.name = message.text.c_str();
        Dispatch(ev);
    }
}

template <size_t N> bool CodeMatches(uintptr_t at, const unsigned char (&bytes)[N]) {
    unsigned char actual[N];
    return at && MemRead(at, actual, N) && memcmp(actual, bytes, N) == 0;
}

// The registers now: the floats up to the last that is not 0, the actors and frames that are set.
json Registers(uintptr_t prog) {
    json out = {{"flt", json::array()}, {"act", json::array()}, {"frm", json::array()}};
    uint32_t nf = std::min<uint32_t>(R32(prog + kFltCount), 4096), na = std::min<uint32_t>(R32(prog + kActCount), 4096),
             nr = std::min<uint32_t>(R32(prog + kFrmCount), 4096);
    std::vector<float> f(nf);
    if (nf && MemRead(RP(prog + kFlt), f.data(), nf * 4)) {
        size_t last = nf;
        while (last > 0 && f[last - 1] == 0.0f) last--;
        for (size_t i = 0; i < last; i++) out["flt"].push_back(std::round(f[i] * 1e5) / 1e5);
    }
    for (uint32_t i = 0; i < na; i++) {
        uintptr_t a = RP(RP(prog + kAct) + sizeof(void *) * i);
        if (!a) continue;
        uintptr_t frame = ActorFrame(a);
        out["act"].push_back({{"i", i}, {"actor", Hex(a)}, {"type", ActorType(a)}, {"model", frame ? FrameName(frame) : ""}});
    }
    for (uint32_t i = 0; i < nr; i++) {
        uintptr_t fr = RP(RP(prog + kFrm) + sizeof(void *) * i);
        if (fr) out["frm"].push_back({{"i", i}, {"frame", Hex(fr)}, {"name", FrameName(fr)}});
    }
    return out;
}

void Free(Script *s) {
    if (!s->prog) return;
    uintptr_t prog = s->prog;
    s->prog = 0;
    auto call = [&] {
        Done(prog);
#ifdef MML_ENGINE_PORT
        vm.destroy(reinterpret_cast<void *>(prog));
#else
        reinterpret_cast<DeleteFn>(R32(E().progVt))(prog, nullptr, 1);
#endif
    };
    if (DWORD ex = Guarded(call)) HWARN("script %d: freeing it faulted (%08X at %s)", s->id, static_cast<unsigned>(ex), DescribeAddress(g_faultAt).c_str());
}

struct CallArgs { MmlScriptFn fn; const MmlScriptResult *r; void *user; };
void CallTramp(void *p) {
    CallArgs *a = static_cast<CallArgs *>(p);
    a->fn(a->r, a->user);
}

// A program ends: its registers kept, its mod told (behind its guard), the game's program freed.
void End(Script *s, int state, const std::string &why, bool tell) {
    if (s->state != MML_SCRIPT_RUNNING) return;
    s->state = state;
    s->error = why;
    s->ended = GetTickCount();
    std::vector<float> flt;
    std::vector<void *> act, frm;
    if (s->prog) {
        s->result = Registers(s->prog);
        uint32_t nf = std::min<uint32_t>(R32(s->prog + kFltCount), 4096), na = std::min<uint32_t>(R32(s->prog + kActCount), 4096),
                 nr = std::min<uint32_t>(R32(s->prog + kFrmCount), 4096);
        flt.resize(nf);
        act.resize(na);
        frm.resize(nr);
        if (nf) MemRead(RP(s->prog + kFlt), flt.data(), nf * 4);
        if (na) MemRead(RP(s->prog + kAct), act.data(), na * sizeof(void *));
        if (nr) MemRead(RP(s->prog + kFrm), frm.data(), nr * sizeof(void *));
    }
    Free(s);
    const char *names[] = {"running", "done", "failed", "stopped"};
    if (state == MML_SCRIPT_DONE) HLOG("script %d of %s: done (%u ticks)", s->id, ModIdOf(s->mod), s->ticks);
    else HWARN("script %d of %s: %s: %s", s->id, ModIdOf(s->mod), names[state], why.c_str());
    EventsRecord("SCRIPT_ENDED", json({{"id", s->id}, {"owner", ModIdOf(s->mod)}, {"state", names[state]}, {"why", why}}).dump(-1, ' ', false, json::error_handler_t::replace));
    if (!tell || !s->mod || !s->fn || !ModAlive(s->mod)) return;
    MmlScriptResult r{};
    r.size = sizeof r;
    r.handle = s->id;
    r.state = state;
    r.error = s->error.c_str();
    r.line = s->line;
    r.flt = flt.data();
    r.flt_count = static_cast<int>(flt.size());
    r.act = act.data();
    r.act_count = static_cast<int>(act.size());
    r.frm = frm.data();
    r.frm_count = static_cast<int>(frm.size());
    CallArgs args{s->fn, &r, s->user};
    ModCall(s->mod, CallTramp, &args, "a script's callback");
}

// Finished programs are kept for script.state: the last 32.
void Trim() {
    size_t done = 0;
    for (auto &s : g_scripts) done += s->state != MML_SCRIPT_RUNNING;
    for (size_t i = 0; i < g_scripts.size() && done > 32;) {
        if (g_scripts[i]->state != MML_SCRIPT_RUNNING) { g_scripts.erase(g_scripts.begin() + i); done--; }
        else i++;
    }
}

Script *Find(int id) {
    for (auto &s : g_scripts) if (s->id == id) return s.get();
    return nullptr;
}
// The programs' ids now (a callback may run new programs: the vector changes under a loop over it).
std::vector<int> RunningIds() {
    std::vector<int> ids;
    for (auto &s : g_scripts) if (s->state == MML_SCRIPT_RUNNING) ids.push_back(s->id);
    return ids;
}

// Registers of the game's kind (allocated with its new: its Done frees them, its dim_* replaces them).
bool GiveRegisters(uintptr_t prog, void *const *acts, int nacts, const float *flts, int nflts, void *const *frms = nullptr,
                   int nfrms = 0) {
    int na = std::max(static_cast<int>(kActs), nacts), nf = std::max(static_cast<int>(kFlts), nflts);
    auto give = [&](unsigned reg, unsigned count, int n, size_t width, const void *values, int used) {
        void *block = GameNew(width * static_cast<size_t>(n));
        if (!block) return false;
        // Transfer each block immediately. Done owns it even if the next allocation fails.
        WP(prog + reg, reinterpret_cast<uintptr_t>(block));
        W32(prog + count, static_cast<uint32_t>(n));
        if (values && used > 0) memcpy(block, values, width * static_cast<size_t>(std::min(n, used)));
        return true;
    };
    if (!give(kAct, kActCount, na, sizeof(void *), acts, nacts) ||
        !give(kFlt, kFltCount, nf, sizeof(float), flts, nflts) ||
        !give(kFrm, kFrmCount, kFrms, sizeof(void *), frms, nfrms)) return false;
    return true;
}

// The text as the game's compiler wants it: one command a line, no empty lines (it takes them as errors), no leading
// blanks or tabs; each kept line's number in `lines` (1-based, in `code`).
bool PrepareText(const char *code, std::string *out, std::vector<int> *lines, std::string *err) {
    std::string text;
    int number = 0;
    const char *p = code;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\n' && *e != '\r') e++;
        number++;
        std::string line(p, e);
        size_t a = line.find_first_not_of(" \t"), b = line.find_last_not_of(" \t");
        line = a == std::string::npos ? "" : line.substr(a, b - a + 1);
        for (char &c : line) if (c == '\t') c = ' ';
        if (!line.empty() && line.compare(0, 2, "//") != 0) {
            text += line + "\n";
            lines->push_back(number);
        }
        if (*e == '\r' && e[1] == '\n') e++;
        p = *e ? e + 1 : e;
    }
    if (lines->empty()) { *err = "code: no command in it"; return false; }
    if (!text.empty()) text.pop_back();
    *out = text;
    return true;
}

// The text given to a constructed program and compiled by its own vtable (a standalone program's, an entity's: its
// DecodeInstruction knows its own commands). false: a line did not compile (err names it) or the compile faulted.
bool CompileText(uintptr_t prog, const std::string &text, const std::vector<int> &lines, std::string *err) {
#ifndef MML_ENGINE_PORT
    const game::ExeBuild &x = E();
#endif
    int errors = 0, at = -1, len = 0;
    std::vector<char> buf(text.begin(), text.end());
    buf.push_back(0);
    auto make = [&] {
#ifdef MML_ENGINE_PORT
        errors = vm.compile(reinterpret_cast<void *>(prog), buf.data(), &at, &len);
        if (!errors && Instructions(prog) != lines.size()) errors = 1;
#else
        reinterpret_cast<SetSourceFn>(x.progSetSource)(prog, nullptr, text.c_str());
        errors = reinterpret_cast<CompileFn>(x.progCompile)(prog, nullptr, buf.data(), 1, &at, &len);
#endif
    };
    if (DWORD ex = Guarded(make)) {
        *err = "compiling faulted (" + Hex(ex) + " at " + DescribeAddress(g_faultAt) + ")";
        return false;
    }
    if (errors) {
        // the line the compiler stopped at: by its offset in the text it was given
        int index = 0;
        for (int i = 0; i < at && i < static_cast<int>(text.size()); i++) index += text[i] == '\n';
        std::string bad = at >= 0 && at < static_cast<int>(text.size()) ? text.substr(static_cast<size_t>(at), static_cast<size_t>(std::max(len, 0))) : "";
        int known = -1, nameLen = 0;
#ifdef MML_ENGINE_PORT
        auto decode = [&] { known = vm.decode(reinterpret_cast<void *>(prog), bad.data(), &nameLen); };
#else
        auto decode = [&] { known = reinterpret_cast<DecodeFn>(R32(R32(prog) + 4 * kSlotDecodeInstruction))(prog, nullptr, bad.c_str(), &nameLen); };
#endif
        Guarded(decode);
        int src = index < static_cast<int>(lines.size()) ? lines[static_cast<size_t>(index)] : 0;
        *err = "line " + std::to_string(src) + ": \"" + bad + "\": " + (known < 0 ? "not a command of the game's" : "its arguments are not understood");
        return false;
    }
    W32(prog + kLineBefore, 0xFFFFFFFF);   // (what Init sets)
    return true;
}

// A program compiled and given its registers (s->prog, s->lines, s->id set); false: refused (err, logged for a mod).
bool Build(Script *s, MmlMod *mod, const char *code, void *owner, void *const *acts, int nacts, const float *flts, int nflts,
           std::string *err) {
    if (!Known()) { *err = "the script machine is not known for this build"; return false; }
    if (!code || !*code) { *err = "code: the program's text"; return false; }
    if (nacts < 0 || nacts > 4096 || nflts < 0 || nflts > 4096) { *err = "acts, flts: at most 4096"; return false; }
    if (MissionState() == MML_MISSION_NONE || !InMission()) { *err = "no mission: programs run in the mission's tick"; return false; }
#ifdef MML_ENGINE_PORT
    if (!EngineScriptsReady()) { *err = "the native script service is unavailable"; return false; }
    if (owner && !engine::known(owner, false)) { *err = "unknown script owner"; return false; }
    for (int i = 0; acts && i < nacts; ++i)
        if (acts[i] && !engine::known(acts[i], false)) { *err = "unknown actor register"; return false; }
#endif
    std::string text;
    if (!PrepareText(code, &text, &s->lines, err)) return false;
#ifdef MML_ENGINE_PORT
    uintptr_t prog = 0;
    auto make = [&] { prog = reinterpret_cast<uintptr_t>(vm.create()); };
#else
    uintptr_t prog = reinterpret_cast<uintptr_t>(GameNew(kProgSize));
    if (!prog) { *err = "the game's new failed"; return false; }
    auto make = [&] { reinterpret_cast<ThisFn>(E().progCtor)(prog, nullptr); };
#endif
    s->id = g_nextId++;
    if (DWORD ex = Guarded(make)) { *err = "making the program faulted (" + Hex(ex) + " at " + DescribeAddress(g_faultAt) + ")"; return false; }
    if (!prog) { *err = "the game's new failed"; return false; }
    s->prog = prog;
    if (!CompileText(prog, text, s->lines, err)) {
        Free(s);
        return false;
    }
    WP(prog + kOwner, reinterpret_cast<uintptr_t>(owner));
    if (!GiveRegisters(prog, acts, nacts, flts, nflts)) { Free(s); *err = "the game's new failed for the registers"; return false; }
    s->mod = mod;
    return true;
}

} // namespace

// An order's code into a program already made (an entity's own, C_entity +0xA9C): its instructions and registers
// freed by its own Done first, the text compiled by its vtable, the registers given (frames too). The program is
// the game's: it runs in its entity's AI, not in ScriptTick.
bool ScriptCompileInto(uintptr_t prog, const char *prefix, const char *code, void *const *acts, int nacts, const float *flts, int nflts,
                       void *const *frms, int nfrms, std::vector<int> *lines, std::string *err) {
    if (!Known()) { *err = "the script machine is not known for this build"; return false; }
    if (!code || !*code) { *err = "code: the order's text"; return false; }
    if (nacts < 0 || nacts > 4096 || nflts < 0 || nflts > 4096 || nfrms < 0 || nfrms > kFrms) { *err = "acts, flts: at most 4096, frames 64"; return false; }
    std::string text;
    if (!PrepareText(code, &text, lines, err)) return false;
    if (prefix && *prefix) {   // a line of the loader's before the code (line 0: not one of the code's)
        text = std::string(prefix) + "\n" + text;
        lines->insert(lines->begin(), 0);
    }
    auto done = [&] { Done(prog); };
    if (DWORD ex = Guarded(done)) { *err = "the old program's Done faulted (" + Hex(ex) + " at " + DescribeAddress(g_faultAt) + ")"; return false; }
    if (!CompileText(prog, text, *lines, err)) return false;
    if (!GiveRegisters(prog, acts, nacts, flts, nflts, frms, nfrms)) { *err = "the game's new failed for the registers"; return false; }
    W32(prog + kPc, 0);
    // +0x60 is where the entity's ScriptSwitch hands it between its script and its AI (C_entity +0xAFC): an action
    // command gives the AI the entity with +0xF58 at 1, the AI's empty queue puts that at 0, and the script takes the
    // entity back (0x400, the command done) once +0xF58 is below +0x60. Init makes it 0.5 for a program with
    // instructions and 0 for an empty one (1.2 0x461580, 1.0 0x5AF780), so a person made without a script would
    // never take a finished order back: it is set as Init sets it for a program that has some.
    W32(prog + kSwitchAt, 0x3F000000);   // 0.5f
    return true;
}

// Where a program stands: its pc, its instructions' count, whether that instruction is END.
void ScriptWhere(uintptr_t prog, unsigned *pc, unsigned *count, bool *atEnd) {
    *count = Instructions(prog);
    *pc = R32(prog + kPc);
    *atEnd = *pc < *count && R32(Instruction(prog, *pc)) == kOpEnd;
}

int ScriptRun(MmlMod *mod, const char *code, void *owner, void *const *acts, int nacts, const float *flts, int nflts, uint32_t timeout,
              MmlScriptFn fn, void *user, std::string *err) {
    auto s = std::make_unique<Script>();
    if (!Build(s.get(), mod, code, owner, acts, nacts, flts, nflts, err)) return 0;
    uintptr_t prog = s->prog;
    s->fn = fn;
    s->user = user;
    s->started = GetTickCount();
    s->timeout = timeout ? timeout : 30000;
    int id = s->id;
    HLOG("script %d of %s: %u instructions compiled", id, ModIdOf(mod), Instructions(prog));
    g_scripts.push_back(std::move(s));
    Trim();
    return id;
}

// A program run at once, to its end, in this frame: the game's interpreter steps it until it stands on its END or
// past its last line (CallProcess returns at an instruction that gives the frame back: END, a wait). A command that
// waits for the game's frames (wait, human_waittoready...) cannot end here: the program is stopped there, an error.
bool ScriptExec(const char *code, void *owner, void *const *acts, int nacts, const float *flts, int nflts, std::vector<float> *fltOut,
                std::vector<void *> *actOut, std::string *err) {
    Script s;
    if (!Build(&s, nullptr, code, owner, acts, nacts, flts, nflts, err)) return false;
    uintptr_t prog = s.prog;
    bool done = false;
    for (int i = 0; i < 8 && !done; i++) {
        unsigned pc = R32(prog + kPc);
        auto step = [&] { RunStep(prog, 0); };
        if (DWORD ex = Guarded(step)) {
            *err = "line " + std::to_string(pc < s.lines.size() ? s.lines[pc] : 0) + " faulted (" + Hex(ex) + " at " + DescribeAddress(g_faultAt) + ")";
            Free(&s);
            return false;
        }
        unsigned n = Instructions(prog);
        pc = R32(prog + kPc);
        done = pc >= n || (R32(Instruction(prog, pc)) == kOpEnd && !RP(prog + kCallHead));
        if (!done && i == 7) *err = "line " + std::to_string(pc < s.lines.size() ? s.lines[pc] : 0) + " waits for the game's frames: run it with script_run";
    }
    if (done) {
        uint32_t nf = std::min<uint32_t>(R32(prog + kFltCount), 4096), na = std::min<uint32_t>(R32(prog + kActCount), 4096);
        if (fltOut) { fltOut->assign(nf, 0.0f); if (nf) MemRead(RP(prog + kFlt), fltOut->data(), nf * 4); }
        if (actOut) { actOut->assign(na, nullptr); if (na) MemRead(RP(prog + kAct), actOut->data(), na * sizeof(void *)); }
    }
    Free(&s);
    return done;
}

// Each mission tick (after the mission's own): every running program one step, as the game's entities run theirs.
void ScriptTick(int ms) {
    if (g_scripts.empty()) { DispatchDebugText(); return; }
    for (int id : RunningIds()) {
        Script *s = Find(id);   // (a callback may run or stop others)
        if (!s || s->state != MML_SCRIPT_RUNNING || !s->prog) continue;
        if (GetTickCount() - s->started > s->timeout) { End(s, MML_SCRIPT_STOPPED, "its time ran out (" + std::to_string(s->timeout) + " ms)", true); continue; }
        uintptr_t prog = s->prog;
        unsigned pc = R32(prog + kPc);
        auto step = [&] { RunStep(prog, ms); };
        DWORD ex = Guarded(step);
        s->ticks++;
        if (ex) {
            s->line = pc < s->lines.size() ? s->lines[pc] : 0;
            End(s, MML_SCRIPT_FAILED, "line " + std::to_string(s->line) + " faulted (" + Hex(ex) + " at " + DescribeAddress(g_faultAt) + ")", true);
            continue;
        }
        unsigned n = Instructions(prog);
        pc = R32(prog + kPc);
        bool atEnd = pc < n && R32(Instruction(prog, pc)) == kOpEnd && !RP(prog + kCallHead);
        if (pc >= n || atEnd) End(s, MML_SCRIPT_DONE, "", true);
    }
    Trim();
    DispatchDebugText();
}

void ScriptMissionClose() {
    g_debugMessages.clear();
    for (int id : RunningIds())
        if (Script *s = Find(id)) End(s, MML_SCRIPT_STOPPED, "the mission closed", true);
}

#ifndef MML_ENGINE_PORT
void ScriptDebugInit() {
    if (!Known()) return;
    // MSE installs its own decoder hooks when Ultimate ASI Loader loads it.
    // Its trampoline copies the displaced bytes verbatim, so an earlier
    // relative jump from our hook would resolve to the wrong address.
    const auto mseFile = [](const std::string &path) {
        const DWORD attributes = PathAttributes(path);
        return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    };
    if (GetModuleHandleW(L"MSE.asi") ||
        mseFile(GameDir() + "MSE.asi") ||
        mseFile(GameDir() + "scripts\\MSE.asi") ||
        mseFile(GameDir() + "plugins\\MSE.asi")) {
        HLOG("script: MSE.asi owns the native script decoder hooks; loader debug_text is disabled");
        return;
    }
    const auto &e = E();
    const unsigned char decode12[] = {0xB8, 0x00, 0x38, 0x00, 0x00};
    const unsigned char decode10[] = {0xB8, 0x04, 0x37, 0x00, 0x00};
    const unsigned char params[] = {0x8B, 0x54, 0x24, 0x04, 0x83, 0xEC, 0x40};
    const unsigned char branch12[] = {0x0F, 0x87, 0x8A, 0xC5, 0x00, 0x00};
    const unsigned char branch10[] = {0x0F, 0x87, 0xAE, 0xC3, 0x00, 0x00};
    const bool is10 = &e == &game::kExe10;
    if (!CodeMatches(e.progDecodeInstruction, is10 ? decode10 : decode12) ||
        !CodeMatches(e.progDecodeParams, params) || !CodeMatches(e.progUnknownOpcodeBranch, is10 ? branch10 : branch12)) {
        HLOG("script: debug_text disabled, native code does not match");
        return;
    }
    auto *decode = reinterpret_cast<void *>(&DecodeDebug);
    auto *parse = reinterpret_cast<void *>(&DecodeDebugParams);
    std::string err;
    if (!HookAdd(nullptr, e.progDecodeInstruction, decode, reinterpret_cast<void **>(&oDebugDecode), &err) ||
        !HookAdd(nullptr, e.progDecodeParams, parse, reinterpret_cast<void **>(&oDebugParams), &err) ||
        !HookTakenBranch(e.progUnknownOpcodeBranch, RunDebugText, &err)) {
        if (oDebugParams) HookRemoveLink(nullptr, e.progDecodeParams, parse);
        if (oDebugDecode) HookRemoveLink(nullptr, e.progDecodeInstruction, decode);
        HLOG("script: debug_text disabled, %s", err.c_str());
        return;
    }
    HLOG("script: debug_text installed");
}
#else
bool EngineScriptsBind(const MmlEngineScripts *p) {
    if (!p || p->size < sizeof *p || !p->allocate || !p->create || !p->done || !p->destroy ||
        !p->commands || !p->compile || !p->decode || !p->process || !p->forget) return false;
    bool used[1024]{};
    auto field = [&](unsigned off, unsigned width) {
        if (off < sizeof(void *) || off > sizeof used - width || off % width) return false;
        for (unsigned i = off; i < off + width; ++i) {
            if (used[i]) return false;
            used[i] = true;
        }
        return true;
    };
    for (auto off : {p->pc, p->previous, p->priority, p->float_count, p->frame_count, p->actor_count})
        if (!field(off, 4)) return false;
    for (auto off : {p->saved, p->actor, p->floats, p->frames, p->actors})
        if (!field(off, sizeof(void *))) return false;
    vm = *p;
    return true;
}
bool EngineScriptsReady() { return Known() && engine::combatReady(); }
bool EngineScriptDebug() { return EngineScriptsReady() && vm.debug_text; }
int EngineDebugName(const char *line, int *length) {
    return vm.debug_text ? DebugName(line, length) : 0;
}
int EngineDebugParams(const char *args, void **operand) {
    return vm.debug_text ? DebugParams(args, operand) : 0;
}
void EngineDebugExecute(void *p) {
    if (p && EngineScriptDebug() && GetCurrentThreadId() == MainThread())
        engine::attempt([&] { DebugExecute(reinterpret_cast<uintptr_t>(p)); });
}
#endif

void ScriptActorGone(void *actor) {
    for (auto &message : g_debugMessages)
        if (message.owner == actor) message.owner = nullptr;
    for (auto &s : g_scripts) {
        if (s->state != MML_SCRIPT_RUNNING || !s->prog) continue;
        uintptr_t prog = s->prog;
#ifdef MML_ENGINE_PORT
        auto call = [&] {
            vm.forget(reinterpret_cast<void *>(prog), actor);
            if (RP(prog + kOwner) == reinterpret_cast<uintptr_t>(actor)) WP(prog + kOwner, 0);
        };
#else
        auto call = [&] { reinterpret_cast<ActorFn>(E().progInvalidateActor)(prog, nullptr, reinterpret_cast<uintptr_t>(actor)); };
#endif
        Guarded(call);
    }
}

void ScriptStop(MmlMod *mod, int handle) {
    Script *s = Find(handle);
    if (s && s->mod == mod) End(s, MML_SCRIPT_STOPPED, "stopped by its owner", true);
}

int ScriptState(MmlMod *mod, int handle) {
    Script *s = Find(handle);
    return s && s->mod == mod ? s->state : -1;
}

void ScriptsRemove(MmlMod *mod) {
    for (int id : RunningIds())
        if (Script *s = Find(id); s && s->mod == mod) End(s, MML_SCRIPT_STOPPED, "its mod unloaded", false);
}

#ifndef MML_ENGINE_PORT
bool ParseActor(const std::string &s, void **out, std::string *err) {
    if (!game::g_exe) { *err = "not a known build of the game: no actors"; return false; }
    if (s == "player") { *out = game::Player(); if (!*out) { *err = "no player"; return false; } return true; }
    if (s == "car") {
        *out = game::PlayerCar();
        if (!*out) *out = game::LastCar();
        if (!*out) { *err = "no car: the player has not driven one"; return false; }
        return true;
    }
    uintptr_t a = ParseAddress(s);
    if (!a) { *err = "an actor: \"player\", \"car\" or an address (\"0x...\"), not \"" + s + "\""; return false; }
    *out = reinterpret_cast<void *>(a);
    // an actor is an object whose vtable is in Game.exe's .rdata
    uint32_t vt = R32(a);
    if (!game::InExeSection(".rdata", vt)) { *err = Hex(a) + " is not an actor (no vtable of the game's)"; return false; }
    return true;
}
#endif

namespace {
// An actor named by the bridge: "player", "car" (the car the player sits in, else the one driven last), an address.
bool ActorOf(const json &v, void **out, std::string *err) {
    if (v.is_string()) return ParseActor(v.get<std::string>(), out, err);
    if (v.is_number_unsigned() || v.is_number_integer()) return ParseActor(Hex(static_cast<uintptr_t>(v.get<uint64_t>())), out, err);
    *err = "an actor: \"player\", \"car\" or an address";
    return false;
}

json StateOf(Script *s) {
    const char *names[] = {"running", "done", "failed", "stopped"};
    json j = {{"id", s->id}, {"owner", s->mod ? ModIdOf(s->mod) : "bridge"}, {"state", names[s->state]}, {"ticks", s->ticks},
              {"ms", (s->state == MML_SCRIPT_RUNNING ? GetTickCount() : s->ended) - s->started}};
    if (!s->error.empty()) j["error"] = s->error;
    if (s->line) j["line"] = s->line;
    if (s->state == MML_SCRIPT_RUNNING && s->prog) {
        unsigned pc = R32(s->prog + kPc);
        j["at_line"] = pc < s->lines.size() ? s->lines[pc] : 0;
        j.update(Registers(s->prog));
    } else if (s->result.is_object()) {
        j.update(s->result);
    }
    return j;
}
} // namespace

bool ScriptMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "script.run" && method != "script.state" && method != "script.stop" && method != "script.list") return false;
    *ok = false;
    json p;
    try { p = json::parse(paramsJson.empty() || paramsJson == "null" ? "{}" : paramsJson); } catch (...) {}
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    try {
        if (method == "script.run") {
            std::string code = p.value("code", "");
            std::vector<void *> acts;
            std::vector<float> flts;
            if (p.contains("act") && p["act"].is_object())
                for (auto &kv : p["act"].items()) {
                    int i = std::atoi(kv.key().c_str());
                    if (i < 0 || i >= 4096) { *reply = "act: indexes 0..4095"; return true; }
                    void *a = nullptr;
                    std::string err;
                    if (!ActorOf(kv.value(), &a, &err)) { *reply = "act[" + kv.key() + "]: " + err; return true; }
                    if (acts.size() <= static_cast<size_t>(i)) acts.resize(static_cast<size_t>(i) + 1);
                    acts[static_cast<size_t>(i)] = a;
                }
            if (p.contains("flt") && p["flt"].is_object())
                for (auto &kv : p["flt"].items()) {
                    int i = std::atoi(kv.key().c_str());
                    if (i < 0 || i >= 4096 || !kv.value().is_number()) { *reply = "flt: {index 0..4095: a number}"; return true; }
                    if (flts.size() <= static_cast<size_t>(i)) flts.resize(static_cast<size_t>(i) + 1);
                    flts[static_cast<size_t>(i)] = kv.value().get<float>();
                }
            std::string err;
            void *owner = nullptr;
            if (p.contains("owner") && !p["owner"].is_null() && !ActorOf(p["owner"], &owner, &err)) { *reply = "owner: " + err; return true; }
            int id = ScriptRun(nullptr, code.c_str(), owner, acts.data(), static_cast<int>(acts.size()), flts.data(), static_cast<int>(flts.size()),
                               p.value("timeout_ms", 30000u), nullptr, nullptr, &err);
            if (!id) { *reply = err; return true; }
            *reply = dump({{"id", id}, {"state", "running"}, {"instructions", Instructions(Find(id)->prog)},
                           {"note", "it runs from the next mission tick: script.state {id} tells how it goes and its registers"}});
        } else if (method == "script.state") {
            Script *s = Find(p.value("id", 0));
            if (!s) { *reply = "id: a program's (script.list lists them; the last 32 finished ones are kept)"; return true; }
            *reply = dump(StateOf(s));
        } else if (method == "script.stop") {
            bool all = p.contains("id") && p["id"].is_string() && p["id"].get<std::string>() == "all";
            int want = p.contains("id") && p["id"].is_number_integer() ? p["id"].get<int>() : 0, n = 0;
            if (!all && !want) { *reply = "id: a program's, or \"all\""; return true; }
            for (int id : RunningIds())
                if (Script *s = Find(id); s && (all || id == want)) {
                    End(s, MML_SCRIPT_STOPPED, "stopped from the bridge", true);
                    n++;
                }
            *reply = dump({{"stopped", n}});
        } else {
            json list = json::array();
            for (auto &s : g_scripts) list.push_back({{"id", s->id}, {"owner", s->mod ? ModIdOf(s->mod) : "bridge"},
                                                      {"state", StateOf(s.get())["state"]}});
            *reply = dump({{"known", Known()}, {"scripts", list}});
        }
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host

#ifdef MML_ENGINE_PORT
int __cdecl mml_engine_bind_scripts(const MmlEngineScripts *s) {
    return !host::MainThread() && host::EngineScriptsBind(s);
}
int __cdecl mml_engine_debug_name(const char *line, int *length) { return host::EngineDebugName(line, length); }
int __cdecl mml_engine_debug_params(const char *args, void **operand) { return host::EngineDebugParams(args, operand); }
void __cdecl mml_engine_debug_execute(void *program) { host::EngineDebugExecute(program); }
#endif
