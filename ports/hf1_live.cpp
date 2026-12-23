#include "host.h"
#include "hf1_resolve.h"
#include "discovery/live.h"

namespace hf1 {
namespace {
using namespace discovery;

// Windows binds these imports before the renderer calls its factory. Require
// the exact sibling and the installed code in memory. Hf1-family x64 code
// has no base relocations in executable sections. An earlier detour must
// never become a pattern source or an unverified hook target.
void checkMapped(const std::string &root, const Image &p, HMODULE handle) {
    require(handle && !_wcsicmp(host::Wide(root + p.file).c_str(), host::Wide(host::ModulePath(handle)).c_str()),
            "unexpected loaded path for " + p.file);
    for (auto &s : p.sections) {
        if (!s.code || s.writable || s.start >= s.rawEnd) continue;
        Bytes bytes(s.rawEnd - s.start);
        require(host::MemRead(reinterpret_cast<uintptr_t>(handle) + s.start, bytes.data(), bytes.size()) &&
                !memcmp(bytes.data(), p.mapped.data() + s.start, bytes.size()),
                "loaded instructions differ in " + p.file);
    }
}

struct Runtime {
    Plan plan;
    std::string error;
    Runtime() {
        try {
            const auto path = host::ModulePath(nullptr);
            const auto root = path.substr(0, path.find_last_of("\\/") + 1);
            auto read = siblings(host::Wide(root));
            auto exe = path.substr(root.size());
            auto images = identify(Image::parse(exe, read(exe)), read);
            for (size_t j = 0; j < Roles; ++j) {
                auto mod = j ? GetModuleHandleA(images[j].file.c_str()) : GetModuleHandleW(nullptr);
                checkMapped(root, images[j], mod);
            }
            plan = inspect(images, read);
            if (plan.profile.is_null()) {
                error = plan.report.at("rejected").dump();
                return;
            }
            auto &modules = plan.identity.at("modules");
            const auto video = modules.at("video").get<std::string>();
            const auto player = Image::parse(video, read(video));
            require(player.fingerprint == plan.identity.at("images").at(video).get<std::string>(),
                    "video provider changed");
            checkMapped(root, player, GetModuleHandleA(video.c_str()));
            const auto stub = modules.at("audio").get<std::string>();
            const auto audio = Image::parse(stub, read(stub));
            auto handle = GetModuleHandleA(stub.c_str());
            checkMapped(root, audio, handle);
            require(audio.fingerprint == plan.identity.at("images").at(stub).get<std::string>(),
                    "audio provider changed");
            // Native forwarding leaves the decoder in the game's hands.
            if (plan.nativeMusic) {
                for (auto name : {"libogg64.dll", "libvorbis64.dll", "libvorbisfile64.dll"}) {
                    auto image = Image::parse(name, read(name));
                    require(image.fingerprint == plan.identity.at("images").at(name).get<std::string>(),
                            "changed native Vorbis dependency");
                    checkMapped(root, image, GetModuleHandleA(name));
                }
                const auto codec = GetModuleHandleW(L"libvorbisfile64.dll");
                for (auto name : vorbis) {
                    auto fn = GetProcAddress(codec, name);
                    require(fn && GetProcAddress(handle, name) == fn, "unverified native Vorbis provider");
                }
            }
            live = {images[Scene].file, images[Archive].file, images[Controller].file,
                    plan.identity.at("save_dir").get<std::string>(), true};
        } catch (const std::exception &e) {
            error = e.what();
        } catch (...) {
            error = "unable to inspect engine";
        }
    }
};
const Runtime &runtime() {
    static const Runtime instance;
    return instance;
}
} // namespace

const Plan *bindings() {
    auto &r = runtime();
    return r.error.empty() ? &r.plan : nullptr;
}

std::string rejection() { return runtime().error; }
} // namespace hf1
