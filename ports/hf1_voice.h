// Load-time duplicates of an already open mono sample in LS3DF.
#pragma once
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <memory>
#include <unordered_map>

namespace hf1 {
struct VoiceStats {
    unsigned created, opened, played, failed, retired;
};
VoiceStats voiceStats() noexcept;
struct VoiceDetail {
    char name[80]{};
    unsigned refs = 0;
    bool active = false;
};
VoiceDetail outstandingVoice() noexcept;
bool supportsSpatial(IDirectSoundBuffer *buffer) noexcept;

struct VoiceSource;
class VoiceBatch {
    std::unordered_map<IDirectSoundBuffer *, std::shared_ptr<VoiceSource>> sources;
public:
    VoiceBatch() = default;
    VoiceBatch(const VoiceBatch &) = delete;
    VoiceBatch &operator=(const VoiceBatch &) = delete;
    ~VoiceBatch();
    void confirm(IDirectSoundBuffer *source) noexcept;
    HRESULT duplicate(IDirectSound *driver, IDirectSoundBuffer *source, IDirectSoundBuffer **out,
                      const char *trace = nullptr, bool deferSpatial = false, bool shareSource = false) noexcept;
};
} // namespace hf1
