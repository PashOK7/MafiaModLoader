// Shared by the retail and engine hosts. Item names and matching follow the game's table.
// A bounded name of the game's as UTF-8, read only through its terminator.
std::string Str(uintptr_t at, size_t n) {
    if (!at) return "";
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) {
        if (!MemRead(at + i, &s[i], 1)) return "";
        if (!s[i]) break;
    }
    s.resize(strnlen(s.c_str(), n));
    wchar_t w[128];
    char out[384];
    if (s.empty() || MultiByteToWideChar(GameCodePage(), 0, s.c_str(), -1, w, 128) <= 0) return s;
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, sizeof out, nullptr, nullptr) > 0 ? std::string(out) : s;
}
std::string Lower(std::string s) {
    for (char &c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

struct ItemRec { int id; std::string name, model; uint32_t flags; int magazine, reserve; };
const char *ItemKind(uint32_t f) { return f & 0x80 ? "throwable" : f & 0x20 ? "firearm" : f & 0x04 ? "melee" : "item"; }

// One of a list by its number, its exact name (any case), or a part of its name found in it alone.
template <class T, class Names> int Pick(const std::vector<T> &list, const std::string &want, const char *what, Names names, std::string *err) {
    if (want.empty()) { *err = std::string(what) + ": a name or a number"; return -1; }
    if (std::all_of(want.begin(), want.end(), [](char c) { return isdigit(static_cast<unsigned char>(c)) != 0; })) {
        int id = std::atoi(want.c_str());
        for (const T &t : list) if (t.id == id) return id;
        *err = std::string("no ") + what + " number " + want;
        return -1;
    }
    std::string w = Lower(want);
    std::vector<const T *> part;
    for (const T &t : list)
        for (const std::string &n : names(t)) {
            std::string l = Lower(n);
            if (l == w) return t.id;
            if (l.find(w) != std::string::npos) { part.push_back(&t); break; }
        }
    if (part.size() == 1) return part[0]->id;
    if (part.empty()) { *err = std::string("no ") + what + " named \"" + want + "\""; return -1; }
    *err = std::string("\"") + want + "\" names several " + what + "s:";
    for (size_t i = 0; i < part.size() && i < 12; i++) *err += (i ? ", \"" : " \"") + names(*part[i])[0] + "\"";
    return -1;
}
