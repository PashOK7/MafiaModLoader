// Hf1 creates a separate DirectSound buffer for every sound frame on
// every copy of a model, including inactive cars and actors. The source
// holds the PCM, which LS3DF never edits after opening the sample. Leave
// each unused duplicate at the standard Open defaults until its first
// real operation. There is no shared play cursor, playback or 3D state.
#include "hf1_voice.h"
#include <atomic>
#include <cstdio>
#include <new>

namespace hf1 {
// One device and sample lifetime per confirmed source in this load.
// The sample reference is transferred from VoiceBatch::confirm. The
// last surviving voice can outlive both the batch and the cache entry.
struct VoiceSource {
    IDirectSound *driver;
    IDirectSoundBuffer *sample;
    VoiceSource(IDirectSound *d, IDirectSoundBuffer *s) noexcept : driver(d), sample(s) { driver->AddRef(); }
    VoiceSource(const VoiceSource &) = delete;
    ~VoiceSource() { sample->Release(); driver->Release(); }
};
namespace {
std::atomic<unsigned> created, opened, played, failed, retired;

// Trace only. Keep the sample name, never a pointer into a retired
// source or a reference that would prolong a native sound's lifetime.
struct Tracked {
    const std::atomic<ULONG> *refs;
    const std::atomic<bool> *active;
    Tracked *next = nullptr, *prev = nullptr;
    char name[80]{};
};
Tracked *pending;
SRWLOCK traceLock = SRWLOCK_INIT;

// An internal ISND_sound buffer, reachable only by the two LS3DF
// interfaces below. The native driver still handles every playback,
// seek, attenuation and position. Only the exact initial distance,
// rewind and dormant spatial-mode calls can complete before realization.
class Voice final : public IDirectSoundBuffer, public IDirectSound3DBuffer {
    std::atomic<ULONG> refs{1};
    std::shared_ptr<VoiceSource> owner;
    IDirectSound *driver;
    IDirectSoundBuffer *sample;
    IDirectSoundBuffer *buffer = nullptr;
    IDirectSound3DBuffer *space = nullptr;
    SRWLOCK lock = SRWLOCK_INIT;
    std::atomic<bool> ready{false};
    Tracked *record = nullptr;
    bool minimum = false, maximum = false, rewind = false;
    bool deferSpatial;
    enum class Setup { Open, Minimum, Maximum, Rewind, Stop, Disable, Normal, ReadCursor };
    Setup spatial = Setup::Open;

    // S_FALSE means the exact operation completed on a dormant voice.
    HRESULT ensure(Setup op = Setup::Open) noexcept {
        if (ready.load(std::memory_order_acquire)) return S_OK;
        AcquireSRWLockExclusive(&lock);
        struct Guard {
            SRWLOCK *lock;
            ~Guard() { ReleaseSRWLockExclusive(lock); }
        } guard{&lock};
        if (ready.load(std::memory_order_relaxed)) return S_OK;
        if (op == Setup::Stop) return S_FALSE;
        if (op == Setup::Minimum && !minimum && !maximum && !rewind && spatial == Setup::Open) {
            minimum = true;
            return S_FALSE;
        }
        if (op == Setup::Maximum && minimum && !maximum && !rewind && spatial == Setup::Open) {
            maximum = true;
            return S_FALSE;
        }
        if (op == Setup::Rewind) {
            rewind = true;
            return S_FALSE;
        }
        // LS3DF +5a735 sets the mode even for distant sources. For
        // point and spot sounds the shared instruction receives NORMAL
        // from +5a775. Neither branch starts playback.
        if (deferSpatial && (op == Setup::Disable || op == Setup::Normal)) {
            spatial = op;
            return S_FALSE;
        }
        // A dormant voice cannot have played or sought past zero.
        // m_Pause asks for the saved read cursor alone on leaving range.
        if (deferSpatial && op == Setup::ReadCursor && rewind) return S_FALSE;
        IDirectSoundBuffer *b = nullptr;
        IDirectSound3DBuffer *s = nullptr;
        HRESULT hr = driver->DuplicateSoundBuffer(sample, &b);
        if (SUCCEEDED(hr)) hr = b->QueryInterface(IID_IDirectSound3DBuffer, reinterpret_cast<void **>(&s));
        if (SUCCEEDED(hr) && minimum) hr = s->SetMinDistance(1e9f, DS3D_IMMEDIATE);
        if (SUCCEEDED(hr) && maximum) hr = s->SetMaxDistance(1e9f, DS3D_IMMEDIATE);
        if (SUCCEEDED(hr) && rewind) hr = b->SetCurrentPosition(0);
        if (SUCCEEDED(hr) && spatial != Setup::Open)
            hr = s->SetMode(spatial == Setup::Disable ? DS3DMODE_DISABLE : DS3DMODE_NORMAL, DS3D_IMMEDIATE);
        if (FAILED(hr)) {
            if (s) s->Release();
            if (b) b->Release();
            ++failed;
            return hr;
        }
        space = s;
        buffer = b;
        ++opened;
        ready.store(true, std::memory_order_release);
        return S_OK;
    }

