// Shared by the retail hooks and both engine adapters. The caller defines
// ReadState, StateItems, HumansList, StateMoney and Ev in namespace host.
namespace {
constexpr int kKinds = MML_SLOT_COUNT;

struct Inv { int n; int id[kKinds], count[kKinds], rounds[kKinds]; };
struct Seen {
    void *human; bool alive; void *vehicle; void *lastHitBy; DWORD lastHitAt;
    bool air; float top, speed;   // in the air: the fall's highest point, its fastest speed
    bool inv; Inv items;          // inv: the items were read once
};
std::vector<Seen> g_seen;
int g_money = INT_MIN;
// A frame's events, sent once the people are looked at (a mod's handler may touch g_seen: a hit, a person made).
struct Pending { MmlEvent ev; MmlFall fall; MmlItemChange item; };
std::vector<Pending> g_pending;

// A person's items by id: how many and their rounds.
Inv ReadItems(void *h) {
    Inv v{};
    MmlItem items[MML_SLOT_COUNT];
    int n = std::min(StateItems(h, items, MML_SLOT_COUNT), static_cast<int>(MML_SLOT_COUNT));
    for (int i = 0; i < n; i++) {
        int k = 0;
        while (k < v.n && v.id[k] != items[i].id) k++;
        if (k == v.n) { v.id[k] = items[i].id; v.count[k] = 0; v.rounds[k] = 0; v.n++; }
        v.count[k]++;
        v.rounds[k] += items[i].loaded + items[i].reserve;
    }
    return v;
}
int Find(const Inv &v, int id) {
    for (int k = 0; k < v.n; k++) if (v.id[k] == id) return k;
    return -1;
}
void Queue(MmlEventType type, void *actor, void *other) {
    Pending p{};
    p.ev = Ev(type);
    p.ev.actor = actor;
    p.ev.other = other;
    g_pending.push_back(p);
}
void TellItem(void *h, int id, int count, int rounds) {
    Queue(count < 0 ? MML_EVENT_ITEM_LOST : MML_EVENT_ITEM_GAINED, h, nullptr);
    g_pending.back().item = MmlItemChange{id, count, rounds};
}
// What changed from `was` to `now`: items gained or lost, rounds gained for an item he had.
void TellItems(void *h, const Inv &was, const Inv &now) {
    for (int k = 0; k < now.n; k++) {
        int j = Find(was, now.id[k]);
        int dc = now.count[k] - (j < 0 ? 0 : was.count[j]), dr = now.rounds[k] - (j < 0 ? 0 : was.rounds[j]);
        if (dc != 0) TellItem(h, now.id[k], dc, dr);
        else if (dr > 0) TellItem(h, now.id[k], 0, dr);
    }
    for (int j = 0; j < was.n; j++)
        if (Find(now, was.id[j]) < 0) TellItem(h, was.id[j], -was.count[j], -was.rounds[j]);
}
bool SameItems(const Inv &a, const Inv &b) {
    if (a.n != b.n) return false;
    for (int k = 0; k < a.n; k++) {
        int j = Find(b, a.id[k]);
        if (j < 0 || b.count[j] != a.count[k] || b.rounds[j] != a.rounds[k]) return false;
    }
    return true;
}
} // namespace

// (game_hooks.cpp HUMAN_HIT) who hit whom: the killer of a death that follows.
void HappenHit(void *human, void *attacker) {
    if (!attacker) return;
    for (Seen &s : g_seen) if (s.human == human) { s.lastHitBy = attacker; s.lastHitAt = GetTickCount(); return; }
    Seen s{};
    s.human = human; s.alive = true; s.lastHitBy = attacker; s.lastHitAt = GetTickCount();
    g_seen.push_back(s);
}

// (game_hooks.cpp) every frame of a mission: deaths, vehicles, landings, items, the money.
void HappenFrame() {
    void *list[1024];
    int n = std::min(HumansList(list, 1024), 1024);
    // the people gone since: their records go
    g_seen.erase(std::remove_if(g_seen.begin(), g_seen.end(), [&](const Seen &s) { return std::find(list, list + n, s.human) == list + n; }),
                 g_seen.end());
    for (int i = 0; i < n; i++) {
        void *h = list[i];
        State st = ReadState(h);
        if (!st.ok) continue;
        auto it = std::find_if(g_seen.begin(), g_seen.end(), [&](const Seen &s) { return s.human == h; });
        if (it == g_seen.end()) {
            Seen s{};
            s.human = h; s.alive = st.alive; s.vehicle = st.vehicle;
            s.inv = true; s.items = ReadItems(h);
            g_seen.push_back(s);
            continue;
        }
        Seen &s = *it;
        if (s.alive && !st.alive) {
            Queue(MML_EVENT_HUMAN_DIED, h, s.lastHitBy && GetTickCount() - s.lastHitAt < 3000 ? s.lastHitBy : nullptr);
            s.alive = false;
        } else if (!s.alive && st.alive) {
            s.alive = true;   // (brought back: a mission's restart)
        }
        if (st.vehicle != s.vehicle) {
            void *was = s.vehicle;
            s.vehicle = st.vehicle;
            s.air = false;
            if (was) Queue(MML_EVENT_VEHICLE_LEFT, h, was);
            if (st.vehicle) Queue(MML_EVENT_VEHICLE_ENTERED, h, st.vehicle);
        }
        // the air: a landing when the state leaves it (on foot only: a seated person's state is the car's business)
        if (!st.vehicle && st.state == MML_HUMAN_STATE_AIR) {
            if (!s.air) { s.air = true; s.top = st.y; s.speed = 0; }
            s.top = std::max(s.top, st.y);
            s.speed = std::max(s.speed, st.fall);
        } else if (s.air) {
            s.air = false;
            Queue(MML_EVENT_HUMAN_FELL, h, nullptr);
            g_pending.back().fall = MmlFall{std::max(s.speed, st.fall), std::max(0.0f, s.top - st.y)};
        }
        Inv now = ReadItems(h);
        if (!s.inv) { s.inv = true; s.items = now; }
        else if (!SameItems(s.items, now)) {
            Inv was = s.items;
            s.items = now;
            TellItems(h, was, now);
        }
    }
    int m = StateMoney();
    if (m != INT_MIN && g_money != INT_MIN && m != g_money) {
        Queue(MML_EVENT_MONEY_CHANGED, nullptr, nullptr);
        g_pending.back().ev.value = m;
        g_pending.back().ev.change = m - g_money;
    }
    g_money = m;
    // sent now, each with its own payload (the list is taken first: a handler's call may come back here)
    std::vector<Pending> sent;
    sent.swap(g_pending);
    for (Pending &p : sent) {
        if (p.ev.type == MML_EVENT_HUMAN_FELL) p.ev.fall = &p.fall;
        if (p.ev.type == MML_EVENT_ITEM_GAINED || p.ev.type == MML_EVENT_ITEM_LOST) p.ev.item = &p.item;
        Dispatch(p.ev);
    }
}

void HappenMissionClosed() { g_seen.clear(); g_pending.clear(); g_money = INT_MIN; }
void HappenGameLoaded() { g_seen.clear(); g_pending.clear(); g_money = INT_MIN; }
