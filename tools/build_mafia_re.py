"""Build the reviewed upstream x86 tree with opt-in MML callbacks, offline.

The local clone and retail games are never patched. Source units generated
under build/ replace the originals for this build only. No source or asset is
downloaded. CMake must use a current Windows SDK resource compiler.
"""
import argparse
import collections
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "re/ext/mafia-re"
REVISION = "14886ebaaf749c2330ed6742c48dbcf425942357"
OUT = ROOT / "build/mafia-re-embedded"
SYMBOLS = ROOT / "build/mafia-re-symbols"
PORT = ROOT / "build/ports-Win32"
PORTS = ROOT / "ports"
CALLS = {"bind_bullets": 1, "bullet_shape": 1, "bullet_ray": 1,
         "body_update": 1, "bind_body_collision": 1, "bind_support": 1, "car_support": 1, "bind_animals": 1, "dog_ai": 1, "dog_hit": 1,
         "bind_transport": 1, "shot_begin": 2, "shot_end": 2, "occupant": 3,
         "car": 4, "bind_entry": 1, "bind_road": 1, "drop": 7, "bind_drops": 1, "exhaust": 1, "bind_surface": 1, "bind_groups": 1, "bind_views": 1, "start": 1, "frame": 4, "open": 1, "tick": 1, "pause": 3, "close": 2, "stop": 2,
         "bind_menus": 1, "bind_saves": 1, "save_event": 3, "vehicle": 1,
         "move_begin": 2, "move_end": 2, "contact": 1,
         "bind_recovery": 1, "walker_begin": 1, "walker_end": 1, "walker_step": 1,
         "bind_anims": 1, "bind_pedestrians": 1, "ped_hit": 2, "kinematic": 2, "bind_use": 1, "pick": 1, "bind_orders": 1, "bind_navigation": 1, "bind_scripts": 1, "debug_name": 1, "debug_params": 1, "debug_execute": 1,
         "load_begin": 2, "load_find": 2, "load_end": 2, "bind_hud": 1, "text": 2, "hide_hud": 1,
         "bind_world": 1, "bind_draw": 1, "draw": 1, "bind_input": 1, "actions": 1, "actor": 2, "human_hit": 2, "effect": 2}
TIMERS = {"Main.cpp": "time", "ui/g_menu.cpp": "time", "ui/g_loadsave.cpp": "delta", "ui/multiloop.cpp": "time"}
GRAPHICS = {"particle": 2, "shadow_active": 7, "view_active": 2, "device": 4, "group_begin": 4, "group_end": 4, "skin_copy": 1, "present": 1, "render": 5, "vertex_fog": 1, "sector": 1, "keys": 2, "mouse": 2, "stop": 1, "release": 4}
LS3DF = ("ls3df/IGraph/IGraph.cpp", "ls3df/I3D/I3d_scene.cpp", "ls3df/I3D/render/render.cpp",
         "ls3df/I3D/frames/I3d_frame.cpp", "ls3df/I3D/mesh/I3d_mesh.cpp", "ls3df/IGraph/IShow.cpp", "ls3df/I3D/render/T_l.cpp",
         "ls3df/I3D/visuals/I3d_object.cpp",
         "ls3df/I3D/visuals/I3d_lit_object.cpp",
         "ls3df/I3D/visuals/I3d_billboard.cpp",
         "ls3df/I3D/visuals/I3d_shadow.cpp",
         "ls3df/I3D/visuals/I3d_singlemesh.cpp", "ls3df/I3D/frames/I3d_portal.cpp",
         "ls3df/I3D/visuals/I3d_particle.cpp", "ls3df/I3D/visuals/I3d_morph.cpp")
LS_HEADERS = ("I3D/frames/I3d_light.h", "I3D/visuals/I3d_billboard.h", "I3D/visuals/I3d_particle.h")
UNITS = (*LS_HEADERS, "collision/g_colls.h", "ui/g_loadsave.h", "ui/g_m_func.cpp", "ui/g_textdb.cpp", "mission/m_cache.cpp", "WinMain.cpp", "mission/Mission.cpp", "input/controls.cpp", "actors/C_actor.cpp", "actors/C_human.cpp", "actors/C_player.cpp", "ai/C_person_traffic.cpp",
         "mission/C_program.h", "mission/C_program.cpp", "ai/C_sledovacka.h", "ai/jp_ai_entity.h",
         "actors/C_drop_in_weapon.cpp", "tools.cpp", "mission/game.cpp", "vehicles/C_car.cpp",
         "vehicles/C_railway.cpp", "vehicles/C_trf_c.cpp", "actors/C_dog.h", "actors/C_dog.cpp",
         "vehicles/C_Vehicle_kernel.cpp", *TIMERS, *LS3DF)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def run(args, **kwargs):
    subprocess.run([str(x) for x in args], check=True, **kwargs)


def source_revision():
    def git(*args):
        return subprocess.check_output(["git", "-C", str(SOURCE), *args]).decode().strip()

    if git("rev-parse", "HEAD") != REVISION or git("status", "--porcelain", "--untracked-files=no"):
        raise ValueError("need a clean Mafia-RE checkout at " + REVISION)
    for row in git("submodule", "status").splitlines():
        if row.startswith(("-", "+", "U")) and "msvc900_sp1" not in row:
            raise ValueError("initialize pinned VC6 and DirectX dependencies: " + row)