    ~Voice() {
        if (record) {
            AcquireSRWLockExclusive(&traceLock);
            if (record->prev) record->prev->next = record->next;
            else pending = record->next;
            if (record->next) record->next->prev = record->prev;
            ReleaseSRWLockExclusive(&traceLock);
            delete record;
        }
        if (space) space->Release();
        if (buffer) buffer->Release();
        if (!owner) {
            sample->Release();
            driver->Release();
        }
        ++retired;
    }
public:
    Voice(IDirectSound *d, IDirectSoundBuffer *src, const char *trace, bool defer,
          const std::shared_ptr<VoiceSource> &lifetime) noexcept :
        owner(lifetime), driver(d), sample(src), deferSpatial(defer) {
        if (!owner) {
            driver->AddRef();
            sample->AddRef();
        }
        if (trace && (record = new (std::nothrow) Tracked{&refs, &ready})) {
            std::snprintf(record->name, sizeof record->name, "%.79s", trace);
            AcquireSRWLockExclusive(&traceLock);
            record->next = pending;
            if (pending) pending->prev = record;
            pending = record;
            ReleaseSRWLockExclusive(&traceLock);
        }
        ++created;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == IID_IDirectSoundBuffer)
            *out = static_cast<IDirectSoundBuffer *>(this);
        else if (id == IID_IDirectSound3DBuffer)
            *out = static_cast<IDirectSound3DBuffer *>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG left = --refs;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Stop() override {
        HRESULT hr = ensure(Setup::Stop);
        return hr == S_FALSE ? DS_OK : FAILED(hr) ? hr : buffer->Stop();
    }
    HRESULT STDMETHODCALLTYPE SetCurrentPosition(DWORD position) override {
        HRESULT hr = ensure(position ? Setup::Open : Setup::Rewind);
        return hr == S_FALSE ? DS_OK : FAILED(hr) ? hr : buffer->SetCurrentPosition(position);
    }
    HRESULT STDMETHODCALLTYPE SetMinDistance(float value, DWORD apply) override {
        HRESULT hr = ensure(value == 1e9f && apply == DS3D_IMMEDIATE ? Setup::Minimum : Setup::Open);
        return hr == S_FALSE ? DS_OK : FAILED(hr) ? hr : space->SetMinDistance(value, apply);
    }
    HRESULT STDMETHODCALLTYPE SetMaxDistance(float value, DWORD apply) override {
        HRESULT hr = ensure(value == 1e9f && apply == DS3D_IMMEDIATE ? Setup::Maximum : Setup::Open);
        return hr == S_FALSE ? DS_OK : FAILED(hr) ? hr : space->SetMaxDistance(value, apply);
    }
    HRESULT STDMETHODCALLTYPE Play(DWORD reserved, DWORD priority, DWORD flags) override {
        auto hr = ensure();
        if (FAILED(hr)) return hr;
        hr = buffer->Play(reserved, priority, flags);
        if (SUCCEEDED(hr)) ++played;
        else ++failed;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(DWORD *status) override {
        if (status) *status = 0;
        auto hr = ensure();
        return FAILED(hr) ? hr : buffer->GetStatus(status);
    }
    HRESULT STDMETHODCALLTYPE GetCurrentPosition(DWORD *read, DWORD *write) override {
        // The game reads the output even after a failed device call.
        if (read) *read = 0;
        if (write) *write = 0;
        auto hr = ensure(read && !write ? Setup::ReadCursor : Setup::Open);
        return hr == S_FALSE ? DS_OK : FAILED(hr) ? hr : buffer->GetCurrentPosition(read, write);
    }

#define FORWARD(target, name, args, call) \
    HRESULT STDMETHODCALLTYPE name args override { \
        auto hr = ensure(); \
        return FAILED(hr) ? hr : target->name call; \
    }
    FORWARD(buffer, GetCaps, (DSBCAPS *c), (c))
    FORWARD(buffer, GetFormat, (WAVEFORMATEX *f, DWORD size, DWORD *n), (f, size, n))
    FORWARD(buffer, GetVolume, (LONG *v), (v))
    FORWARD(buffer, GetPan, (LONG *p), (p))
    FORWARD(buffer, GetFrequency, (DWORD *f), (f))
    FORWARD(buffer, Initialize, (IDirectSound *d, const DSBUFFERDESC *desc), (d, desc))
    FORWARD(buffer, Lock, (DWORD off, DWORD size, void **p, DWORD *n, void **q, DWORD *m, DWORD flags),
            (off, size, p, n, q, m, flags))
    FORWARD(buffer, SetFormat, (const WAVEFORMATEX *f), (f))
    FORWARD(buffer, SetVolume, (LONG v), (v))
    FORWARD(buffer, SetPan, (LONG p), (p))
    FORWARD(buffer, SetFrequency, (DWORD f), (f))
    FORWARD(buffer, Unlock, (void *p, DWORD n, void *q, DWORD m), (p, n, q, m))
    FORWARD(buffer, Restore, (), ())
    FORWARD(space, GetAllParameters, (DS3DBUFFER *b), (b))
    FORWARD(space, GetConeAngles, (DWORD *a, DWORD *b), (a, b))
    FORWARD(space, GetConeOrientation, (D3DVECTOR *v), (v))
    FORWARD(space, GetConeOutsideVolume, (LONG *v), (v))
    FORWARD(space, GetMaxDistance, (float *v), (v))
    FORWARD(space, GetMinDistance, (float *v), (v))
    FORWARD(space, GetMode, (DWORD *m), (m))
    FORWARD(space, GetPosition, (D3DVECTOR *v), (v))
    FORWARD(space, GetVelocity, (D3DVECTOR *v), (v))
    FORWARD(space, SetAllParameters, (const DS3DBUFFER *b, DWORD apply), (b, apply))
    FORWARD(space, SetConeAngles, (DWORD a, DWORD b, DWORD apply), (a, b, apply))
    FORWARD(space, SetConeOrientation, (float x, float y, float z, DWORD apply), (x, y, z, apply))
    FORWARD(space, SetConeOutsideVolume, (LONG v, DWORD apply), (v, apply))
    HRESULT STDMETHODCALLTYPE SetMode(DWORD m, DWORD apply) override {
        const auto op = m == DS3DMODE_DISABLE ? Setup::Disable : m == DS3DMODE_NORMAL ? Setup::Normal : Setup::Open;
        auto hr = ensure(apply == DS3D_IMMEDIATE ? op : Setup::Open);
        return hr == S_FALSE ? DS_OK : FAILED(hr) ? hr : space->SetMode(m, apply);
    }
    FORWARD(space, SetPosition, (float x, float y, float z, DWORD apply), (x, y, z, apply))
    FORWARD(space, SetVelocity, (float x, float y, float z, DWORD apply), (x, y, z, apply))
#undef FORWARD
};
} // namespace

VoiceStats voiceStats() noexcept {
    return {created.load(), opened.load(), played.load(), failed.load(), retired.load()};
}

VoiceDetail outstandingVoice() noexcept {
    VoiceDetail info;
    AcquireSRWLockShared(&traceLock);
    if (pending) {
        std::snprintf(info.name, sizeof info.name, "%s", pending->name);
        info.refs = pending->refs->load();
        info.active = pending->active->load();
    }
    ReleaseSRWLockShared(&traceLock);
    return info;
}

VoiceBatch::~VoiceBatch() {
    for (auto &[s, owner] : sources) if (!owner) s->Release();
}

bool supportsSpatial(IDirectSoundBuffer *buffer) noexcept {
    DSBCAPS caps{};
    caps.dwSize = sizeof caps;
    IDirectSound3DBuffer *spatial = nullptr;
    if (!buffer || FAILED(buffer->GetCaps(&caps)) || !(caps.dwFlags & DSBCAPS_CTRL3D) ||
        (caps.dwFlags & (DSBCAPS_PRIMARYBUFFER | DSBCAPS_LOCHARDWARE)) ||
        FAILED(buffer->QueryInterface(IID_IDirectSound3DBuffer, reinterpret_cast<void **>(&spatial)))) return false;
    spatial->Release();
    return true;
}

void VoiceBatch::confirm(IDirectSoundBuffer *source) noexcept {
    try { if (source && sources.try_emplace(source).second) source->AddRef(); }
    catch (...) {} // further opens stay native
}

HRESULT VoiceBatch::duplicate(IDirectSound *driver, IDirectSoundBuffer *source, IDirectSoundBuffer **out,
                              const char *trace, bool deferSpatial, bool shareSource) noexcept {
    if (!source || !out) return driver->DuplicateSoundBuffer(source, out);
    if (auto it = sources.find(source); it != sources.end()) {
        auto &owner = it->second;
        if (owner && owner->driver != driver) return driver->DuplicateSoundBuffer(source, out);
        if (shareSource && !owner) {
            try { owner = std::make_shared<VoiceSource>(driver, source); }
            catch (...) {} // retain each reference separately
        }
        if (auto *v = new (std::nothrow) Voice(driver, source, trace, deferSpatial, owner)) {
            *out = v;
            return DS_OK;
        }
        return driver->DuplicateSoundBuffer(source, out);
    }
    // Samples without a real device probe need their first real voice.
    auto hr = driver->DuplicateSoundBuffer(source, out);
    if (SUCCEEDED(hr) && supportsSpatial(*out)) confirm(source);
    return hr;
}
} // namespace hf1
