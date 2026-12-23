#include "hf1_resolve.h"
#include "hf1_profile.h"
#include "discovery/report.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <set>

namespace hf1 {
namespace {
using namespace discovery;
using Json = nlohmann::json;
struct Resume { const char *entry, *next; };
#include "discovery/hf1.inc"

Rva number(const Json &v) {
    auto &s = v.get_ref<const std::string &>();
    Rva value{};
    require(s.starts_with("0x"), "malformed reference address");
    auto end = std::from_chars(s.data() + 2, s.data() + s.size(), value, 16);
    require(end.ec == std::errc{} && end.ptr == s.data() + s.size(), "malformed reference value");
    return value;
}

std::string address(Rva value) {
    char text[16] = "0x";
    auto out = std::to_chars(text + 2, text + sizeof text, value, 16);
    return {text, out.ptr};
}

Json &field(Json &root, std::string_view path) {
    auto *node = &root;
    for (;;) {
        auto sep = path.find('.');
        auto name = std::string(path.substr(0, sep));
        node = node->is_array() ? &node->at(std::stoul(name)) : &node->at(name);
        if (sep == path.npos) return *node;
        path.remove_prefix(sep + 1);
    }
}

Rva rel(const Image &p, Rva pos) {
    int32_t value{};
    memcpy(&value, p.mapped.data() + pos, sizeof value);
    return pos + 4 + value;
}

Rva pointer(const Image &p, Rva pos) {
    uint64_t value{};
    memcpy(&value, p.mapped.data() + pos, sizeof value);
    return value >= p.base && value - p.base < p.mapped.size() ? static_cast<Rva>(value - p.base) : 0;
}

struct Music {
    std::array<Rva, 6> jumps{}, slots{};
    Rva open = 0, callbacks = 0, fill = 0, worker = 0, close = 0, destroy = 0;
};

// Derive the IShow routines independently of their implementation. One
// open method calls both decoder entry points, calls the refill directly
// and passes the other reader to the thread API. Close and destroy have
// different owners. The IShow vtable distinguishes them.
Music findMusic(const Image &p, const std::string &library) {
    Music out;
    for (auto &section : p.sections) {
        if (!section.code || section.writable) continue;
        for (auto i = section.start; i + 6 <= section.rawEnd; ++i) {
            if (p.mapped[i] != 0xff) continue;
            const auto *thunk = p.thunk(i);
            if (!thunk || lower(thunk->module) != lower(library)) continue;
            for (size_t j = 0; j < out.jumps.size(); ++j) {
                if (thunk->name != vorbis[j]) continue;
                require(!out.jumps[j], "ambiguous Vorbis thunk");
                out.jumps[j] = i;
                out.slots[j] = thunk->slot;
            }
        }
    }
    require(std::find(out.jumps.begin(), out.jumps.end(), 0u) == out.jumps.end(), "missing Vorbis thunk");
    std::array<std::set<Rva>, 6> callers;
    for (auto &f : p.functions) {
        for (Rva i = f.begin; i + 5 <= f.end; ++i) {
            if (p.mapped[i] != 0xe8) continue;
            const auto dest = rel(p, i + 1);
            for (size_t j = 0; j < out.jumps.size(); ++j) {
                if (dest != out.jumps[j]) continue;
                callers[j].insert(f.begin);
                if (j == 1) {
                    require(!out.callbacks, "ambiguous Vorbis open call");
                    out.callbacks = i;
                }
            }
        }
    }
    require(callers[0].size() == 2 && callers[1].size() == 1 && callers[1] == callers[2] &&
            callers[3].size() == 2 && callers[4].size() == 1 && callers[5].size() == 1,
            "unrecognized Vorbis callers");
    out.open = *callers[1].begin();
    auto *open = p.function(out.open);
    for (Rva i = open->begin; i + 5 <= open->end; ++i) {
        if (p.mapped[i] == 0xe8 && callers[3].contains(rel(p, i + 1))) {
            require(!out.fill, "ambiguous Vorbis refill");
            out.fill = rel(p, i + 1);
        }
        if (i + 7 <= open->end && p.mapped[i] == 0x4c && p.mapped[i + 1] == 0x8d &&
                p.mapped[i + 2] == 0x05 && callers[3].contains(rel(p, i + 3))) {
            require(!out.worker, "ambiguous Vorbis worker");
            out.worker = rel(p, i + 3);
        }
    }
    require(out.fill && out.worker && out.fill != out.worker, "unverified Vorbis readers");
    for (auto &s : p.sections) {
        if (s.code || s.writable) continue;
        for (Rva i = s.start; i + 20 * 8 <= s.rawEnd; i += 8) {
            if (pointer(p, i + 3 * 8) != out.open || !callers[0].contains(pointer(p, i + 4 * 8)) ||
                !callers[4].contains(pointer(p, i + 12 * 8)) || !callers[5].contains(pointer(p, i + 13 * 8))) continue;
            require(!out.close, "ambiguous IShow table");
            for (Rva slot = 0; slot < 20; ++slot)
                require(p.code(pointer(p, i + slot * 8)), "invalid IShow method");
            out.close = pointer(p, i + 4 * 8);
            for (auto other : callers[0]) if (other != out.close) out.destroy = other;
            auto *release = p.function(pointer(p, i + 8));
            require(release && release->begin == pointer(p, i + 8), "missing IShow release");
            bool linked = false;
            for (Rva k = release->begin; k + 5 <= release->end; ++k)
                if (p.mapped[k] == 0xe8 && rel(p, k + 1) == out.destroy) linked = true;
            require(linked, "unverified IShow destructor");
        }
    }
    require(out.close && out.destroy, "unverified IShow table");
    return out;
}

// A forwarded decoder is sufficient only when the original engine also
// owns a cooperative stop. Match the event -> join -> release sequence on
// both exit paths, including the same event handle in the reader.
void nativeShutdown(const Image &p, const Music &m) {
    auto calls = [&](Rva entry, auto visit) {
        const auto *f = p.function(entry);
        require(f && f->begin == entry, "missing IShow routine");
        for (auto at = entry; at + 6 <= f->end; ++at) {
            if (p.mapped[at] != 0xff || p.mapped[at + 1] != 0x15) continue;
            const auto *fn = p.slot(rel(p, at + 2));
            if (!fn) continue;
            require(fn->name != "TerminateThread", "unsafe native IShow shutdown");
            visit(at, fn->name, lower(fn->module));
        }
    };
    bool created = false, started = false;
    calls(m.open, [&](Rva, const std::string &name, const std::string &module) {
        if (module != "kernel32.dll") return;
        if (name == "CreateEventA" || name == "CreateEventW") created = true;
        if (name == "CreateThread") started = created;
    });
    require(started, "missing IShow event or worker");
    int32_t eventField = 0;
    calls(m.worker, [&](Rva at, const std::string &name, const std::string &module) {
        if (module != "user32.dll" || name != "MsgWaitForMultipleObjects") return;
        require(!eventField && at >= m.worker + 12 && p.mapped[at - 12] == 0x48 &&
                p.mapped[at - 11] == 0x8d && p.mapped[at - 10] == 0x93,
                "unverified IShow event wait");
        memcpy(&eventField, p.mapped.data() + at - 9, 4);
    });
    require(eventField > 0 && !(eventField % 8), "missing IShow event wait");
    for (auto entry : {m.close, m.destroy}) {
        unsigned step = 0;
        int32_t threadField = 0;
        calls(entry, [&](Rva at, const std::string &name, const std::string &module) {
            if (module != "kernel32.dll") return;
            if (name != "SetEvent" && name != "WaitForSingleObject" && name != "CloseHandle") return;
            const auto expected = step == 0 ? "SetEvent" : step == 1 ? "WaitForSingleObject" : "CloseHandle";
            require(step < 4 && name == expected, "unverified IShow close sequence");
            if (step < 3) {
                // The two argument loads can be scheduled in either order.
                require(at >= entry + (step == 1 ? 12u : 7u), "missing IShow call arguments");
                unsigned back = step == 1 && p.mapped[at - 12] != 0xba ? 12 : 7;
                require(at >= entry + back && p.mapped[at - back] == 0x48 &&
                        p.mapped[at - back + 1] == 0x8b && p.mapped[at - back + 2] == 0x8b,
                        "unverified IShow handle");
                int32_t field;
                memcpy(&field, p.mapped.data() + at - back + 3, 4);
                if (step == 1) {
                    threadField = field;
                    int32_t timeout;
                    auto arg = at - (back == 7 ? 12 : 5);
                    memcpy(&timeout, p.mapped.data() + arg + 1, 4);
                    require(p.mapped[arg] == 0xba && timeout == -1 && field > 0 &&
                            !(field % 8) && field != eventField, "unverified IShow join");
                } else require(field == (step ? threadField : eventField), "IShow handles disagree");
            }
            ++step;
        });
        require(step == 4, "incomplete IShow close");
    }
}

void include(Plan &plan, const std::string &key, const Image &image) {
    auto &images = plan.identity["images"];
    if (!images.is_null()) for (auto &[k, v] : images.items())
        require(lower(k) != lower(image.file), "overlapping local dependencies");
    plan.identity["modules"][key] = image.file;
    images[image.file] = image.fingerprint;
}

bool emptyDecoder(const Image &image) {
    const auto at = image.exports.at("ov_open_callbacks");
    for (auto *name : vorbis) if (image.exports.at(name) != at) return false;
    return image.code(at, 3) && image.mapped[at] == 0xc2 && !image.mapped[at+1] && !image.mapped[at+2];
}

void music(Plan &plan, Result &r, const Modules &modules, const Read &read) {
    const auto &p = modules[Scene];
    auto name = p.provider({"ov_open_callbacks", "ov_info", "ov_clear", "ov_read", "ov_time_seek", "ov_time_tell"});
    auto decoder = Image::parse(name, read(name));
    require(decoder.dll && decoder.amd64, "invalid Vorbis module");
    include(plan, "audio", decoder);
    for (auto file : {"libogg64.dll", "libvorbis64.dll", "libvorbisfile64.dll"}) {
        auto codec = Image::parse(file, read(file));
        require(codec.fingerprint == plan.profile.at("images").at(file).get<std::string>(), "unverified Vorbis binaries");
        plan.identity["images"][file] = codec.fingerprint;
    }
    const auto found = findMusic(p, name);
    auto &spec = plan.profile.at("ogg");
    if (emptyDecoder(decoder)) {
        // Only this ABI needs our stream-state and worker replacement. It
        // requires both the instruction checks and independent call graph.
        require(found.callbacks == r.get("ogg.initial", Scene) + 7 && found.fill == r.get("ogg.fill", Scene) &&
                found.worker == r.get("ogg.worker", Scene) && found.close == r.get("ogg.close", Scene) &&
                found.destroy == r.get("ogg.destroy", Scene), "inconsistent Hf1 decoder layout");
        spec["imports"] = address(found.jumps[0]);
        for (size_t j = 0; j < found.slots.size(); ++j) {
            require(found.jumps[j] == found.jumps[0] + j * 6, "non-contiguous Vorbis thunk table");
            spec["slots"][j] = address(found.slots[j]);
        }
        plan.identity["music"] = "decoder-bridge";
    } else {
        for (auto *symbol : vorbis)
            require(decoder.forwarders.at(symbol) == std::string("libvorbisfile64.") + symbol,
                    "unverified Vorbis forwarding");
        nativeShutdown(p, found);
        plan.nativeMusic = true;
        plan.identity["music"] = "native";
        // Never install the Hf1 decoder hooks on a native decoder. Report
        // the actual open call, even when it uses a different argument ABI.
        for (const auto &[key, site] : std::initializer_list<std::pair<std::string, Rva>>{
                {"ogg.initial", found.callbacks}, {"ogg.fill", found.fill}, {"ogg.worker", found.worker},
                {"ogg.close", found.close}, {"ogg.destroy", found.destroy}}) {
            r.resolved[key] = {Scene, site, 1, 0};
            r.rejected.erase(key);
        }
        spec = nullptr;
    }
}

void invariants(Plan &plan, Result &r, const Modules &modules) {
    const auto &a = r.resolved.at("proof.trafficName");
    const auto &b = r.resolved.at("loadLookup.actorFrames.traffic");
    const auto &game = modules[Game];
    require(a.local && a.local == b.local && a.address < b.address &&
            game.function(a.address) == game.function(b.address), "traffic filename producer/consumer disagree");
    plan.trafficLocal = b.local;
    for (auto [entry, next] : hf1Resumes) {
        const auto &begin = r.resolved.at(entry);
        const auto &end = r.resolved.at(next);
        const auto &image = modules[begin.role];
        const auto *owner = image.function(begin.address);
        require(begin.role == end.role && begin.address + 5 <= end.address && owner &&
                owner == image.function(end.address), std::string("invalid continuation for ") + entry);
        require(plan.resumes.emplace(std::pair{begin.role, begin.address}, end.address).second,
                "duplicate continuation for one splice");
    }
    auto &rw = modules[Archive];
    for (auto [method, key] : {std::pair{"dtaRead", "loadLookup.archives.read"},
                               std::pair{"dtaSeek", "loadLookup.archives.seek"}})
        require(rw.exports.at(method) == r.get(key, Archive), "archive reader export mismatch");
    auto *range = rw.function(r.get("loadLookup.archives.openEntry", Archive));
    require(range && range->begin == r.get("loadLookup.archives.openEntry", Archive), "missing archive opener");
    plan.profile["loadLookup"]["archives"]["openEnd"] = address(range->end);
    auto *dta = game.thunk(r.get("segments.read", Game));
    require(dta && dta->name == "dtaRead" && lower(dta->module) == lower(rw.file), "invalid segment reader");
    require(r.get("frames.release", Scene) == r.get("lifetime.frame", Scene), "frame release mismatch");
    for (auto name : {"mission.functions.Open", "mission.functions.Close", "mission.functions.UnInit",
                      "mission.functions.Tick", "mission.functions.ExecuteMenu"}) {
        auto a1 = r.get(name, Game);
        auto *f = game.function(a1);
        require(f && f->begin == a1, "invalid mission entry");
    }
    const auto &scene = modules[Scene];
    constexpr wchar_t env[] = L"MAFIA_RE_D3D8_X64";
    auto *token = reinterpret_cast<const uint8_t *>(env);
    require(std::search(scene.mapped.begin(), scene.mapped.end(), token, token + sizeof env) != scene.mapped.end(),
            "renderer lacks the private D3D8 path");
    plan.identity["save_dir"] = saveFolder(game);
}
} // namespace

Plan inspect(const discovery::Modules &modules, const discovery::Read &read, bool detail) {
    using namespace discovery;
    const auto start = std::chrono::steady_clock::now();
    Plan plan;
    require(modules[Game].amd64, "Hf1 family requires AMD64");
    require(hex(digest({reinterpret_cast<const uint8_t *>(profileJson), sizeof(profileJson) - 1})) == hf1Source,
            "stale Hf1 discovery catalogue");
    plan.profile = Json::parse(profileJson);
    auto r = resolve(modules, {hf1Probes, hf1Edges});
    auto &report = plan.report;
    for (size_t j = 0; j != Roles; ++j) include(plan, names[j], modules[j]);
    if (r.complete) {
        invariants(plan, r, modules);
        const auto &ls = modules[Scene];
        auto bink = ls.provider({"BinkOpen", "BinkClose", "BinkDoFrame", "BinkNextFrame"});
        include(plan, "video", dependency(ls, bink, read));
        music(plan, r, modules, read);
    }
    Locations locations(report, detail);
    size_t moved = 0, checks = 0;
    for (const auto &[name, result] : r.resolved) {
        const auto &p = modules[result.role];
        const auto at = result.address;
        checks += result.witnesses;
        if (r.complete) locations.add(name, result);
        if (!r.complete || name.starts_with("proof.") || (plan.nativeMusic && name.starts_with("ogg."))) continue;
        auto &v = field(plan.profile, name);
        auto &key = v.is_array() ? v.at(0) : v;
        if (number(key) != at) ++moved;
        key = address(at);
        if (v.is_array()) {
            auto n = v.at(1).get_ref<const std::string &>().size() / 2;
            require(p.code(at, n), name + " is not executable");
            // Live adapter checks use this exact installed instruction prefix.
            v.at(1) = hex(p.bytes(at, n));
        }
    }
    if (!r.complete) plan.profile = nullptr;
    else {
        locations.publish();
        // Generator-only anchors. Never expose stale source locations.
        plan.profile.at("saves").erase("levelRead");
        plan.profile.at("saves").erase("levelWrite");
    }
    report["compatible"] = r.complete;
    report["resolved"] = r.resolved.size();
    report["moved"] = moved;
    report["evidence"] = checks;
    report["links"] = r.links;
    report["rejected"] = r.rejected;
    report["traffic_local"] = plan.trafficLocal;
    report["continuations"] = plan.resumes.size();
    report["lookup_us"] = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
    return plan;
}
} // namespace hf1