def instrument(name, text):
    """Fail on ambiguous sites. Preserve the local file's bytes and line endings."""
    if name not in UNITS:
        raise ValueError(name)

    def change(before, after):
        nonlocal text
        if text.count(before) != 1:
            raise ValueError(f"expected a single site in {name}: {before!r}")
        text = text.replace(before, after, 1)

    if name == LS_HEADERS[0]:
        marker = "    virtual void __stdcall SetCone(float inner, float outer);"
        change(marker, marker + "\n    float MmlPower() const { return power; }"
               "\n    const S_vector &MmlColor() const { return diffuse; }"
               "\n    void MmlCone(float *to) const { to[0] = cone_in; to[1] = cone_out; }")
        return text
    if name == LS_HEADERS[1]:
        marker = "    void SetIntensity(float f)"
        change(marker, "    int MmlGlowCount() const { return glows.size(); }\n" + marker)
        return text
    if name == LS_HEADERS[2]:
        marker = "    I3D_part_element_base();\n\npublic:"
        change(marker, marker + "\n    virtual void __stdcall Update();\n"
               "    virtual LS3D_RESULT __stdcall LinkTo(I3D_frame *frame, uint flags);")
        return text
    if name == "collision/g_colls.h":
        marker = "class g_collision\n{\npublic:"
        change(marker, marker + "\n    friend struct MmlCollisionOffsets;")
        return text
    if name == "ui/g_loadsave.h":
        marker = "    uint SaveGameGetSelectedNumber() const"
        change(marker, "    void MmlSlot(uint slot) { savegame.number = slot; }\n"
               "    void MmlProgress(uint &race, uint &steal, uint &cars, uint &level, uint (&out)[25]) const {\n"
               "        race = race_cars; steal = steal_cars; cars = freeride_cars; level = freeride_enabled;\n"
               "        for (uint i = 0; i < MAX_GARAGE_CARS; ++i) out[i] = garage[i].car;\n    }\n"
               "    void MmlResumeSaving() { skip_save = false; }\n"
               "    const G_SaveGame_FileHead *MmlSaveEntry(uint i) const { return i < savegames.size() ? &savegames[i] : NULL; }\n"
               "    const G_Profile_FileHead *MmlProfileEntry(uint i) const { return i < profiles.size() ? &profiles[i] : NULL; }\n" + marker)
        return text
    if name == "ui/g_m_func.cpp":
        return text + "\n" + (PORTS / "mafia-re-menus.in").read_text(encoding="ascii")
    if name in LS3DF:
        if name == LS3DF[13]:
            # Override inherited slots for particle classes only, just as
            # the reviewed binary adapter does for the corresponding tables.
            text = '#include "mml/engine_effects.h"\n' + text + """
void __stdcall I3D_part_element_base::Update() {
    mml_engine_particle(this, GetVisualType() == I3D_VISUAL_PART_ELEMENT ? 2 : 1);
    I3D_billboard::Update();
}
LS3D_RESULT __stdcall I3D_part_element_base::LinkTo(I3D_frame *frame, uint flags) {
    if (!frame || !GetParent()) mml_engine_particle(this, 0);
    return I3D_billboard::LinkTo(frame, flags);
}
"""
        if name in (*LS3DF[7:10], LS3DF[11], *LS3DF[13:15]):
            # Distance is also used for fade after LOD selection. Override the local
            # at the six call sites, leaving the ordinary camera unchanged.
            lod = "    int lod_index = GetObjectLOD(this, dist_2);"
            change(lod, "    if (mml_engine_shadow_active()) dist_2 = 0;\n" + lod)
            text = '#include "mml/engine_views.h"\n' + text
        if name == LS3DF[0]:
            text += """
#include "mml/engine_views.h"
void __cdecl mmlShadowCache(MmlEngineShadow *s)
{
    void *props[] = {
        &m_CurrCullState, &m_CullMode, &m_CurrFogState, &m_CurrFogType, &m_CurrFogEnd, &m_CurrFogStart,
        &m_CurrFogColor, &m_CurrClipState, &m_CurrAlphaState, &m_CurrBlendState, &m_CurrColorOp,
        &m_CurrAlphaOp, &m_CurrColorOp1, &m_CurrColorOp2, &m_CurrZBias, &m_CurrZCompare, &m_CurrAddressU,
        &m_CurrAddressV, &m_CurrVertexFormat
    };
    typedef char Checked[(sizeof props == sizeof s->props && sizeof m_D3DViewPort8 == 24) ? 1 : -1];
    memcpy(s->props, props, sizeof props);
    s->viewport = &m_D3DViewPort8;
}
"""
            text = '#include "mml/engine_input.h"\n' + text
            init = "IGraph::IGraph()"
            change(init, (PORTS / "mafia-re-d3d8.in").read_text(encoding="ascii") + "\n" + init)
            original = "    m_pD3D8 = Direct3DCreate8(D3D_SDK_VERSION);"
            change(original, "    m_pD3D8 = MmlFactory();\n    if (!m_pD3D8) " + original.strip())
            # Read and filter before ReadKey/ReadKeys. The lost-device path
            # also publishes a cleared state, so held keys cannot stick.
            for site in ("            memset(m_KeyboardData, 0, sizeof(m_KeyboardData));\n            return I3D_OK;",
                         "    return I3D_OK;\n}\n\n// Takes the oldest character"):
                change(site, site.replace("return I3D_OK;", "mml_engine_keys(m_KeyboardData);\n" +
                                         ("            " if "memset" in site else "    ") + "return I3D_OK;"))
            # The inactive window can fail a device read. Filter the cleared
            # sample on that path as well, before GM_Menu::Tick sees it.
            site = "            memset(&m_MouseData, 0, sizeof(m_MouseData));"
            change(site, site + "\n            mml_engine_mouse(&m_MouseData);")
            site = "        m_MouseData.rgbButtons[1] = b;\n    }\n    return I3D_OK;"
            change(site, site.replace("return I3D_OK;", "mml_engine_mouse(&m_MouseData);\n    return I3D_OK;"))
            # WM_CLOSE exits through the engine CRT and never returns to WinMain.
            close_window = "    case WM_CLOSE:\n        pGlobalIGraph->Close();\n        exit(0);"
            change(close_window, close_window.replace("        pGlobalIGraph", "        mml_engine_stop();\n        pGlobalIGraph"))
            # A hidden-at-creation window can be shown at the bottom without
            # activating LS3D. A user click still activates it normally.
            site = "    m_InitDesc = *desc;\n    Close();"
            change(site, site + """
    STARTUPINFOA mmlStart;
    GetStartupInfoA(&mmlStart);
    bool mmlBackground = (mmlStart.dwFlags & STARTF_USESHOWWINDOW) &&
        mmlStart.wShowWindow == SW_SHOWNOACTIVATE;
    if (mmlBackground) {
        m_InitDesc.flags &= ~(IGRAPH_SLEEP | IGRAPH_FULLSCREEN);
        m_InitDesc.flags |= IGRAPH_CHILD_WINDOW;
    }""")
            change('0, "LS3D", "LS3D engine", WS_POPUP | WS_VISIBLE | WS_CAPTION',
                   '0, "LS3D", "LS3D engine", WS_POPUP | (mmlBackground ? 0 : WS_VISIBLE) | WS_CAPTION')
            change("    SetFocus(m_MainHWnd);", """    if (mmlBackground) {
        SetWindowPos(m_MainHWnd, HWND_BOTTOM, 0, 0, 0, 0,
            SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else SetFocus(m_MainHWnd);""")
            change("    if (m_MouseMode == MOUSEMODE_CURSOR)\n        SetCursorPos(",
                   "    if (m_MouseMode == MOUSEMODE_CURSOR && GetForegroundWindow() == m_MainHWnd)\n        SetCursorPos(")
            # Present can return DEVICELOST transiently. A successful poll
            # means that the existing device is usable again. Reset only
            # on DEVICENOTRESET. Never spin on an unrelated driver error.
            poll = "        } while (hr != D3DERR_DEVICENOTRESET);"
            change(poll, """        } while (hr == D3DERR_DEVICELOST);
        if (hr != D3DERR_DEVICENOTRESET) {
            dbgPrintf("MML: cooperative level after device loss %08x", hr);
            return;
        }""")
            created = "        DX_ERROR(hr, 2547);\n        return I3DERR_GENERIC;\n    }"
            change(created, created + "\n    mml_engine_device(MML_DEVICE_ATTACH, m_pD3DDevice8, mmlBorrow ? mmlBorrow(m_pD3DDevice8) : 0, 1);")
            close = "        m_pD3DDevice8->Release();"
            change(close, "        mml_engine_device(MML_DEVICE_DETACH, m_pD3DDevice8, 0, 1);\n" + close)
            show = "    HRESULT hr = m_pD3DDevice8->Present(NULL, NULL, NULL, NULL);"
            change(show, "    HRESULT hr = mml_engine_present(m_pD3DDevice8, mmlNativePresent, m_pD3DDevice8);")
            reset = "        hr = m_pD3DDevice8->Reset(&m_D3DPresentParams);"
            change(reset, "        mml_engine_device(MML_DEVICE_RESETTING, m_pD3DDevice8, 0, 1);\n" +
                   reset + "\n        mml_engine_device(MML_DEVICE_RESTORED, m_pD3DDevice8, 0, SUCCEEDED(hr));")
        elif name == LS3DF[1]:
            sector = "I3D_sector *I3D_scene::GetSector(const S_vector &pos, I3D_sector *hint) const\n{"
            change(sector, sector + "\n    if (void *room = mml_engine_sector(this, &pos)) return (I3D_sector *)room;")
            text = '#include "mml/engine_camera.h"\n' + text + "\n" + (PORTS / "mafia-re-camera.in").read_text(encoding="ascii")
            change("    return pI3DDriver->Render(this);",
                   "    int begun = mml_engine_render(MML_RENDER_BEGIN, this, m_pD3DDevice8, -1);\n"
                   "    LS3D_RESULT result = pI3DDriver->Render(this);\n"
                   "    if (begun) mml_engine_render(MML_RENDER_END, this, m_pD3DDevice8, -1);\n"
                   "    return result;")
        elif name == LS3DF[3]:
            release = "int I3D_frame::Release()\n{"
            change(release, release + "\n    if (m_RefCount == 1) mml_engine_release(this);")
            destroy = "I3D_frame::~I3D_frame()\n{"
            change(destroy, destroy + "\n    mml_engine_release(this);")
        elif name == LS3DF[4]:
            release = "int I3D_mesh_object::Release()\n{"
            change(release, release + "\n    if (ref == 1) mml_engine_release(this);")
            release = "int I3D_mesh_level::Release()\n{"
            change(release, release + "\n    if (ref == 1) mml_engine_release(this);")
        elif name in LS3DF[7:11]:
            kind = LS3DF.index(name) - 6
            title, arg = (("I3D_object", "h"), ("I3D_lit_object", "help"),
                          ("I3D_billboard", "h"), ("ShadowVisual", "help"))[kind - 1]
            marker = f"void {title}::m_RenderFGroup(RENDER_FG_HELP_STRUCT *{arg})\n{{"
            change(marker, marker +
                   f"\n    const int mmlAction = mml_engine_group_begin({kind}, this, {arg});\n"
                   "    if (mmlAction == MML_GROUP_SKIP) return;\n"
                   "    struct MmlScope { int active; ~MmlScope() { if (active) mml_engine_group_end(); } };\n"
                   "    MmlScope mmlScope; mmlScope.active = mmlAction == MML_GROUP_OBSERVE;")
        elif name == LS3DF[11]:
            marker = "void I3D_singlemesh::UpdateVBPos(uchar *dst, uint stride, int lod_index)\n{"
            body = text[text.index(marker):]
            original = body[:body.index("\n}") + 2]
            change(original, original[:-2] + "\n    mml_engine_skin_copy(this, dst, stride, lod_index);\n}")
        elif name == LS3DF[12]:
            text = '#include "mml/engine_views.h"\n' + text
            last = "    CTP_VFds[4] = pl.d;"
            change(last, last + """
    if (flags != SCTF_BACKDROP && flags != SCTF_NEAR && mml_engine_shadow_active()) {
        memcpy(CTP_VFnormals, pCurrentCamera->VFnormals, 60);
        memcpy(CTP_VFds, pCurrentCamera->VFds, 20);
    }""")
        elif name == LS3DF[6]:
            fog = "void FogProcess(uchar *dst, float *src, uint stride, uint count, I3D_light *light, int mode)\n{"
            change(fog, fog + "\n    if (light && mml_engine_vertex_fog(dst, stride, count, mode)) return;")
        elif name == LS3DF[5]:
            # Keep reads inside rw_data cooperative on shutdown. The ID is only
            # used for thread creation and reset. Zero signals a pending close,
            # even if it races the worker's first wait.
            wake = "        if (show->m_NotifyCount >= OGG_NOTIFY_COUNT) {"
            change(wake, "        if (!*(volatile DWORD *)&show->m_ThreadID) return 0;\n" + wake)
            change("        TerminateThread(m_Thread, 0);",
                   "        if (m_Thread) {\n"
                   "            InterlockedExchange((LONG *)&m_ThreadID, 0);\n"
                   "            SetEvent(m_Event);\n"
                   "            if (WaitForSingleObject(m_Thread, INFINITE) != WAIT_OBJECT_0) return;\n"
                   "            CloseHandle(m_Thread);\n"
                   "        }")
        elif name == LS3DF[2]:
            text = ('#include "mml/engine_views.h"\n'
                    "unsigned mmlMainAudio, mmlSkippedAudio;\n"
                    "static int mmlUpdateAudio() {\n"
                    "    if (mml_engine_view_active()) { ++mmlSkippedAudio; return 0; }\n"
                    "    ++mmlMainAudio; return 1;\n}\n" + text)
            change("    if (!renderCB) {\n        uint time = timeGetTime();",
                   "    if (!renderCB && mmlUpdateAudio()) {\n        uint time = timeGetTime();")
            lens = "    case I3D_VISUAL_LENSF: {"
            change(lens, lens + "\n        if (mml_engine_view_active()) break;")
            stage = "            scene->callback(SCN_CALLBACK_POST_SCENE, 0, 0);"
            change(stage, "            mml_engine_render(MML_RENDER_WORLD, scene, m_pD3DDevice8, -1);\n" + stage)
            ui = "            scene->callback(SCN_CALLBACK_POST_RENDER, 0, 0);"
            change(ui, "            int drawing = mml_engine_render(MML_RENDER_UI_BEGIN, scene, m_pD3DDevice8, -1);\n" +
                   ui + "\n            if (drawing) mml_engine_render(MML_RENDER_UI_END, scene, m_pD3DDevice8, -1);")
        return '#include "mml/engine_surface.h"\n' + text

    if name in ("ai/C_sledovacka.h", "ai/jp_ai_entity.h"):
        marker = "class C_sledovacka\n{" if name.endswith("C_sledovacka.h") else "class C_entity : public C_human, public C_program\n{"
        change(marker, marker + "\n    friend struct MmlSourceOrders;")
        return text
    if name == "mission/C_program.h":
        marker = "class C_program\n{"
        change(marker, marker + "\n    friend struct MmlSourceProgram;")
        return text
    if name == "mission/C_program.cpp":
        text = '#include "mml/engine_load.h"\n' + text
        marker = "bool C_program::SaveGameLoad(void **buf)\n{"
        change(marker, """static void *__stdcall mmlScriptFind(void *scene, const char *name, unsigned flags) {
    return ((I3D_scene *)scene)->FindFrame(name, flags);
}
struct MmlProgramLookup {
    void *batch;
    explicit MmlProgramLookup(I3D_scene *s) : batch(mml_engine_load_begin(s, ENUMF_ALL)) {}
    ~MmlProgramLookup() { mml_engine_load_end(batch); }
};
""" + marker)
        marker = "        frame_regs = new I3D_frame *[num_frame_regs];\n        for (i = 0; i < num_frame_regs; i++)"
        change(marker, "        MmlProgramLookup lookup(act_mission->GetScene());\n" + marker)
        change("act_mission->GetScene()->FindFrame((const char *)*buf, ENUMF_ALL);",
               "(I3D_frame *)mml_engine_load_find(lookup.batch, act_mission->GetScene(), "
               "(const char *)*buf, ENUMF_ALL, mmlScriptFind);")
        decl = "int C_program::DecodeInstruction(char *line, int &len)\n{"
        change(decl, decl + "\n    if (mml_engine_debug_name(line, &len)) return MML_ENGINE_DEBUG_TEXT;")
        decl = "bool C_program::DecodeParams(char *params, S_instruction &ins)\n{"
        change(decl, decl + "\n    if (ins.command == MML_ENGINE_DEBUG_TEXT) "
               "return mml_engine_debug_params(params, &ins.params) != 0;")
        dispatch = "    switch (instructions[cur_command].command)\n    {\n    case CMD_END:"
        change(dispatch, dispatch.replace("    case CMD_END:", "    case MML_ENGINE_DEBUG_TEXT:\n"
               "        mml_engine_debug_execute(this);\n        NextCommand(NULL);\n        return;\n    case CMD_END:"))
        return ('#include "mml/engine_scripts.h"\n' + text + "\n" +
                (PORTS / "mafia-re-scripts.in").read_text(encoding="ascii"))
    if name == "vehicles/C_Vehicle_kernel.cpp":
        text = '#include "mml/engine_effects.h"\n' + text
        change("        UpdateExhaustParticles(time);",
               "        if (!mml_engine_exhaust(this, time)) UpdateExhaustParticles(time);")
        entry = "bool C_Vehicle::Engine(float dt, float force_f, float force_r)\n{"
        change(entry, entry + "\n    if (mml_engine_vehicle(this, dt)) return true;")
        for time in ("dt", "step"):
            call = f"Move({time}, drag, downforce_front, downforce_rear, force_f, force_r)"
            change(call + ";", "{ int record = mml_engine_move_begin(this, " + time + "); "
                   "bool solved = " + call + "; if (record) mml_engine_move_end(this, solved); }")
        text = '#include "mml/engine_telemetry.h"\n' + text
    if name == "actors/C_dog.h":
        marker = "class C_dog : public C_actor\n{\npublic:"
        change(marker, marker + "\n    friend struct MmlAnimalOffsets;")
        return text
    if name == "actors/C_dog.cpp":
        ai = "void C_dog::AI(uint time)\n{"
        change(ai, ai + "\n    if (mml_engine_dog_ai(this, time)) return;")
        hit = ("bool C_dog::Hit(int type, const S_vector &v1, const S_vector &v2, const S_vector &v3, "
               "float f, C_actor *act, uint u,\n    I3D_frame *frm)\n{")
        change(hit, hit + "\n    const float mmlBefore = energy;")
        end = "    return true;\n}\n\n// FUNCTION: GAME 0x435660\nvoid C_dog::Death()"
        change(end, "    mml_engine_dog_hit(this, type, mmlBefore, f, act, &v2, &v1);\n" + end)
        return '#include "mml/engine_animals.h"\n' + text
    if name == "vehicles/C_trf_c.cpp":
        hit = "void C_traffic_car::DostalJsemRanuKachlou(C_car *car, I3D_frame *frm)\n{"
        change(hit, hit + "\n    mml_engine_occupant(MML_ENGINE_TRAFFIC_HIT, car, frm, NULL);")
        return '#include "mml/engine_transport.h"\n' + text
    if name == "vehicles/C_car.cpp":
        text = '#include "mml/engine_road.h"\n' + text
        start = "bool C_car::IsCarUsable(uint flags)\n{"
        change(start, start + "\n    const uint support = mml_engine_car_support(this, flags);")
        # No writes to the solver. Include the provider only in the two
        # wheel-availability queries, never in the native damage checks.
        mask = "i < 32 && (support & (1u << i)) && !(wheels[i]->flags & WHEELF_DROPPED_OUT)"
        change("            if (wheels[i]->flags & WHEELF_COLLISION)\n                count++;",
               f"            if ((wheels[i]->flags & WHEELF_COLLISION) || ({mask}))\n                count++;")
        side = "            uint f = wheels[i]->flags;\n            if ((f & WHEELF_COLLISION)"
        change(side, side.replace("\n", f"\n            if ({mask}) f |= WHEELF_COLLISION;\n"))
    if name in ("vehicles/C_car.cpp", "vehicles/C_railway.cpp"):
        text = '#include "mml/engine_transport.h"\n' + text
        if name == "vehicles/C_railway.cpp":
            kind = "MML_ENGINE_RAIL_HIT"
            hit = ("bool C_railway::Hit(int type, const S_vector &v1, const S_vector &v2, const S_vector &v3, float f, C_actor *act,\n"
                   "    uint u, I3D_frame *frm)\n{")
            kill = "void S_rail_human::Kill(C_railway *tram)\n{"
            change(kill, kill + "\n    mml_engine_occupant(MML_ENGINE_RAIL_HIT, tram, this, NULL);")
        else:
            kind = "MML_ENGINE_TRAFFIC_HIT"
            hit = ("bool C_car::Hit(int type, const S_vector &v1, const S_vector &v2, const S_vector &v3, float f, C_actor *act, uint u,\n"
                   "    I3D_frame *frm)\n{")
        change(hit, hit + f"\n    MmlTransportScope mmlResponse({kind}, this, type, &v1, &v2, f, act);")
        if name == "vehicles/C_railway.cpp":
            return text
    if name in ("mission/game.cpp", "vehicles/C_car.cpp"):
        listener = (PORTS / "mafia-re-effect.in").read_text() + "\n"
        if name == "mission/game.cpp":
            text = '#include "mml/engine_bullets.h"\n' + text
            cast = "gifCollision.TestLineHDynamic(old_pos, delta, &hit_pos, &hit_normal, DYNCOLLF_LOWER);"
            change("        tDynamicCollObject *hit = " + cast, """        MmlEngineBulletEnd finish;
        tDynamicCollObject *hit = (tDynamicCollObject *)mml_engine_bullet_ray(this, i, (const float *)&old_pos,
            (const float *)&delta, (float *)&hit_pos, (float *)&hit_normal, &finish);
        if (finish.distance_squared >= 0.0f)
        {
            new_pos = *(S_vector *)finish.point;
            len2 = finish.distance_squared;
        }
        else if (finish.distance_squared < -1.0f)
            hit = """ + cast)
            change("bool can = !end || (new_pos - hit_pos).Magnitude2() > 1.0f;",
                   "bool external = mml_engine_bullet_shape(actor) != 0;\n"
                   "                        bool can = external || !end || (new_pos - hit_pos).Magnitude2() > 1.0f;")
            change("int bone = ((C_human *)actor)->TestShotCollision(old_pos, delta,",
                   "int bone = external ? 1 : ((C_human *)actor)->TestShotCollision(old_pos, delta,")
            shot = ("bool C_game::NewShoot(C_actor *actor, S_vector pos, S_vector dir, float power, int particle, "
                    "I3D_frame *frm,\n    int count)\n{")
            change(shot, listener + shot +
                   "\n    MmlAfterEffect mmlShot(MML_EFFECT_SHOT, actor, &pos, &dir, power, 0, count);")
            boom = ("void C_game::NewExplosion(C_actor *actor, S_vector &pos, float range, float power, bool damage, "
                    "bool big, bool smoke,\n    int sound)\n{")
            change(boom, boom +
                   "\n    MmlAfterEffect mmlBoom(MML_EFFECT_EXPLOSION, actor, &pos, NULL, power, range, 0);")
        else:
            text = '#include "mml/engine_telemetry.h"\n' + text
            signature = ("void C_car::Was_Collision(const void *context, const S_vector &impulse, "
                         "const S_vector &v2, const S_vector &point,\n"
                         "    float f, const S_vector &rel_vel, const void *other_actor, const void *other_coll, bool b)\n{")
            change(signature, """struct MmlContact {
    void *car, *other;
    const void *impulse, *point, *primitive;
    MmlContact(const void *c, const void *o, const void *j, const void *p, const void *s)
        : car((void *)c), other((void *)o), impulse(j), point(p), primitive(s) {}
    ~MmlContact() { mml_engine_contact(car, impulse, point, other, primitive); }
};
""" + signature + "\n    MmlContact mmlHit(context, other_actor, &impulse, &point, other_coll);")
            car = "bool C_car::CarExplosion(uint unused)\n{"
            change(car, listener + car +
                   "\n    MmlAfterEffect mmlCar(MML_EFFECT_CAR_EXPLODED, this, NULL, NULL, 0, 0, 0);")
        return '#include "mml/engine_combat.h"\n' + text
    if name == "ai/C_person_traffic.cpp":
        hit = ("void C_traffic_element::Hit(int type, const S_vector &hit_dir, uint part, "
               "C_actor *act, float hit_damage)\n{")
        change(hit, hit.replace("&hit_dir", "&sourceDir") + "\n    " +
               (PORTS / "mafia-re-ped-hit.in").read_text().strip())
        for body, operation in (("void C_traffic_element::Tick(uint time)", "MML_WALKER_TICK, this"),
                                ("bool C_don_ocas::IsPossibleColl(", "MML_WALKER_SWEEP, NULL"),
                                ("bool C_don_ocas::Collision(", "MML_WALKER_CONTACT, frm")):
            start = text.index(body)
            marker = text[start:text.index("\n{", start) + 2]
            change(marker, marker + "\n    MmlWalkerScope mmlScope(" + operation + ");")
        step = "gifCollision.TestSphereB(anim_pos + S_vector(0.0f, 0.6f, 0.0f), mv,"
        if text.count(step) != 2:
            raise ValueError("unexpected pedestrian track sweeps")
        text = text.replace(step, step.replace("gifCollision.TestSphereB", "mmlWalkerStep"))
        anchor = "bool C_don_ocas::IsPossibleColl("
        change(anchor, (PORTS / "mafia-re-walkers.in").read_text(encoding="ascii") + "\n" + anchor)
        return '#include "mml/engine_recovery.h"\n#include "mml/engine_pedestrians.h"\n' + text
    if name == "tools.cpp":
        text = '#include "mml/engine_road.h"\n' + text
        append_item = "                items.push_back(objects[i]->item);"
        change(append_item,
               "                if (objects[i]->item.id == 1 && objects[i]->item.ammo_loaded == USING_ACTION_GET_IN_AS_DRIVER &&\n"
               "                    mml_engine_car(MML_ENGINE_CAR_CHOICE, objects[i], objects[i]->actor, 0, 0)) continue;\n" + append_item)
        erase = "void C_using_object::DelObject(S_using_object *obj)\n{"
        clear = "void C_using_object::ClearObjects()\n{"
        restored = "            act_mission->GetGame()->GetUsingObject().AddObject(obj);"
        change(erase, erase + "\n    if (obj) mml_engine_drop(MML_ENGINE_DROP_ERASE, obj, 0);")
        change(clear, clear + "\n    mml_engine_drop(MML_ENGINE_DROP_CLEAR, NULL, 0);")
        change(restored, restored + "\n            mml_engine_drop(MML_ENGINE_DROP_RESTORED, obj, 0);")
        return '#include "mml/engine_use.h"\n' + text
    if name == "actors/C_drop_in_weapon.cpp":
        start = "void C_drop_in_weapon::ChangeState()\n{"
        end = "            frame = NULL;\n        }\n        break;\n    }\n}"
        settled = "            act_mission->GetGame()->GetUsingObject().AddObject(obj);"
        flight = "        act_mission->GetGame()->GetUsingObject().AddObject(&using_object);"
        change(start, start + "\n    unsigned previous = mml_engine_drop(MML_ENGINE_DROP_BEGIN, this, 0);")
        change(end, end[:-1] + "    mml_engine_drop(MML_ENGINE_DROP_END, NULL, previous);\n}")
        change(settled, settled + "\n            mml_engine_drop(MML_ENGINE_DROP_SETTLED, obj, 0);")
        change(flight, flight + "\n        mml_engine_drop(MML_ENGINE_DROP_FLIGHT, &using_object, 0);")
        return '#include "mml/engine_use.h"\n' + text
    if name == "actors/C_player.cpp":
        native = ("        uint result = GM_Menu::ExecuteMenu(new GM_ItemPickUp(&inventory, &inventories,"
                  " &items, &dropped, &picked), false,\n            true);")
        change(native, native + "\n        uint choice = result - PICKUP_ITEM_FIRST;"
               "\n        mml_engine_pick(choice < items.size() && result <= PICKUP_ITEM_LAST &&"
               " items[choice].id == PICKUP_TEXT ? items[choice].using_object : NULL);")
        return '#include "mml/engine_use.h"\n' + text
    if name == "actors/C_actor.cpp":
        start = "C_actor::~C_actor()\n{"
        change(start, start + "\n    mml_engine_actor(this, 0);")
        return '#include "mml/engine_combat.h"\n' + text
    if name == "actors/C_human.cpp":
        text = '#include "mml/engine_bullets.h"\n' + text
        refresh = "void C_human::UpdateDynColl()\n{"
        change(refresh, refresh + "\n    if (!alive && mml_engine_body_update(this)) return;")
        text = '#include "mml/engine_transport.h"\n' + text
        clone = "            act_mission->GetScene()->SetFrameSector(driver_model);"
        change(clone, clone + "\n            mml_engine_occupant(MML_ENGINE_TRAFFIC_HIT, car, model, driver_model);")
        text = '#include "mml/engine_road.h"\n' + text
        resolved = "            C_car *c2 = C_traffic_car::SebraliMiKaaaruSvine(vehicle);"
        change(resolved, resolved + "\n            if (c2 && mml_engine_car(MML_ENGINE_CAR_RESOLVED, this, c2, new_seat, climb_over)) break;")
        slide = "bool C_human::Do_ClimbInCarLR()\n{"
        change(slide, slide + "\n    if (mml_engine_car(MML_ENGINE_CAR_SLIDE, this, NULL, 0, 0)) return false;")
        finish = "void C_human::Intern_UseCar(bool in)\n{"
        change(finish, finish + "\n    if (mml_engine_car(in ? MML_ENGINE_CAR_ENTER : MML_ENGINE_CAR_LEAVE, this, NULL, 0, 0)) return;")
        end = "    max_properties[HUMAN_PROPERTY_MORALE] = .5f;\n}"
        change(end, end[:-1] + "    mml_engine_actor(this, 1);\n}")
        hit = ("bool C_human::Hit(int type, const S_vector &dir, const S_vector &pos, const S_vector &v3, "
               "float damage, C_actor *act,\n    uint part, I3D_frame *frm)\n{")
        change(hit, hit.replace("&dir", "&sourceDir").replace("&pos", "&sourcePos") +
               "\n    " + (PORTS / "mafia-re-hit.in").read_text().strip())
        for jump, method in enumerate(("MovementIntern(uint time)", "Do_Jump()")):
            marker = "void C_human::" + method + "\n{"
            change(marker, marker + f"\n    if (mml_engine_kinematic(this, {jump})) return;")
        return '#include "mml/engine_world.h"\n' + text
    if name == "input/controls.cpp":
        marker = "}\n\n// FUNCTION: GAME 0x4f1180\nvoid C_controls::SaveJoyStates()"
        change(marker, "    mml_engine_actions();\n" + marker)
        text = '#include "mml/engine_input.h"\n' + text
    if name == "WinMain.cpp":
        text = '#include "mml/engine_surface.h"\n' + text
        call = "    main(hInstance);"
        change(call, "    extern void mmlBindWorld();\n    mmlBindWorld();\n"
               "    extern void mmlBindScripts();\n    mmlBindScripts();\n"
               "    extern void mmlBindMenus();\n    mmlBindMenus();\n"
               "    extern void mmlBindDraw();\n    mmlBindDraw();\n"
               "    extern void mmlBindSaves();\n    mmlBindSaves();\n"
               "    extern void mmlBindInput();\n    mmlBindInput();\n"
               "    static const MmlEngineGroups mmlGroups = { sizeof(MmlEngineGroups),\n"
               "        4, 0x10, 0x14, 0x18, 0x1c, 8, 0x1e4, 0x1e0, 0x18, 0x30, 0x34, 0x3c, 0x0c, 0x94, 0x0c, 0x1c, 0x21c, 0x220 };\n"
               "    mml_engine_bind_groups(&mmlGroups);\n"
               "    mml_engine_bind_surface(MML_SURFACE_UI | MML_SURFACE_VERTEX_FOG);\n"
               "    mml_engine_start(MML_ENGINE_ABI, MML_ENGINE_MISSIONS | MML_ENGINE_PAUSE | MML_ENGINE_FILES | MML_ENGINE_RENDER | MML_ENGINE_DEVICE | MML_ENGINE_LIFETIMES);\n" +
               call + "\n    mml_engine_stop();")
    if name == "mission/Mission.cpp":
        close = "void C_mission::Close()\n{\n    if (!opened)\n        return;"
        change(close, close + "\n    mml_engine_pause(0);\n    mml_engine_close();")
        opened = "    strcpy(mission_name, name);"
        change(opened, opened + "\n    mml_engine_open(mission_name);")
        change("        return MISSION_OPEN_FAILED;",
               "    {\n        mml_engine_close();\n        return MISSION_OPEN_FAILED;\n    }")
        # End of the mission update, after the last transparent object.
        end = "            j++;\n        }\n    }\n}\n\n// The loading bar"
        change(end, end.replace("\n}\n", "\n    mml_engine_pause(0);\n    mml_engine_tick(time / 1000.0);\n}\n"))
        text += "\n" + (PORTS / "mafia-re-orders.in").read_text(encoding="ascii")
        text += "\n" + (PORTS / "mafia-re-world.in").read_text(encoding="ascii")
        text += "\n" + (PORTS / "mafia-re-draw.in").read_text(encoding="ascii")
    if name in TIMERS:
        var = TIMERS[name]
        sites = re.findall(r"(?m)^([ \t]+)(?:u?int) " + var + r" = igraph->GetTimer\([^;\n]+\);$", text)
        if len(sites) != 1 or text.count("igraph->GetTimer(") != 1:
            raise ValueError(f"unexpected timer site in {name}")
        line = next(s for s in text.splitlines() if "igraph->GetTimer(" in s)
        frame = sites[0] + f"mml_engine_frame({var} / 1000.0);"
        if name in ("Main.cpp", "ui/multiloop.cpp"):
            # Sample only after Update filled the held and pressed arrays for this tick.
            controls = "        controls.Update(false);"
            change(controls, controls + "\n" + frame)
        elif name == "ui/g_loadsave.cpp":
            change(line, line + "\n" + frame)
    if name == "ui/g_loadsave.cpp":
        marker = "void G_LoadSaveClass::ProfileDelete(uint index)"
        change(marker, (PORTS / "mafia-re-saves.in").read_text(encoding="ascii") + "\n" + marker)
        erase = "    profiles.erase(profiles.begin() + index);"
        change(erase, erase + "\n    mml_engine_save_event(MML_SAVE_DELETED, number, -1, NULL);")
        for method, operation in (("Load()", "READING"), ("Save(bool full)", "WRITING"), ("NewGame()", "STARTING")):
            marker = "void G_LoadSaveClass::SaveGame" + method + "\n{"
            change(marker, marker + "\n    MmlSaveScope mmlSave(MML_SAVE_" + operation + ");")
    if name == "ui/g_menu.cpp":
        # Menus with a ticking mission, including the main menu, are not a pause.
        site = "        if (tick_mission)\n            act_mission->Tick(time);"
        change(site, frame + "\n        if (!tick_mission)\n            mml_engine_pause(1);\n" + site)
    if name == "mission/m_cache.cpp":
        text = '#include "mml/engine_load.h"\n' + text
        marker = "int C_cache_base_block::Open(C_chunk *chunk, I3D_scene *scene)\n{"
        change(marker, """static void *__stdcall mmlOriginalFind(void *scene, const char *name, unsigned flags) {
    return ((I3D_scene *)scene)->FindFrame(name, flags);
}
struct MmlCacheLookup {
    void *batch;
    explicit MmlCacheLookup(I3D_scene *scene) : batch(mml_engine_load_begin(scene, ENUMF_VISUAL)) {}
    ~MmlCacheLookup() { mml_engine_load_end(batch); }
};
""" + marker + "\n    MmlCacheLookup lookup(scene);")
        change("scene->FindFrame(name, ENUMF_VISUAL);",
               "(I3D_frame *)mml_engine_load_find(lookup.batch, scene, name, ENUMF_VISUAL, mmlOriginalFind);")
    if name == "ui/g_textdb.cpp":
        text = '#include "mml/engine_hud.h"\n' + text
        for method in ("GetText", "GetTextOrNULL"):
            begin = "char *G_TextDatabase::" + method + "(uint id)\n{"
            change(begin, begin + "\n    const char *mmlLine = mml_engine_text(id);"
                   "\n    if (mmlLine) return (char *)mmlLine;")
    if name == "Main.cpp":
        text += "\n" + (PORTS / "mafia-re-input.in").read_text(encoding="ascii")
        text = '#include "mml/engine_draw.h"\n' + text
        text = '#include "mml/engine_hud.h"\n' + text
        change("        mafiaIndicators.DrawAll();",
               "        if (!mml_engine_hide_hud()) mafiaIndicators.DrawAll();\n        mml_engine_draw();")
        change("        exit(0);", "        mml_engine_stop();\n        exit(0);")
    return '#include "mml/engine.h"\n' + text


