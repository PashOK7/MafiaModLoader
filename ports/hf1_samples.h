// Read-only backing stores for Hf1's mono sound effects. Only the PCM
// source is shared. Every sound frame still opens its own playback voice.
#pragma once
#include "hf1_voice.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace hf1::loading {
struct Wave {
    WAVEFORMATEX format{};
    const unsigned char *pcm = nullptr;
    uint32_t length = 0;

    static Wave parse(const unsigned char *p, uint32_t n) noexcept {
        auto word = [](const unsigned char *q) {
            uint32_t value;
            memcpy(&value, q, sizeof value);
            return value;
        };
        if (!p || n < 44 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4) ||
            word(p + 4) != n - 8) return {};
        Wave result;
        for (uint32_t pos = 12; n - pos >= 8;) {
            const auto *tag = p + pos;
            const auto size = word(tag + 4);
            pos += 8;
            if (size > n - pos) return {};
            if (!memcmp(tag, "fmt ", 4)) {
                if (size < 16 || result.format.wFormatTag) return {};
                auto &f = result.format;
                memcpy(&f, p + pos, 16);
                if (f.wFormatTag != WAVE_FORMAT_PCM || f.nChannels != 1 ||
                    (f.wBitsPerSample != 8 && f.wBitsPerSample != 16) ||
                    f.nBlockAlign != f.wBitsPerSample / 8 ||
                    f.nSamplesPerSec < 4000 || f.nSamplesPerSec > 96000 ||
                    f.nAvgBytesPerSec != f.nBlockAlign * f.nSamplesPerSec) return {};
            } else if (!memcmp(tag, "data", 4)) {
                if (!result.format.nBlockAlign || size < DSBSIZE_MIN || size > (4u << 20) ||
                    size % result.format.nBlockAlign) return {};
                result.pcm = p + pos;
                result.length = size;
                return result;
            }
            if (size == n - pos) break;
            pos += size + (size & 1);
        }
        return {};
    }
};

