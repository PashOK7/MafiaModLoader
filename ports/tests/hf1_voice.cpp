// No device or audible output. Exercise the exact COM methods used by
// the game, including independent clones outliving the load batch.
#include "../hf1_voice.h"
#include <cstdio>
#include <cstdlib>

namespace {
#define REQUIRE(test) do { if (!(test)) { std::fprintf(stderr, "Voice fixture line %d: %s\n", __LINE__, #test); std::abort(); } } while (false)
#define UNUSED_API(name, args) HRESULT STDMETHODCALLTYPE name args override { return E_NOTIMPL; }

struct Sample final : IDirectSoundBuffer, IDirectSound3DBuffer {
    ULONG refs = 1;
    DWORD caps = DSBCAPS_CTRL3D | DSBCAPS_LOCSOFTWARE;
    DWORD cursor = 17;
    DWORD mode = DS3DMODE_NORMAL, application = DS3D_DEFERRED;
    float nearLimit = 1, farLimit = 2;
    D3DVECTOR position{};
    LONG gain = 0;
    bool started = false;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (id != IID_IDirectSound3DBuffer || !(caps & DSBCAPS_CTRL3D)) return E_NOINTERFACE;
        *out = static_cast<IDirectSound3DBuffer *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { REQUIRE(refs); return --refs; }
    HRESULT STDMETHODCALLTYPE GetCaps(DSBCAPS *c) override { c->dwFlags = caps; return DS_OK; }
    HRESULT STDMETHODCALLTYPE SetMinDistance(float v, DWORD) override { nearLimit = v; return DS_OK; }
    HRESULT STDMETHODCALLTYPE SetMaxDistance(float v, DWORD) override { farLimit = v; return DS_OK; }
    HRESULT STDMETHODCALLTYPE GetMinDistance(float *v) override { *v = nearLimit; return DS_OK; }
    HRESULT STDMETHODCALLTYPE GetMaxDistance(float *v) override { *v = farLimit; return DS_OK; }
    HRESULT STDMETHODCALLTYPE SetCurrentPosition(DWORD n) override { cursor = n; return DS_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentPosition(DWORD *a, DWORD *b) override {
        if (a) *a = cursor;
        if (b) *b = cursor;
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE SetVolume(LONG v) override { gain = v; return DS_OK; }
    HRESULT STDMETHODCALLTYPE GetVolume(LONG *v) override { *v = gain; return DS_OK; }
    HRESULT STDMETHODCALLTYPE SetPosition(float x, float y, float z, DWORD) override {
        position = {x, y, z};
        return DS_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPosition(D3DVECTOR *v) override { *v = position; return DS_OK; }
    HRESULT STDMETHODCALLTYPE Play(DWORD, DWORD, DWORD) override { started = true; return DS_OK; }
    HRESULT STDMETHODCALLTYPE Stop() override { started = false; return DS_OK; }
    UNUSED_API(GetFormat, (WAVEFORMATEX *, DWORD, DWORD *))
    UNUSED_API(GetPan, (LONG *))
    UNUSED_API(GetFrequency, (DWORD *))
    UNUSED_API(GetStatus, (DWORD *))
    UNUSED_API(Initialize, (IDirectSound *, const DSBUFFERDESC *))
    UNUSED_API(Lock, (DWORD, DWORD, void **, DWORD *, void **, DWORD *, DWORD))
    UNUSED_API(SetFormat, (const WAVEFORMATEX *))
    UNUSED_API(SetPan, (LONG))
    UNUSED_API(SetFrequency, (DWORD))
    UNUSED_API(Unlock, (void *, DWORD, void *, DWORD))
    UNUSED_API(Restore, ())
    UNUSED_API(GetAllParameters, (DS3DBUFFER *))
    UNUSED_API(GetConeAngles, (DWORD *, DWORD *))
    UNUSED_API(GetConeOrientation, (D3DVECTOR *))
    UNUSED_API(GetConeOutsideVolume, (LONG *))
    UNUSED_API(GetMode, (DWORD *))
    UNUSED_API(GetVelocity, (D3DVECTOR *))
    UNUSED_API(SetAllParameters, (const DS3DBUFFER *, DWORD))
    UNUSED_API(SetConeAngles, (DWORD, DWORD, DWORD))
    UNUSED_API(SetConeOrientation, (float, float, float, DWORD))
    UNUSED_API(SetConeOutsideVolume, (LONG, DWORD))
    HRESULT STDMETHODCALLTYPE SetMode(DWORD m, DWORD apply) override {
        mode = m;
        application = apply;
        return DS_OK;
    }
    UNUSED_API(SetVelocity, (float, float, float, DWORD))
};

struct Driver final : IDirectSound {
    ULONG refs = 1, calls = 0;
    bool fail = false;
    Sample copies[8];
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { REQUIRE(refs); return --refs; }
    HRESULT STDMETHODCALLTYPE DuplicateSoundBuffer(IDirectSoundBuffer *source, IDirectSoundBuffer **out) override {
        if (fail) return DSERR_BUFFERLOST;
        REQUIRE(calls < 8);
        Sample &next = copies[calls++];
        next.caps = static_cast<Sample *>(source)->caps;
        *out = &next;
        return DS_OK;
    }
    UNUSED_API(CreateSoundBuffer, (const DSBUFFERDESC *, IDirectSoundBuffer **, IUnknown *))
    UNUSED_API(GetCaps, (DSCAPS *))
    UNUSED_API(SetCooperativeLevel, (HWND, DWORD))
    UNUSED_API(Compact, ())
    UNUSED_API(GetSpeakerConfig, (DWORD *))
    UNUSED_API(SetSpeakerConfig, (DWORD))
    UNUSED_API(Initialize, (const GUID *))
};
#undef UNUSED_API
} // namespace

void checkVoices() {
    Driver d;
    Sample sample;
    IDirectSoundBuffer *a = nullptr, *b = nullptr, *discard = nullptr;
    {
        hf1::VoiceBatch primed;
        REQUIRE(hf1::supportsSpatial(&sample) && sample.refs == 1);
        primed.confirm(nullptr);
        primed.confirm(&sample);
        primed.confirm(&sample);
        REQUIRE(sample.refs == 2);
        REQUIRE(primed.duplicate(&d, &sample, &discard) == DS_OK && !d.calls);
        REQUIRE(!discard->Release() && sample.refs == 2);
    }
    REQUIRE(sample.refs == 1 && d.refs == 1);
    {
        Driver from, other;
        {
            hf1::VoiceBatch shared;
            shared.confirm(&sample);
            REQUIRE(shared.duplicate(&from, &sample, &a, nullptr, true, true) == DS_OK);
            REQUIRE(shared.duplicate(&from, &sample, &b, nullptr, true, true) == DS_OK);
            REQUIRE(a != b && !from.calls && from.refs == 2 && sample.refs == 2);
            REQUIRE(shared.duplicate(&other, &sample, &discard, nullptr, true, true) == DS_OK);
            REQUIRE(other.calls == 1 && !discard->Release());
        }
        REQUIRE(from.refs == 2 && sample.refs == 2 && !a->Release());
        REQUIRE(from.refs == 2 && sample.refs == 2 && b->Play(0, 0, 0) == DS_OK);
        REQUIRE(from.calls == 1 && !b->Release() && from.refs == 1 && sample.refs == 1);
    }
    auto before = hf1::voiceStats();
    {
        hf1::VoiceBatch batch;
        REQUIRE(batch.duplicate(&d, &sample, &a) == DS_OK && d.calls == 1);
        REQUIRE(!a->Release());
        REQUIRE(batch.duplicate(&d, &sample, &a, nullptr, true) == DS_OK);
        REQUIRE(batch.duplicate(&d, &sample, &b, "sample.wav") == DS_OK);
        REQUIRE(hf1::outstandingVoice().refs == 1 && !hf1::outstandingVoice().active);
        REQUIRE(batch.duplicate(&d, &sample, &discard) == DS_OK);
        REQUIRE(discard->Stop() == DS_OK && !discard->Release() && d.calls == 1);
    }
    REQUIRE(d.refs == 3 && sample.refs == 3);
    IDirectSound3DBuffer *space = nullptr;
    REQUIRE(a->QueryInterface(IID_IDirectSound3DBuffer, reinterpret_cast<void **>(&space)) == S_OK);
    IUnknown *identity = nullptr;
    REQUIRE(space->QueryInterface(IID_IUnknown, reinterpret_cast<void **>(&identity)) == S_OK && identity == a);
    identity->Release();
    REQUIRE(space->SetMinDistance(1e9f, DS3D_IMMEDIATE) == DS_OK);
    REQUIRE(space->SetMaxDistance(1e9f, DS3D_IMMEDIATE) == DS_OK);
    REQUIRE(a->SetCurrentPosition(0) == DS_OK && d.calls == 1);
    REQUIRE(space->SetMode(DS3DMODE_NORMAL, DS3D_IMMEDIATE) == DS_OK && d.calls == 1);
    DWORD pausedCursor = 42;
    REQUIRE(a->GetCurrentPosition(&pausedCursor, nullptr) == DS_OK && !pausedCursor && d.calls == 1);
    REQUIRE(space->SetMode(DS3DMODE_DISABLE, DS3D_IMMEDIATE) == DS_OK && d.calls == 1);
    REQUIRE(space->SetMode(DS3DMODE_DISABLE, DS3D_IMMEDIATE) == DS_OK && d.calls == 1);
    REQUIRE(a->SetVolume(-1500) == DS_OK && d.calls == 2);
    REQUIRE(d.copies[1].mode == DS3DMODE_DISABLE && d.copies[1].application == DS3D_IMMEDIATE);
    REQUIRE(space->SetMode(DS3DMODE_NORMAL, DS3D_DEFERRED) == DS_OK);
    REQUIRE(d.copies[1].mode == DS3DMODE_NORMAL && d.copies[1].application == DS3D_DEFERRED);
    REQUIRE(d.copies[1].nearLimit == 1e9f && d.copies[1].farLimit == 1e9f && d.copies[1].cursor == 0);
    REQUIRE(space->SetPosition(2.f, 3.f, 4.f, DS3D_IMMEDIATE) == DS_OK);
    REQUIRE(a->Play(0, 0, 0) == DS_OK && d.copies[1].started);
    d.fail = true;
    REQUIRE(b->Play(0, 0, 0) == DSERR_BUFFERLOST);
    DWORD status = 0xabcd, cursor = 0x1234;
    REQUIRE(b->GetStatus(&status) == DSERR_BUFFERLOST && !status);
    REQUIRE(b->GetCurrentPosition(&cursor, nullptr) == DSERR_BUFFERLOST && !cursor);
    d.fail = false;
    REQUIRE(b->SetCurrentPosition(256) == DS_OK && d.calls == 3);
    REQUIRE(hf1::outstandingVoice().active);
    REQUIRE(d.copies[2].cursor == 256 && !d.copies[2].started && !d.copies[2].gain);
    REQUIRE(d.copies[1].position.z == 4.f && d.copies[1].gain == -1500 && !d.copies[1].cursor);
    REQUIRE(a->Stop() == DS_OK && !d.copies[1].started);
    REQUIRE(a->Release() == 1 && !space->Release() && !b->Release());
    REQUIRE(!hf1::outstandingVoice().refs);
    REQUIRE(d.refs == 1 && sample.refs == 1);
    for (unsigned i = 0; i != d.calls; ++i) REQUIRE(!d.copies[i].refs);
    const auto after = hf1::voiceStats();
    REQUIRE(after.created - before.created == 3 && after.retired - before.retired == 3 &&
            after.opened - before.opened == 2 && after.failed - before.failed == 3 &&
            after.played - before.played == 1);
    sample.caps = DSBCAPS_LOCSOFTWARE;
    hf1::VoiceBatch flat;
    REQUIRE(flat.duplicate(&d, &sample, &a) == DS_OK && !a->Release());
    REQUIRE(flat.duplicate(&d, &sample, &a) == DS_OK && !a->Release() && d.calls == 5);
}
