// Ordered filters are shared by all hosts. Call ModCall with the same fault
// and floating-point state handling used by the rest of the SDK.
namespace {
struct Filter { MmlMod *mod; MmlHitFilterFn fn; void *user; };
std::vector<Filter> g_filters;
// the bridge's own filter (hits.take): an agent's test takes the hits of one person (null: everyone) for a time
struct Take { void *who; DWORD until; unsigned taken; };
std::vector<Take> g_takes;
int g_inFilter;              // a filter's own code runs (its human_hit passes the filters by)
unsigned g_seen, g_taken, g_faults, g_called;
struct FilterCall { const Filter *f; void *person; int ped; MmlHumanHit *hit; int r; };
void CallFilter(void *p) {
    auto *c = static_cast<FilterCall *>(p);
    c->r = c->f->fn(c->person, c->ped, c->hit, c->f->user);
}
} // namespace
// the bridge's filter: after the mods', a hit on whom an agent's hits.take asks for is taken
bool BridgeTakes(void *person) {
    DWORD now = GetTickCount();
    g_takes.erase(std::remove_if(g_takes.begin(), g_takes.end(), [&](const Take &t) { return static_cast<int>(t.until - now) <= 0; }),
                  g_takes.end());
    for (Take &t : g_takes)
        if (!t.who || t.who == person) { t.taken++; return true; }
    return false;
}

bool HitsFilter(void *person, int ped, MmlHumanHit *hit, MmlMod *skip) {
    if ((g_filters.empty() && g_takes.empty()) || g_inFilter) return false;
    g_seen++;
    std::vector<Filter> filters = g_filters;   // (a filter may set or remove filters)
    g_inFilter++;
    bool taken = false;
    for (const Filter &f : filters) {
        if (f.mod == skip || !ModAlive(f.mod)) continue;
        FilterCall c{&f, person, ped, hit, MML_HIT_GAME};
        if (!ModCall(f.mod, CallFilter, &c, "its hit filter")) { g_faults++; continue; }
        if (c.r == MML_HIT_TAKEN) { taken = true; break; }
    }
    g_inFilter--;
    if (!taken && !g_takes.empty()) taken = BridgeTakes(person);
    if (taken) { g_taken++; hit->taken = 1; }
    return taken;
}

int HitFilterSet(MmlMod *mod, MmlHitFilterFn fn, void *user) {
    g_filters.erase(std::remove_if(g_filters.begin(), g_filters.end(), [&](const Filter &f) { return f.mod == mod; }), g_filters.end());
    if (fn) g_filters.push_back({mod, fn, user});
    return 1;
}