def source_file(name):
    if name in LS_HEADERS:
        return SOURCE / "ls3df" / name
    return SOURCE / name if name in LS3DF else SOURCE / "game" / name


def overlay():
    outputs = {}
    for name in UNITS:
        source = source_file(name)
        raw = source.read_bytes()
        sep = "\r\n" if b"\r\n" in raw else "\n"
        text = raw.decode("latin-1").replace(sep, "\n")
        patched = instrument(name, text).replace("\n", sep).encode("latin-1")
        outputs[name] = (raw, patched)
    totals = {name: sum(data.count(b"mml_engine_" + name.encode() + b"(") for _, data in outputs.values())
              for name in CALLS | GRAPHICS}
    # Each inline transport scope calls both callbacks, including on early exits.
    scopes = sum(data.count(b"MmlTransportScope mmlResponse(") for _, data in outputs.values())
    totals["shot_begin"] += scopes
    totals["shot_end"] += scopes
    if totals != dict(collections.Counter(CALLS) + collections.Counter(GRAPHICS)):
        raise ValueError(f"unexpected callback counts {totals}")
    key = digest(b"".join(data for _, data in outputs.values()))[:16]
    folder = OUT / "overlay" / key
    header_key = digest(b"".join(data for name, (_, data) in outputs.items() if name.endswith(".h")))[:16]
    headers = OUT / "headers" / header_key
    for name, (original, data) in outputs.items():
        path = (headers if name.endswith(".h") else folder) / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if source_file(name).read_bytes() != original:
            raise ValueError("source changed during generation: " + name)
        if not path.exists():
            with path.open("xb") as stream:
                stream.write(data)
        if path.read_bytes() != data:
            raise ValueError("generated copy modified: " + str(path))
    return folder, headers


