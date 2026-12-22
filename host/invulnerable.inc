// The people the game's harm leaves alone (human_invulnerable, human.invulnerable): each person with the holders that
// keep him so (a mod, or the bridge: null). game_hooks.cpp's C_human::Hit asks StateInvulnerable before the game's.
namespace {
struct Invulnerable { void *human; std::vector<MmlMod *> by; };
std::vector<Invulnerable> g_invulnerable;
} // namespace

bool StateInvulnerable(void *human) {
    for (const Invulnerable &i : g_invulnerable) if (i.human == human) return true;
    return false;
}

int StateInvulnerableSet(MmlMod *mod, void *human, int on, std::string *err) {
    if (!IsPerson(human)) { *err = "not a person (the player, type 2, or a character, type 27)"; return -1; }
    auto it = std::find_if(g_invulnerable.begin(), g_invulnerable.end(), [&](const Invulnerable &i) { return i.human == human; });
    if (on == 1) {
        if (it == g_invulnerable.end()) it = g_invulnerable.insert(g_invulnerable.end(), Invulnerable{human, {}});
        if (std::find(it->by.begin(), it->by.end(), mod) == it->by.end()) it->by.push_back(mod);
    } else if (on == 0 && it != g_invulnerable.end()) {
        it->by.erase(std::remove(it->by.begin(), it->by.end(), mod), it->by.end());
        if (it->by.empty()) g_invulnerable.erase(it);
    }
    return StateInvulnerable(human) ? 1 : 0;
}

void StateActorGone(void *actor) {
    g_invulnerable.erase(std::remove_if(g_invulnerable.begin(), g_invulnerable.end(), [&](const Invulnerable &i) { return i.human == actor; }),
                         g_invulnerable.end());
}
void StateMissionClose() { g_invulnerable.clear(); }
void StateModGone(MmlMod *mod) {
    for (Invulnerable &i : g_invulnerable) i.by.erase(std::remove(i.by.begin(), i.by.end(), mod), i.by.end());
    g_invulnerable.erase(std::remove_if(g_invulnerable.begin(), g_invulnerable.end(), [](const Invulnerable &i) { return i.by.empty(); }),
                         g_invulnerable.end());
}