// The archive gate serializes publication, lookup and retirement. The
// audio device is acquired on the owner thread. The worker uses only
// DirectSound's thread-safe buffer API, never an LS3DF object or method.
class Samples {
    struct Entry {
        Wave wave;
        IDirectSoundBuffer8 *buffer = nullptr;
        bool used = false, spatial = false;
    };
    IDirectSound *driver = nullptr;
    DWORD flags = 0;
    std::unordered_map<const unsigned char *, Entry> entries;
    std::vector<std::pair<unsigned, Entry *>> candidates;
    size_t cursor = 0, primed = 0;
    // Thousands of idle sources increase the cost of each device
    // allocation and release. Keep all parsed PCM but bound the device.
    unsigned warmLimit = 256, deviceLimit = 384;
    static constexpr DWORD controls = DSBCAPS_CTRL3D | DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLFREQUENCY;
    static bool contents(IDirectSoundBuffer8 *b, const Wave &wave, bool fill) noexcept {
        void *ptr = nullptr;
        DWORD size = 0;
        if (FAILED(b->Lock(0, 0, &ptr, &size, nullptr, nullptr, DSBLOCK_ENTIREBUFFER))) return false;
        bool valid = ptr && size >= wave.length;
        if (valid && fill) memcpy(ptr, wave.pcm, wave.length);
        if (valid && !fill) valid = !memcmp(ptr, wave.pcm, wave.length);
        return SUCCEEDED(b->Unlock(ptr, size, nullptr, 0)) && valid;
    }
public:
    Samples() = default;
    Samples(const Samples &) = delete;
    unsigned parsed = 0, failed = 0;
    uint64_t bytes = 0;
    size_t size() const { return primed; }
    void wider(bool on) noexcept {
        warmLimit = on ? 384 : 256;
        deviceLimit = warmLimit + 128;
    }
    void bind(IDirectSound *d, bool software) noexcept {
        if (driver || !d) return;
        d->AddRef();
        driver = d;
        flags = controls | (software ? DSBCAPS_LOCSOFTWARE : DSBCAPS_LOCDEFER);
    }
    void reset() noexcept {
        for (auto &[key, e] : entries) if (e.buffer) e.buffer->Release();
        candidates.clear();
        cursor = primed = 0;
        entries.clear();
        if (driver) driver->Release();
        driver = nullptr;
        parsed = failed = 0;
        bytes = 0;
    }
    void add(const unsigned char *data, uint32_t length, unsigned score) {
        auto wave = Wave::parse(data, length);
        if (!wave.pcm) return;
        ++parsed;
        auto [it, inserted] = entries.try_emplace(wave.pcm, Entry{wave});
        if (inserted && score) candidates.emplace_back(score, &it->second);
    }
    void prioritize() {
        // A second publication can add lower-ranked sounds. Do not
        // move a candidate that has already had its device probe.
        std::stable_sort(candidates.begin() + cursor, candidates.end(),
            [](const auto &a, const auto &b) { return a.first > b.first; });
    }
    bool prepareNext() noexcept {
        if (!driver || cursor >= candidates.size() || primed >= warmLimit) return false;
        prepare(*candidates[cursor++].second);
        return true;
    }
private:
    void prepare(Entry &e) noexcept {
        auto &wave = e.wave;
        if (!driver || e.buffer || primed >= deviceLimit || bytes + wave.length > (96u << 20)) return;
        DSBUFFERDESC desc{};
        desc.dwSize = sizeof desc;
        desc.dwFlags = flags;
        desc.dwBufferBytes = wave.length;
        desc.lpwfxFormat = &wave.format;
        desc.guid3DAlgorithm = DS3DALG_NO_VIRTUALIZATION;
        IDirectSoundBuffer *base = nullptr;
        IDirectSoundBuffer8 *buffer = nullptr;
        if (SUCCEEDED(driver->CreateSoundBuffer(&desc, &base, nullptr))) {
            base->QueryInterface(IID_IDirectSoundBuffer8, reinterpret_cast<void **>(&buffer));
            base->Release();
        }
        if (buffer && contents(buffer, wave, true)) {
            e.buffer = buffer;
            ++primed;
            bytes += wave.length;
            // Confirm the same capabilities that VoiceBatch checks
            // before deferring a stopped voice. Never queue a playback.
            IDirectSoundBuffer *copy = nullptr;
            if (SUCCEEDED(driver->DuplicateSoundBuffer(buffer, &copy))) {
                e.spatial = supportsSpatial(copy);
                copy->Release();
            }
            return;
        }
        if (buffer) buffer->Release();
        ++failed;
    }
public:
    IDirectSoundBuffer8 *get(IDirectSound *d, const DSBUFFERDESC &desc, const unsigned char *pcm,
                             bool verify, bool &different, bool &hot, bool &spatial) noexcept {
        if (d != driver || !pcm || desc.dwSize != sizeof desc || !desc.lpwfxFormat ||
            desc.dwFlags != flags || desc.guid3DAlgorithm != DS3DALG_NO_VIRTUALIZATION) return nullptr;
        auto it = entries.find(pcm);
        if (it == entries.end()) return nullptr;
        auto &e = it->second;
        if (desc.dwBufferBytes != e.wave.length ||
            memcmp(desc.lpwfxFormat, &e.wave.format, sizeof e.wave.format)) {
            different = true;
            return nullptr;
        }
        hot = e.buffer != nullptr;
        if (!hot) prepare(e);
        if (!e.buffer) return nullptr;
        spatial = e.spatial;
        DWORD status = 0;
        if (FAILED(e.buffer->GetStatus(&status)) || (status & (DSBSTATUS_BUFFERLOST | DSBSTATUS_PLAYING))) return nullptr;
        // A mod could have edited a previously issued buffer. Never use
        // a modified or lost sample for another scene.
        if ((verify || e.used) && !contents(e.buffer, e.wave, false)) {
            different = true;
            return nullptr;
        }
        if (!verify) {
            e.used = true;
            e.buffer->AddRef();
        }
        return e.buffer;
    }
};
} // namespace hf1::loading