def verify_units(ninja, overlay_dir):
    """Every generated translation unit must be an input of the expected target."""
    # Several different engine revisions share filenames. Match the exact
    # compiler rule and overlay location, not the basename or a PE import.
    for name in UNITS:
        if not name.endswith(".cpp"):
            continue
        target = "ls3df" if name in LS3DF else "game"
        path = str(overlay_dir / name).replace("\\", "/")
        if not re.search(rf"(?m)^build .*: CXX_COMPILER__{target}_\S* {re.escape(path)}(?: \||$)", ninja):
            raise ValueError(f"{target} does not compile generated {name}")


def resource_compiler():
    installed = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/bin"
    supported = [p for p in installed.glob("10.*/x64/rc.exe") if re.fullmatch(r"10\.\d+\.\d+\.\d+", p.parents[1].name)]
    if not supported:
        raise ValueError("a Windows 10/11 SDK resource compiler is required")
    return max(supported, key=lambda p: tuple(map(int, p.parents[1].name.split("."))))


def verify_rc(rules, modern):
    entries = re.findall(r"(?ms)^rule RC_COMPILER[^\n]*\n(.*?)(?=^\s*$|\Z)", rules)
    if not entries:
        raise ValueError("no RC rules")
    for block in entries:
        command = re.search(r'(?im)^ +command = (?:\$\{(?:LAUNCHER|CODE_CHECK)\})*"?(.+?\\rc\.exe)"? ', block)
        # CMake can shorten paths to 8.3. Match file identity even in that case.
        if not command or not modern.samefile(command[1]):
            raise ValueError("unexpected resource compiler in Ninja rules: " + block)
    return len(entries)


