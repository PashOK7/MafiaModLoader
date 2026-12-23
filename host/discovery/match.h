// A catalogue describes an ABI family by instruction shapes. No target
// address or image base participates in lookup.
#pragma once
#include "image.h"

namespace discovery {
enum Kind : uint8_t { Text, ReadOnly, Write, Origin, Slot, Jump, Cases, Remap, Local };
enum Flag : uint8_t { Entry = 1, Inside = 2, Capture = 4, ImportJump = 8, Optional = 16 };

// A four-byte address operand or one signed local offset. Tail counts instruction bytes after the operand.
// Link joins references to a named destination with its separate probe.
struct Edge {
    uint16_t pos;
    uint8_t tail;
    Kind kind;
    uint16_t link;
    const char *symbol;
    bool absolute = false;  // PE32 disp32 or imm32 holding a preferred-base VA
};
struct Probe {
    const char *name;
    Role role;
    uint8_t flags;
    uint16_t id, result;
    int16_t adjust;
    uint16_t size, seed;
    uint32_t key;
    uint16_t first, count;
    const char *hash;
};
struct Catalogue {
    std::span<const Probe> probes;
    std::span<const Edge> edges;
};
struct Binding {
    Role role;
    Rva address;
    size_t witnesses;
    int local;
};
struct Result {
    std::map<std::string, Binding, std::less<>> resolved;
    std::map<std::string, std::string, std::less<>> rejected;
    bool complete = true;
    size_t links = 0;
    Rva get(std::string_view name, Role role) const;
};
Result resolve(const Modules &modules, Catalogue catalogue);
} // namespace discovery
