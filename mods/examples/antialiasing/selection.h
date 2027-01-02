// Capability decisions only. The saved preference is independent of the
// provider that actually owns the graphics services in this session.
#pragma once
#include <cstdint>

namespace antialiasing {
enum Method : unsigned { Off, Fsr, Dlss };
enum class Availability { Unknown, Occupied, Starting, Ready, Unsupported, Failed };
enum class Reason { None, Detecting, OtherGpu, NoDlss, DlssFailed, NoFsr, FsrFailed, NoProvider };
struct Decision {
    Method method;
    Reason reason;
};
struct Capabilities {
    bool fsr = false, dlss = false;
    bool identified = false;
    uint32_t vendor = 0, device = 0;
    Availability fsrStatus = Availability::Unknown, dlssStatus = Availability::Unknown;

    bool otherGpu() const { return vendor && vendor != 0x10de; }
    bool canFsr() const {
        return fsr && fsrStatus != Availability::Failed && fsrStatus != Availability::Unsupported;
    }
    bool canDlss() const {
        return dlss && identified && !otherGpu() && dlssStatus != Availability::Unsupported &&
               dlssStatus != Availability::Failed;
    }
    Decision choose(Method requested) const {
        if (requested == Off) return {Off, Reason::None};
        if (requested == Fsr) {
            if (canFsr()) return {Fsr, Reason::None};
            return {Off, fsr ? Reason::FsrFailed : Reason::NoFsr};
        }
        if (dlss && !identified) return {Off, Reason::Detecting};
        if (canDlss()) return {Dlss, Reason::None};
        if (!canFsr()) return {Off, Reason::NoProvider};
        return {Fsr, otherGpu() ? Reason::OtherGpu :
                     dlssStatus == Availability::Failed ? Reason::DlssFailed : Reason::NoDlss};
    }
    // No alternative on the current GPU means keep the current method
    // and leave both the default and the user's override alone.
    Method toggle(Method current) const {
        if (current != Fsr && canFsr()) return Fsr;
        if (current != Dlss && canDlss()) return Dlss;
        return current;
    }
};

inline const char *reasonName(Reason reason) {
    switch (reason) {
    case Reason::None: return "none";
    case Reason::Detecting: return "detecting_adapter";
    case Reason::OtherGpu: return "non_nvidia_adapter";
    case Reason::NoDlss: return "dlss_unavailable";
    case Reason::DlssFailed: return "dlss_failed";
    case Reason::NoFsr: return "fsr_unavailable";
    case Reason::FsrFailed: return "fsr_failed";
    case Reason::NoProvider: return "no_compatible_provider";
    }
    return "unknown";
}
} // namespace antialiasing