def imports(path):
    import pefile
    with pefile.PE(str(path), fast_load=True) as binary:
        binary.parse_data_directories(directories=[0, 1])
        if binary.FILE_HEADER.Machine != 0x14C or binary.OPTIONAL_HEADER.Magic != 0x10B:
            raise ValueError(f"expected i386 PE32: {path}")
        exports = {s.name for s in getattr(getattr(binary, "DIRECTORY_ENTRY_EXPORT", None), "symbols", [])}
        used = {sym.name for dep in getattr(binary, "DIRECTORY_ENTRY_IMPORT", []) if dep.dll.lower() == b"mmlengine.dll"
                for sym in dep.imports}
    return exports, used


def verify(pristine=False):
    directory = SYMBOLS if pristine else OUT
    game = directory / "game/Game.exe"
    engine = PORT / "out/Release/MmlEngine.dll"
    expected = set() if pristine else {b"mml_engine_" + name.encode() for name in CALLS}
    exports = set() if pristine else imports(engine)[0]
    _, used = imports(game)
    if used != expected or not used.issubset(exports):
        raise ValueError(f"callback import/export mismatch {used} vs {exports}")
    images = [game, directory / "ls3df/LS3DF.dll", directory / "ijoy/IJoy.dll", directory / "rw_data/rw_data.dll"]
    graphics = set() if pristine else {b"mml_engine_" + name.encode() for name in GRAPHICS}
    if imports(images[1])[1] != graphics or not graphics.issubset(exports):
        raise ValueError(f"LS3DF callback import/export mismatch, expected {graphics}")
    for path in images[2:]:
        imports(path)
    if not pristine:
        images.append(engine)
    return {"revision": REVISION, "build": "symbols" if pristine else "mafia-re-x86", "callbacks": {} if pristine else dict(collections.Counter(CALLS) + collections.Counter(GRAPHICS)),
            "files": {str(p.relative_to(ROOT)): digest(p.read_bytes()) for p in images}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--configure-only", action="store_true")
    parser.add_argument("--pristine", action="store_true", help="produce audit symbols without MML or source changes")
    parser.add_argument("--verify", action="store_true", help="inspect existing PE imports and exports only")
    parser.add_argument("-j", type=int, default=3)
    args = parser.parse_args()
    source_revision()
    directory = SYMBOLS if args.pristine else OUT
    if args.verify:
        print(json.dumps(verify(args.pristine), indent=2))
        return
    if not args.pristine and not (PORT / "Release/MmlEngine.lib").is_file():
        raise ValueError("build ports/ Win32 Release in build/ports-Win32 first")
    compiler = resource_compiler()
    kit = SOURCE / "3rdparty/msvc600_sp5_vcpp"
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", MML_WINDOWS_RC=str(compiler),
               INCLUDE=str(kit / "VC98/Include"), LIB=str(kit / "VC98/Lib"))
    env["PATH"] = os.pathsep.join([str(compiler.parent), str(kit / "VC98/Bin"),
                                    str(kit / "Common/MSDev98/Bin"), env["PATH"]])
    args_cmake = ["cmake", "-S", SOURCE, "-B", directory, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                  "-DCMAKE_TOOLCHAIN_FILE=" + (PORTS / "mafia-re-vc6.cmake").as_posix(),
                  "-DMAFIA_PYTHON=" + Path(sys.executable).as_posix()]
    if not args.pristine:
        private, headers = overlay()
        args_cmake += ["-DCMAKE_PROJECT_game_INCLUDE=" + (PORTS / "mafia-re-project.cmake").as_posix(),
                       "-DCMAKE_PROJECT_ls3df_INCLUDE=" + (PORTS / "mafia-re-ls3df.cmake").as_posix(),
                       "-DMML_ENGINE_LIB=" + (PORT / "Release/MmlEngine.lib").as_posix(),
                       "-DMML_LS_SOURCES=" + ";".join(n.removeprefix("ls3df/") for n in LS3DF),
                       "-DMML_GAME_SOURCES=" + ";".join(n for n in UNITS if n.endswith(".cpp") and n not in LS3DF),
                       "-DMML_OVERLAY=" + private.as_posix(), "-DMML_HEADERS=" + headers.as_posix()]
    run(args_cmake, cwd=ROOT, env=env)
    rules = (directory / "CMakeFiles/rules.ninja").read_text(encoding="utf-8")
    if not args.pristine:
        ninja = (directory / "build.ninja").read_text(encoding="utf-8")
        verify_units(ninja.replace("$:", ":").replace("$ ", " ").replace("\\", "/"), private)
    count = verify_rc(rules, compiler)
    print(f"Verified {count} RC rules using {compiler}", flush=True)
    if args.configure_only:
        return
    run(["cmake", "--build", directory, "--target", "game", "-j", args.j], cwd=ROOT, env=env)
    source_revision()
    print(json.dumps(verify(args.pristine), indent=2))


if __name__ == "__main__":
    main()
