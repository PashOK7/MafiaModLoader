#pragma once
#include "host.h"
#include <algorithm>
#include <vector>

namespace host {
// A claim belongs to one mod generation and one actor in the current
// mission. The grid can reinsert a volume on another animation tick.
class BodyCollisions {
public:
    struct Access {
        unsigned proxies, count, enabled, flags, cell;
        bool (*known)(void *);
        bool (*alive)(void *);
        void (*apply)(void *, int);
    };
private:
    struct Claim {
        MmlMod *owner;
        void *person;
        unsigned registered;
        uint8_t enabled;
    };
    Access access{};
    std::vector<Claim> claims;

    template<class T> static T &field(void *p, unsigned off) {
        return *reinterpret_cast<T *>(static_cast<char *>(p) + off);
    }
    bool suspend(Claim &c) const {
        __try {
            auto *h = c.person;
            const auto count = field<unsigned>(h, access.count);
            auto *const *items = field<void **>(h, access.proxies);
            if (count > 64 || (count && !items)) return false;
            c.enabled = field<uint8_t>(h, access.enabled);
            for (unsigned i = 0; i < count; ++i) {
                auto *v = items[i];
                if (v && field<void *>(v, access.cell)) c.registered |= field<unsigned>(v, access.flags) & 3u;
            }
            if (c.registered) access.apply(h, -1);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    void restore(Claim &claim) const {
        const auto c = claim;
        // The native refresh below must see this actor as released.
        claim.person = nullptr;
        __try {
            if (!access.known(c.person)) return;
            // Both filtered modes require a living actor. Mode zero
            // restores only the originally registered upper set on a
            // corpse. Revival requires the original upper/lower mask.
            if (!access.alive(c.person)) {
                if (c.registered & 2) {
                    access.apply(c.person, 0);
                    // The death animation may have carried the body away
                    // from the saved cell. Refresh just its upper sphere.
                    field<uint8_t>(c.person, access.enabled) = 0;
                    access.apply(c.person, -2);
                }
            } else {
                if (c.registered & 2) access.apply(c.person, 1);
                if (c.registered & 1) access.apply(c.person, 2);
            }
            field<uint8_t>(c.person, access.enabled) = c.enabled;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
public:
    explicit BodyCollisions(Access a) : access{a} {}
    BodyCollisions() = default;
    bool bound() const { return access.apply != nullptr; }
    bool blocks(void *human) const {
        for (const auto &c : claims)
            if (c.person == human) return !access.alive(human);
        return false;
    }
    int set(MmlMod *owner, void *human, bool suppress) {
        if (!bound() || !owner || !human || GetCurrentThreadId() != MainThread() || !access.known(human)) return 0;
        auto found = std::find_if(claims.begin(), claims.end(), [=](const Claim &c) { return c.person == human; });
        if (found != claims.end() && found->owner != owner) return 0;
        if (!suppress || access.alive(human)) {
            if (found != claims.end()) {
                restore(*found);
                claims.erase(found);
            }
            return !suppress;
        }
        Claim c{owner, human, 0, 0};
        if (found == claims.end()) {
            // Reserve ownership before removing anything from the grid.
            claims.push_back(c);
            if (!suspend(claims.back())) {
                claims.pop_back();
                return 0;
            }
        } else {
            if (!suspend(c)) return 0;
            if (c.registered) {
                found->registered |= c.registered;
                found->enabled = c.enabled;
            }
        }
        return 1;
    }
    void actorGone(void *a) { std::erase_if(claims, [a](const Claim &c) { return c.person == a; }); }
    void missionGone() { claims.clear(); }
    void modGone(MmlMod *m) {
        std::erase_if(claims, [&](Claim &c) {
            if (c.owner != m) return false;
            restore(c);
            return true;
        });
    }
};
} // namespace host
