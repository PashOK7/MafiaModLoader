// Offline callback harness. No game, game data, graphics API or device.
#include "mml/engine.h"
#include "present.h"
#include "tests/world.h"
#include "tests/collision.h"
#include "tests/saves.h"
#include "tests/render.h"
#include "tests/draw.h"
#include "tests/input.h"
#include "tests/file_reader.h"
extern "C" __declspec(dllimport) char lsByte(const char *name);
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

int main(int argc, char **argv) {
    const bool present = argc == 2 && !strcmp(argv[1], "--present");
    const bool world = argc == 2 && !strcmp(argv[1], "--world");
    if (world) scene::bindings.collision = &collision_test::binding;
    if (world && (!saved::bind() || !scene::bind() || !hud::bind() || !controls::bind())) return 9;
    mml_port::PresentSession adapter;
    int first = 0, second = 0;
    unsigned features = present ? MML_ENGINE_PRESENT : MML_ENGINE_MISSIONS | MML_ENGINE_PAUSE;
    constexpr char path[] = "Maps\\sample.bmp";
    if (world) {
        if (firstByte(path) != 'G' || lsByte(path) != 'G') return 14;
        features |= MML_ENGINE_FILES | MML_ENGINE_RENDER | MML_ENGINE_DEVICE | MML_ENGINE_LIFETIMES;
    }
    if (mml_engine_start(0, features) || mml_engine_start(1, MML_ENGINE_PAUSE) ||
        mml_engine_start(1, MML_ENGINE_PRESENT | MML_ENGINE_MISSIONS) ||
        (present ? (adapter.presented(&first, E_FAIL) || !adapter.presented(&first, S_OK))
                 : !mml_engine_start(MML_ENGINE_ABI, features)) || mml_engine_start(1, features)) return 1;
    int otherThread = -1;
    if (world && (firstByte(path) != 'M' || lsByte("maps/SAMPLE.BMP") != 'M')) return 15;
    std::thread([&] { otherThread = mml_engine_frame(1.0) | mml_engine_open("other") | mml_engine_actions() | mml_engine_draw() | mml_engine_stop(); }).join();
    if (otherThread || mml_engine_frame(-1.0) || mml_engine_frame(std::numeric_limits<double>::quiet_NaN()) ||
        mml_engine_tick(0.1) || mml_engine_close() || mml_engine_pause(1)) return 2;
    if (!world && (mml_engine_draw() || hud::bind() || controls::bind())) return 11;
    if (present) {
        if (mml_engine_open("fake") || adapter.presented(&first, E_FAIL) || adapter.presented(&second, S_OK)) return 3;
        std::thread([&] { otherThread = adapter.presented(&first, S_OK) || adapter.stop(); }).join();
        adapter.released(&second);
        if (otherThread || adapter.presented(&second, S_OK)) return 7;
        adapter.released(&first);
        if (!adapter.presented(&second, S_OK) || adapter.presented(&first, S_OK)) return 8;
    } else {
        if (mml_engine_open("") || !mml_engine_open("first") || mml_engine_open("two") || mml_engine_pause(1) ||
            !mml_engine_tick(0.016) || !mml_engine_pause(1) || mml_engine_pause(1) || mml_engine_tick(0.016) ||
            !mml_engine_frame(0.016) || !mml_engine_pause(0) || !mml_engine_close()) return 4;
        if (world) scene::second();
        if (!mml_engine_open("second") || !mml_engine_tick(0.016)) return 4;
    }
    if (world) {
        if (!raster::test()) return 18;
        if (scene::current.updates != 2 || scene::elbow.rotation[0] == 1) return 19;
        for (controls::step = 1; controls::step < 10; ++controls::step)
            if (!mml_engine_frame(0.010)) return 17;
    }
    auto stop = GetStdHandle(STD_INPUT_HANDLE);
    char *value = new char[16]{"pointer-check"};
    char *ptrs[] = {value, nullptr};
    struct Watched { void *type; int refs; } watched{nullptr, 1};
    std::printf("%p %p %p\n", static_cast<void *>(ptrs), static_cast<void *>(value), static_cast<void *>(&watched));
    std::fflush(stdout);
    bool paused = false;
    ULONGLONG end = GetTickCount64() + 120000;
    while (GetTickCount64() < end) {
        DWORD ready = 0;
        if (!PeekNamedPipe(stop, nullptr, 0, nullptr, &ready, nullptr)) break;
        if (ready) {
            char command = 0;
            DWORD got = 0;
            if (!ReadFile(stop, &command, 1, &got, nullptr) || !got || command == 'q') break;
            if (command == '!') {
                SetErrorMode(SEM_NOGPFAULTERRORBOX);
                const ULONG_PTR info[] = {0, reinterpret_cast<ULONG_PTR>(value)};
                RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 2, info);
                return 25;
            }
            if (!world) return 20;
            if (command == 'P') {
                paused = !paused;
                if (!mml_engine_pause(paused)) return 26;
            }
            else if (command == 'F') {
                if (!mml_engine_release(&watched) || !mml_engine_release(&watched)) return 28;
            }
            else if (command == 'L') scene::detached = !scene::detached;
            else if (command == 'R') { if (!raster::draw()) return 20; }
            else if (command == 'X') {
                if (!mml_engine_actor(&scene::cutscene, 0)) return 23;
                scene::cutscene.hp = 90;
                scene::cutscene.alive = true;
                if (!mml_engine_actor(&scene::cutscene, 1)) return 24;
            }
            else if (command == 'V') { if (!scene::landAndDrive()) return 22; }
            else if (!controls::filter(command)) return 21;
        }
        if (world && !saved::step()) return 27;
        if (present ? !adapter.presented(&second, S_OK) : (!mml_engine_frame(0.010) || (!paused && !mml_engine_tick(0.01)))) return 5;
        if (world && !hud::pass()) return 12;
        Sleep(10);
    }
    int ok = (present ? adapter.stop() : mml_engine_stop()) && !mml_engine_stop() &&
             !mml_engine_frame(0.1) && !mml_engine_start(1, features);
    delete[] value;
    if (world && (scene::cash != 174 || scene::hud != 50 || scene::current.hp != 75 ||
                  scene::oldPlayer.hp != 90 || scene::npc.hp != 0)) return 10;
    if (mml_engine_draw() || (world && hud::observed != 127)) return 13;
    if (world && (firstByte(path) != 'G' || lsByte(path) != 'G')) return 16;
    return ok ? 0 : 6;
}
