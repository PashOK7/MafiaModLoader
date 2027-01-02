// Run the shipping controller with stand-in SDK callbacks. No driver,
// vendor DLL, graphics device, game or optional distributable is needed.
#include "../../mods/examples/antialiasing/antialiasing.cpp"
#include "../../mods/examples/dlss_nr/frame_safety.h"
#include "../../mods/examples/fsr/frames.h"

#include <cstdlib>
#include <limits>

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #test); std::exit(1); } } while (0)

namespace {
Method saved = Dlss;
unsigned providerVersion;
unsigned writes, ngxStarts;
bool fsrActive, dlssActive, accept = true;
Availability fsrReply = Availability::Ready, dlssReply = Availability::Ready;
MmlGfxPassFn identify;
void quiet(const MmlMod *, MmlLogLevel, const char *, ...) {}
void event(MmlEventType type) {
    MmlEvent ev{};
    ev.type = type;
    ev.value = 1;
    OnEvent(&ev, nullptr);
}
void adapter(unsigned vendor, bool legacy = false) {
    CHECK(identify);
    MmlGfxFrame f{};
    f.size = legacy ? offsetof(MmlGfxFrame, adapter_vendor) : sizeof f;
    f.adapter_vendor = vendor;
    f.adapter_device = 0x73ff;
    identify(&f, nullptr);
    event(MML_EVENT_RENDER_END);
    CHECK(!identify);
}

void controller() {
    MmlHost api{};
    api.size = sizeof api;
    api.log = quiet;
    api.config_json = [](MmlMod *, const char *) -> const char * { return nullptr; };
    api.config_number = [](MmlMod *, const char *key, double fallback) {
        if (!std::strcmp(key, "fsr_version")) return double(providerVersion);
        return !std::strcmp(key, "method") ? double(saved) : fallback;
    };
    api.config_set = [](MmlMod *, const char *key, const char *value) {
        CHECK(!std::strcmp(key, "method"));
        ++writes;
        saved = Method(*value - '0');
        return 1;
    };
    api.gfx_pass = [](MmlMod *, int, MmlGfxPassFn fn, void *) { identify = fn; return 42; };
    api.gfx_pass_remove = [](MmlMod *, int id) { CHECK(id == 42); identify = nullptr; };
    host = &api;
    caps.fsr = caps.dlss = true;
    ReadSettings();
    CHECK(active == Off && reason == Reason::Detecting);
    adapter(0x1002);
    CHECK(active == Fsr && reason == Reason::OtherGpu && caps.device == 0x73ff);
    for (int i = 0; i < 10; ++i) { Switch(nullptr); event(MML_EVENT_RENDER_END); }
    CHECK(ngxStarts == 0 && !writes && fsrActive && saved == Dlss);
    event(MML_EVENT_DEVICE_RESET_END);
    adapter(0x8086);
    CHECK(active == Fsr && !ngxStarts && !writes);
    saved = Off;
    ReadSettings();
    CHECK(!fsrActive && !dlssActive && !identify);

    saved = Fsr;
    ReadSettings();
    event(MML_EVENT_DEVICE_RESET_END);
    adapter(0x10de);
    CHECK(active == Fsr && fsrActive);
    dlssReply = Availability::Occupied;
    Switch(nullptr);
    started -= std::chrono::seconds(15);
    event(MML_EVENT_RENDER_END);
    CHECK(trial == Dlss && dlssActive && !writes && saved == Fsr);
    dlssReply = Availability::Unknown;
    event(MML_EVENT_RENDER_END);
    CHECK(trial == Dlss && dlssActive && !writes);
    dlssReply = Availability::Starting;
    started -= std::chrono::seconds(15);
    event(MML_EVENT_RENDER_END);
    CHECK(trial == Dlss && dlssActive && !writes && !fsrActive);
    dlssReply = Availability::Ready;
    event(MML_EVENT_RENDER_END);
    CHECK(saved == Dlss && writes == 1 && trial == Off);
    ReadSettings();
    fsrReply = Availability::Failed;
    Switch(nullptr);
    event(MML_EVENT_RENDER_END);
    CHECK(active == Dlss && saved == Dlss && writes == 1);
    fsrReply = Availability::Ready;
    event(MML_EVENT_DEVICE_RESET_END);
    adapter(0x1002, true);
    CHECK(active == Dlss && caps.vendor == 0);
    dlssReply = Availability::Unsupported;
    event(MML_EVENT_RENDER_END);
    CHECK(active == Fsr && writes == 1 && saved == Dlss);
    event(MML_EVENT_DEVICE_RESET_END);
    dlssReply = Availability::Unknown;
    adapter(0x10de);
    started -= std::chrono::seconds(15);
    event(MML_EVENT_RENDER_END);
    CHECK(active == Fsr && reason == Reason::DlssFailed && writes == 1);
    event(MML_EVENT_DEVICE_RESET_END);
    accept = false;
    adapter(0x10de);
    CHECK(active == Fsr && !dlssActive && fsrActive && writes == 1);
    fsrReply = Availability::Failed;
    event(MML_EVENT_RENDER_END);
    CHECK(active == Off && !dlssActive && !fsrActive && writes == 1);
    fsrReply = Availability::Ready;
    providerVersion = 3;
    event(MML_EVENT_CONFIG_CHANGED);
    CHECK(active == Fsr && fsrActive && fsrVersion == 3 && saved == Dlss && writes == 1);
    Capabilities empty{};
    CHECK(empty.choose(Dlss).method == Off && empty.toggle(Off) == Off);
}

void cameras() {
    struct Image { int image, memory, view; unsigned width, height; };
    Image good{1, 1, 1, 1280, 720};
    CHECK(dnr::usableLocal(good, 1280, 720));
    CHECK(!dnr::usableLocal(good, 1280, 721));
    for (auto handle : {&Image::image, &Image::memory, &Image::view}) {
        Image partial = good;
        partial.*handle = 0;
        CHECK(!dnr::usableLocal(partial, 1280, 720));
    }
    dnr::SlotCam cam{};
    dnr::FgView view{};
    CHECK(!dnr::cameraFor(cam, view));
    for (auto *m : {cam.view, cam.prevView}) m[0] = m[5] = m[10] = m[15] = 1;
    for (auto *p : {cam.proj, cam.prevProj}) {
        p[0] = 1; p[5] = 1.5f; p[10] = 1.001f; p[11] = 1; p[14] = -0.1f;
    }
    cam.fwd[2] = cam.right[0] = cam.up[1] = 1;
    CHECK(dnr::cameraFor(cam, view));
    CHECK(!dnr::validFrame(view));
    view.renderW = view.outW = 1920;
    view.renderH = view.outH = 1080;
    view.count = view.prepared = 1;
    CHECK(dnr::validFrame(view));
    view.slot = dnr::kSlots;
    CHECK(!dnr::validFrame(view));
    view.slot = 0;
    view.count = dnr::kFgMax + 1;
    CHECK(!dnr::validFrame(view));
    view.count = 1;
    view.camFov = std::numeric_limits<float>::infinity();
    CHECK(!dnr::validFrame(view));
    cam.prevProj[0] = 0;
    CHECK(!dnr::cameraFor(cam, view));
    cam.prevProj[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!dnr::cameraFor(cam, view));
    cam.prevProj[0] = 1;
    cam.eye[1] = std::numeric_limits<float>::infinity();
    CHECK(!dnr::cameraFor(cam, view));
}

void providers() {
    CHECK(fsr::versionChoice(3) == 3 && fsr::versionChoice(4) == 4);
    CHECK(!fsr::versionChoice(3.1) && !fsr::versionChoice(std::numeric_limits<double>::quiet_NaN()));
    constexpr uint64_t ids[]{0, 164, 385, 918, 18};
    const char *labels[]{"3.1.6", nullptr, "4.1.2", "3.1.6", "30.1.6"};
    CHECK(fsr::providerId(3, ids, labels, 5) == 918);
    CHECK(fsr::providerId(4, ids, labels, 5) == 385);
    CHECK(fsr::providerId(0, ids, labels, 5) == 0);
    CHECK(fsr::providerId(3, ids, labels, 3) == 0);
    CHECK(!fsr::matchesVersion("3", 3) && !fsr::matchesVersion("3.", 3) && !fsr::matchesVersion("30.1", 3));
    fsr::Setup setup{12, 1920, 1080, 2, 3};
    fsr::Ready ready{12, 19, 1280, 720, 8, 0, "4.1.2"};
    CHECK(!fsr::usable(ready, setup));
    setup.version = 4;
    CHECK(fsr::usable(ready, setup));
    setup.version = 0;
    CHECK(fsr::usable(ready, setup));
}

void fences() {
    unsigned orders = 0;
    auto wait = [&](uint32_t generation, uint64_t frame) {
        CHECK(frame == 42 && generation == 7);
        return ++orders == 2;
    };
    dnr::FrameRead read{3,42,7};
    dnr::FgDone reply{};
    reply.frame = 42; reply.backend = 2; reply.signalled = 1;
    CHECK(!read.finish(reply, wait) && !orders);
    reply.backend = 3; reply.frame = 41;
    CHECK(!read.finish(reply, wait) && !orders);
    reply.frame = 42;
    CHECK(read.acknowledge(reply) && read.queued);
    reply.frame = 43; // release already replied, the pending GPU wait is retained
    CHECK(!read.finish(reply, wait) && read.frame == 42);
    CHECK(read.finish(reply, wait) && !read.frame && orders == 2);
    CHECK(read.finish(reply, wait) && orders == 2);
    read = {3,43,7}; reply.signalled = 0;
    CHECK(read.finish(reply, wait) && !read.frame && orders == 2);
    CHECK(!fsr::completed(UINT64_MAX, 8) && !fsr::completed(7, 8) && fsr::completed(8, 8));
    fsr::Setup setup{12, 1920, 1080, 2};
    fsr::Ready ready{12, 19, 1280, 720, 8};
    CHECK(fsr::usable(ready, setup));
    ready.height = 1081;
    CHECK(!fsr::usable(ready, setup));
    ready.height = 720;
    ready.id++;
    CHECK(!fsr::usable(ready, setup));
}
}

namespace antialiasing {
int LoadFsr(const MmlHost *, MmlMod *) { return 0; }
int LoadDlss(const MmlHost *, MmlMod *) { return 0; }
void UnloadFsr() {}
void UnloadDlss() {}
void ConfigureFsr(unsigned preset) { CHECK(!preset || !dlssActive); fsrActive = preset != 0; }
bool ConfigureDlss(bool selected, unsigned) {
    CHECK(!selected || !fsrActive);
    if (selected) ++ngxStarts;
    dlssActive = selected && accept;
    return !selected || accept;
}
Availability FsrStatus() { return fsrReply; }
Availability DlssStatus() { return dlssReply; }
}

int main() {
    controller();
    cameras();
    providers();
    fences();
    std::puts("Upscaler controller, temporal inputs and GPU ownership passed");
}
