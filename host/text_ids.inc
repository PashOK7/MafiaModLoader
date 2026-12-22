// The menu controls and HUD retain pointers into this table.
std::set<std::string> g_strings;        // texts the game's controls point at: never freed
const char *Intern(const std::string &s) { return g_strings.insert(s).first->c_str(); }
constexpr uint32_t kTextBase = 0x4D4D0000;
std::vector<const char *> g_ourTexts;   // id - kTextBase - 1
bool g_textsOk;
// The game's own ids answered by the loader (items.cpp: a mod's item's name at 3300 + its id...), interned strings.
std::map<uint32_t, const char *> g_setTexts;
const char *OurText(uint32_t id) {
    uint32_t i = id - kTextBase - 1;
    if (id > kTextBase && i < g_ourTexts.size()) return g_ourTexts[i];
    if (!g_setTexts.empty()) {
        auto it = g_setTexts.find(id);
        if (it != g_setTexts.end()) return it->second;
    }
    return nullptr;
}
// Consecutive ids for these strings (0: the texts are not hooked); the same strings again: the same ids (a page
// opened again takes no new ones).
std::map<std::vector<std::string>, uint32_t> g_textBlocks;
uint32_t TextIds(const std::vector<std::string> &strings) {
    if (!g_textsOk || strings.empty()) return 0;
    const auto &key = strings;
    auto it = g_textBlocks.find(key);
    if (it != g_textBlocks.end()) return it->second;
    uint32_t first = kTextBase + 1 + static_cast<uint32_t>(g_ourTexts.size());
    for (const std::string &s : strings) g_ourTexts.push_back(Intern(s));
    return g_textBlocks[key] = first;
}
