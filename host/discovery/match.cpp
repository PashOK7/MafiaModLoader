#include "match.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <stdexcept>

namespace discovery {
Rva Result::get(std::string_view name, Role role) const {
    auto i = resolved.find(name);
    if (i == resolved.end() || i->second.role != role)
        throw std::runtime_error(std::string("unresolved binding ") + std::string(name));
    return i->second.address;
}

namespace {
uint32_t word(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

uint32_t tag(const uint8_t *p) {
    // Match gen_discovery.py. This only selects candidates.
    return ((word(p) * 0x9e3779b1u) ^ word(p + 4)) * 0x85ebca77u;
}

bool switchTable(const Image &p, const Edge &e, Rva at, Rva origin) {
    std::string_view s(e.symbol);
    auto sep = s.find(':');
    if (sep == s.npos) return false;
    unsigned count = 0;
    auto parsed = std::from_chars(s.data(), s.data() + sep, count);
    if (parsed.ec != std::errc{} || parsed.ptr != s.data() + sep || !count || count > 4096) return false;
    size_t size = count * (e.kind == Cases ? 4u : 1u);
    if (!p.code(at, size)) return false;
    auto data = p.bytes(at, size);
    Bytes targets;
    if (e.kind == Cases) {
        targets.resize(size);
        for (size_t j = 0; j < size; j += 4) {
            Rva target = word(data.data() + j);
            if (!p.code(target)) return false;
            Rva delta = target - origin;
            memcpy(targets.data() + j, &delta, 4);
        }
        data = targets;
    }
    return hex(digest(data)) == s.substr(sep + 1);
}

bool accepts(const Image &image, const Edge &e, Rva value, Rva origin) {
    switch (e.kind) {
    case Local: return value >= 128 && value <= 248 && !(value & 7);
    case Text: return image.code(value);
    case Cases:
    case Remap: return switchTable(image, e, value, origin);
    case ReadOnly:
    case Write: {
        auto *s = image.section(value);
        return s && !s->code && s->writable == (e.kind == Write);
    }
    case Origin: return value == 0;
    case Slot:
    case Jump: {
        auto *i = e.kind == Slot ? image.slot(value) : image.thunk(value);
        return i && e.symbol && i->name == e.symbol;
    }
    }
    return false;
}

struct Hit {
    Rva start = 0, target = 0;
    unsigned matches = 0, attempts = 0;
    int local = 0;
    const char *why = "no matching instructions";
};

Rva destination(const Image &p, Rva start, const Edge &e) {
    Rva pos = start + e.pos;
    if (e.kind == Local) return p.mapped[pos];
    const auto value = word(p.mapped.data() + pos);
    if (e.absolute) {
        if (p.amd64 || value < p.base || value - p.base >= p.mapped.size()) return UINT32_MAX;
        return static_cast<Rva>(value - p.base);
    }
    if (e.kind == Cases || e.kind == Remap) return value;
    int32_t d;
    memcpy(&d, &value, sizeof d);
    int64_t result = static_cast<int64_t>(pos) + 4 + e.tail + d;
    if (result < 0 || result >= static_cast<int64_t>(p.mapped.size())) return UINT32_MAX;
    return static_cast<Rva>(result);
}

void consider(const Image &p, const Probe &r, std::span<const Edge> edges, Rva at, Hit &hit) {
    if (hit.matches > 1 || !p.code(at, r.size)) return;
    if (++hit.attempts > 4096) {
        hit.matches = 2;
        return;
    }
    if (!(r.flags & ImportJump)) {
        uint8_t scratch[2048];
        if (r.size > sizeof scratch) throw std::runtime_error("invalid discovery span");
        memcpy(scratch, p.mapped.data() + at, r.size);
        for (auto &e : edges) {
            const int width = e.kind == Local ? 1 : 4;
            if (e.pos + width > r.size) throw std::runtime_error("invalid discovery operand");
            memset(scratch + e.pos, 0, width);
        }
        if (hex(digest({scratch, r.size})) != r.hash) return;
    }
    int local = 0;
    Rva target = at + r.result;
    for (size_t j = 0; j != edges.size(); ++j) {
        const auto &e = edges[j];
        const auto value = destination(p, at, e);
        if (!accepts(p, e, value, at + e.pos)) {
            hit.why = "reference target differs";
            return;
        }
        if (e.kind == Local) {
            int offset = static_cast<int>(value) - 256;
            if (local && local != offset) {
                hit.why = "stack references disagree";
                return;
            }
            local = offset;
        }
        if ((r.flags & Capture) && r.result == j) {
            int64_t adjusted = int64_t(value) + r.adjust;
            if (adjusted <= 0 || adjusted >= static_cast<int64_t>(p.mapped.size()) ||
                p.section(static_cast<Rva>(adjusted)) != p.section(value)) {
                hit.why = "invalid data reference";
                return;
            }
            target = static_cast<Rva>(adjusted);
        }
    }
    if (r.flags & (Entry | Inside)) {
        const auto *f = p.function(target);
        if (!f || ((r.flags & Entry) != 0) != (f->begin == target)) {
            hit.why = "inconsistent unwind range";
            return;
        }
    }
    ++hit.matches;
    hit.start = at;
    hit.target = target;
    hit.local = local;
}

// One pass over executable bytes for all probes in the module. A duplicate
// remains ambiguous even if one occurrence is at a familiar address.
void scan(const Image &image, Role role, Catalogue cat, std::vector<Hit> &hits) {
    constexpr uint16_t none = UINT16_MAX;
    std::vector<uint16_t> heads(65536, none), next(cat.probes.size(), none), thunks;
    bool any = false;
    for (size_t j = 0; j < cat.probes.size(); ++j) {
        auto &r = cat.probes[j];
        if (r.role != role) continue;
        any = true;
        if (r.flags & ImportJump) thunks.push_back(static_cast<uint16_t>(j));
        else {
            auto &head = heads[r.key >> 16];
            next[j] = head;
            head = static_cast<uint16_t>(j);
        }
    }
    if (!any) return;
    auto test = [&](size_t j, Rva at) {
        const auto &r = cat.probes[j];
        consider(image, r, cat.edges.subspan(r.first, r.count), at, hits[j]);
    };
    for (auto &section : image.sections) {
        if (!section.code || section.writable) continue;
        const auto *bytes = image.mapped.data();
        for (auto i = section.start; i + 6 <= section.rawEnd; ++i) {
            if (bytes[i] == 0xff && bytes[i + 1] == 0x25) {
                for (auto j : thunks) test(j, i);
            }
            if (i + 8 > section.rawEnd) continue;
            uint32_t key = tag(bytes + i);
            for (auto j = heads[key >> 16]; j != none; j = next[j]) {
                const auto &r = cat.probes[j];
                if (r.key == key && i >= section.start + r.seed) test(j, i - r.seed);
            }
        }
    }
}
} // namespace

Result resolve(const Modules &modules, Catalogue catalogue) {
    const auto probes = catalogue.probes;
    require(probes.size() < UINT16_MAX, "too many instruction probes");
    std::vector<Hit> hits(probes.size());
    for (size_t i = 0; i != Roles; ++i)
        scan(modules[i], static_cast<Role>(i), catalogue, hits);
    Result result;
    std::vector<Rva> byId(probes.size() + 1);
    std::vector<const char *> invalid(probes.size() + 1);
    std::map<std::pair<Role, Rva>, uint16_t> owners;
    for (size_t j = 0; j < probes.size(); ++j) {
        const auto &r = probes[j];
        const auto &h = hits[j];
        if (h.matches != 1) {
            invalid.at(r.id) = h.matches ? "ambiguous instructions" : h.why;
            continue;
        }
        Rva &known = byId.at(r.id);
        if (known && known != h.target) invalid[r.id] = "independent references disagree";
        known = h.target;
        auto [i, inserted] = owners.emplace(std::pair{r.role, h.target}, r.id);
        if (!inserted && i->second != r.id)
            invalid[r.id] = invalid[i->second] = "distinct sites have merged";
    }
    for (size_t j = 0; j < probes.size(); ++j) {
        const auto &r = probes[j];
        if (invalid[r.id]) continue;
        for (const auto &edge : catalogue.edges.subspan(r.first, r.count)) {
            if (!edge.link || edge.link == r.id || !byId.at(edge.link)) continue;
            if (destination(modules[r.role], hits[j].start, edge) != byId[edge.link])
                invalid[r.id] = "cross-reference disagrees with resolved target";
            else ++result.links;
        }
    }
    for (size_t j = 0; j < probes.size(); ++j) {
        auto &r = probes[j];
        if (invalid[r.id]) {
            result.rejected.emplace(r.name, invalid[r.id]);
            if (!(r.flags & Optional)) result.complete = false;
        } else {
            auto &binding = result.resolved[r.name];
            binding.role = r.role;
            binding.address = byId[r.id];
            binding.local = hits[j].local;
            ++binding.witnesses;
        }
    }
    return result;
}
} // namespace discovery
