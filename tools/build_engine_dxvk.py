"""Build matching private Windows DXVK pairs for both engine bindings.

This compiles the D3D8 and D3D9 parts of the matching DXVK release together
in isolation. It never replaces the shipped d3d8.dll or d3d9.dll. The Hf1
factory owns a presentation session. Win32 already emits these callbacks
from the engine, so its adapter only provides access to the D3D9 device.
"""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import zipfile

import pefile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from third_party.dxvk import build as dxvk

TAG = "v3.2.1"
COMMIT = "83247ae03db742faee609d31619a86dcdbfe0a3e"
SRC = ROOT / ("third_party/_deps/dxvk-engine-" + TAG)
PORT = ROOT / "build/ports-x64"
OUT = ROOT / "build/engine-dxvk"
HOST = PORT / "out/Release/MmlEngine.dll"
IMPLIB = PORT / "Release/MmlEngine.lib"
DIRECTX = "src/d3d8/"
DX81 = ROOT / "third_party/_deps/dx81sdk/include"
DX81_REV = "b398787d95b54c2432788bbdb1126bca1e82a43a"
DX81_HEADERS = {
    "d3d8.h": "f7aa8a20fc0cf04e30e0faa8d2954c5a2bf9d34a1471a093e7cb36bbb0cba1df",
    "d3d8caps.h": "62ac869f16080b54185fd68b80a7d2829c49881adb6be6dc901cd99e7548fcc4",
    "d3d8types.h": "5fb192baaf08da895ec37e367d9e5e97dde5fb59ecf353d48aa93455abd968ef",
}


def dx81_headers():
    # Developers of the x86 source port may already have the same git submodule.
    folder = DX81 if DX81.is_dir() else ROOT / "re/ext/mafia-re/3rdparty/dx81sdk/include"
    for name, digest in DX81_HEADERS.items():
        path = folder / name
        if not path.is_file() or dxvk.sha256(path) != digest:
            raise ValueError(f"missing or unexpected {name}, run python tools/hf1.py deps")
        yield name, path.read_bytes()


def git(*args):
    return subprocess.check_output(["git", "-C", SRC, *args])


def snapshot():
    if git("rev-parse", "HEAD").decode().strip() != COMMIT:
        raise ValueError(f"expected DXVK {TAG} at {COMMIT}")
    parts = {"": COMMIT}
    for line in git("submodule", "status", "--recursive").decode().splitlines():
        if not line.startswith(" "):
            raise ValueError("submodule mismatch: " + line)
        rev, name = line.split()[:2]
        parts[name + "/"] = rev
    data = {}
    for prefix, rev in parts.items():
        # Read the committed objects, even when a local checkout is being edited.
        blob = subprocess.check_output(["git", "-C", SRC / prefix, "-c", "core.autocrlf=false",
                                        "archive", "--format=zip", rev])
        with zipfile.ZipFile(io.BytesIO(blob)) as archive:
            for item in archive.infolist():
                if item.is_dir():
                    continue
                path = prefix + item.filename
                if not (OUT / "src" / path).resolve().is_relative_to((OUT / "src").resolve()):
                    raise ValueError(path)
                data[path] = archive.read(item)
    return data


def integrate(data, arch="x64"):
    def edit(file, old, new):
        name = file if file.startswith("src/") else DIRECTX + file
        if data[name].count(old.encode()) != 1:
            raise ValueError(f"DXVK integration site changed: {name}")
        data[name] = data[name].replace(old.encode(), new.encode())

    if arch == "x86":
        # The source build owns startup and Present. Borrow the exact D3D9
        # object only for the lifetime of the D3D8 device that owns it.
        edit("d3d8_device.cpp", "namespace dxvk {\n", """namespace dxvk {
  extern "C" void* __cdecl MmlBorrowD3D9(IDirect3DDevice8* device) {
    return device ? static_cast<D3D8Device*>(device)->GetD3D9() : nullptr;
  }
""")
        edit("d3d8.def", "  Direct3DCreate8 @ 5", "  Direct3DCreate8 @ 5\n  MmlBorrowD3D9 @ 6")
    else:
        # Retain exactly the D3D9 resource used by the game. D3D8 textures
        # only expose their original interfaces through QueryInterface.
        edit("d3d8_device.cpp", "namespace dxvk {\n", """namespace dxvk {
  extern "C" void* __cdecl MmlRetainTexture9(IDirect3DTexture8* source) {
    if (!source || source->GetType() != D3DRTYPE_TEXTURE) return nullptr;
    auto* texture = static_cast<D3D8Texture2D*>(source)->GetD3D9();
    if (texture) texture->AddRef();
    return texture;
  }
""")
        edit("d3d8.def", "  Direct3DCreate8 @ 5", "  Direct3DCreate8 @ 5\n  MmlRetainTexture9 @ 6")
        # No static destructor under loader lock. The session ends when the
        # owning D3D8 factory is released, including after device replacement.
        edit("d3d8_interface.h", '#include "d3d8_include.h"',
             '#include "d3d8_include.h"\n#include "present.h"')
        edit("d3d8_interface.h", "    D3D8Interface();",
             "    D3D8Interface();\n    mml_port::PresentSession mmlSession;")
        create = "    Com<d3d9::IDirect3DDevice9> pDevice9;\n"
        edit("d3d8_interface.cpp", create,
             "    auto& pp = *pPresentationParameters;\n"
             "    if (pp.Windowed && !pp.BackBufferWidth && !pp.BackBufferHeight)\n"
             "      mml_engine_window(pp.hDeviceWindow ? pp.hDeviceWindow : hFocusWindow,\n"
             "                        &pp.BackBufferWidth, &pp.BackBufferHeight);\n" + create)
        edit("d3d8_device.h", "    D3D8Device(\n", "    ~D3D8Device();\n    D3D8Device(\n")
        edit("d3d8_device.cpp", "  D3D8Device::D3D8Device(\n",
             "  D3D8Device::~D3D8Device() { m_parent->mmlSession.released(this); }\n\n  D3D8Device::D3D8Device(\n")
        # Bracket the complete reset including early validation failures. Calling
        # either notification under D3D8DeviceLock would allow a mod to deadlock.
        reset = "  HRESULT STDMETHODCALLTYPE D3D8Device::Reset(D3DPRESENT_PARAMETERS* pPresentationParameters) {\n"
        edit("d3d8_device.cpp", reset, reset +
             "    auto& session = m_parent->mmlSession;\n"
             "    session.notify(MML_DEVICE_RESETTING, this, GetD3D9());\n"
             "    const HRESULT result = [&]() -> HRESULT {\n")
        edit("d3d8_device.cpp", "    return D3D_OK;\n  }\n\n  HRESULT STDMETHODCALLTYPE D3D8Device::Present(",
             "    return D3D_OK;\n    }();\n"
             "    session.notify(MML_DEVICE_RESTORED, this, GetD3D9(), SUCCEEDED(result));\n"
             "    return result;\n  }\n\n  HRESULT STDMETHODCALLTYPE D3D8Device::Present(")
        call = "GetD3D9()->Present(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);"
        # Both modules come from this same pinned tree. DXVK's concrete
        # D3D9DeviceEx implements both interfaces even for a D3D8 client.
        # Its ordinary Present already forwards to PresentEx with flags 0.
        # A forced immediate submission bypasses both DXVK limits for this
        # display only. Preserve the user's config and the latency setting.
        if b"D3D9DeviceEx final : public ComObjectClamp<IDirect3DDevice9Ex>" not in data["src/d3d9/d3d9_device.h"]:
            raise ValueError("the private DXVK device interface changed")
        edit("d3d8_device.cpp", "    D3D8DeviceLock lock = LockDevice();\n\n    return " + call,
             "    HRESULT result = m_parent->mmlSession.show(this, [&]() -> HRESULT {\n"
             "      D3D8DeviceLock lock = LockDevice();\n"
             "      if (MmlHf1Paced())\n"
             "        return static_cast<d3d9::IDirect3DDevice9Ex*>(GetD3D9())->PresentEx(\n"
             "          pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, D3DPRESENT_FORCEIMMEDIATE);\n"
             "      return " + call +
             "\n    });\n    m_parent->mmlSession.presented(this, result, GetD3D9());\n    return result;")
        chain = "src/d3d9/d3d9_swapchain.cpp"
        edit(chain, "    if (options->presentInterval >= 0)\n      presentInterval = options->presentInterval;",
             "    const bool immediate = dwFlags & D3DPRESENT_FORCEIMMEDIATE;\n"
             "    if (!immediate && options->presentInterval >= 0)\n"
             "      presentInterval = options->presentInterval;")
        edit(chain, "      UpdateTargetFrameRate(presentInterval);",
             "      if (immediate) {\n"
             "        m_wctx->presenter->setFrameRateLimit(0.0, GetActualFrameLatency());\n"
             "        m_targetFrameRate = 0.0;\n"
             "      } else {\n"
             "        UpdateTargetFrameRate(presentInterval);\n"
             "      }")
        data[chain] = b"// Modified for the MML per-submission display clock.\n" + data[chain]
    # Auxiliary views bind their own targets via the shared D3D9 device.
    # The D3D8 surface cache still describes the window. Validate the
    # requested viewport against the actual target, in both directions.
    edit("d3d8_device.cpp",
         "    // We need a valid render target to validate the viewport\n"
         "    if (unlikely(m_renderTarget == nullptr))\n"
         "      return D3DERR_INVALIDCALL;\n\n"
         "    D3DSURFACE_DESC rtDesc;\n"
         "    HRESULT res = m_renderTarget->GetDesc(&rtDesc);",
         "    Com<d3d9::IDirect3DSurface9> bound;\n"
         "    HRESULT res = GetD3D9()->GetRenderTarget(0, &bound);\n"
         "    if (unlikely(FAILED(res) || !bound)) return D3DERR_INVALIDCALL;\n"
         "    d3d9::D3DSURFACE_DESC rtDesc;\n"
         "    res = bound->GetDesc(&rtDesc);\n"
         "    if (unlikely(FAILED(res))) return res;")
    # The game-facing D3D8 interface has SM1 caps. Its device also owns
    # a real D3D9 interface used directly by the host. Enforce the SM1
    # boundary at the D3D8 entry points, not on both clients' bytecode.
    for stage, limit, ordinary in (("VS", "1u", "std::max(1u, m_d3d9Options.shaderModel)"),
                                   ("PS", "std::min(1u, m_d3d9Options.shaderModel)", "m_d3d9Options.shaderModel")):
        name = f"const uint32_t shaderModel{stage} = "
        edit("src/d3d9/d3d9_device.cpp",
             name + "m_d3dCompatibility.test(D3DCompatibility::D3D8) ? " + limit + "\n" +
             " " * 85 + ": " + ordinary + ";",
             name + ordinary + ";")
    if arch == "x64":
        # ConvertCaps8 already narrows both interface and device queries
        # for the game. A D3D9 client must see the shader versions that
        # the private D3D9 device actually accepts, including skinning.
        caps8 = data[DIRECTX + "d3d8_util.h"]
        if (b"pCaps8->VertexShaderVersion = D3DVS_VERSION(1, 1);" not in caps8 or
                b"pCaps8->PixelShaderVersion  = D3DPS_VERSION(1, 4);" not in caps8):
            raise ValueError("unexpected D3D8 shader model limits")
        adapter = "src/d3d9/d3d9_adapter.cpp"
        edit(adapter, "const uint32_t maxShaderModel = m_parent->IsD3DCompatibile(D3DCompatibility::D3D8) ? "
             "std::min(1u, options.shaderModel)\n" + " " * 87 + ": options.shaderModel;",
             "const uint32_t maxShaderModel = options.shaderModel;")
        data[adapter] = b"// MML: the D3D8 frontend already limits its reported shader versions.\n" + data[adapter]
    for marker in ("    D3D9VertexShaderCode translatedVS;", "    Com<d3d9::IDirect3DPixelShader9> pPixelShader;"):
        edit("d3d8_device.cpp", marker,
             "    if (pFunction && D3DSHADER_VERSION_MAJOR(*pFunction) > 1) return D3DERR_INVALIDCALL;\n" + marker)
    data["src/d3d9/d3d9_device.cpp"] = (b"// MML: the SM1 client limit is applied by the D3D8 frontend.\n" +
                                          data["src/d3d9/d3d9_device.cpp"])
    # Use our own import library even on Windows. A stock d3d9.dll can
    # already be mapped when the game asks for D3D8. The system loader
    # can reuse it regardless of the DLL search path, and the private
    # DXVK C++ bridge is incompatible across toolchains.
    edit("src/d3d9/d3d9.def", "LIBRARY D3D9.DLL", "; MML private DXVK renderer\nLIBRARY MmlD3D9.dll")
    edit("src/d3d9/meson.build", "shared_library(dxvk_name_prefix+'d3d9',",
         "shared_library(dxvk_name_prefix+'MmlD3D9',")
    data["src/d3d9/meson.build"] = b"# Modified for the MML private renderer.\n" + data["src/d3d9/meson.build"]
    edit("meson.build", "[ lib_d3d9, util_dep,", "[ d3d9_dep, util_dep,")
    if arch == "x64":
        for directory in (ROOT / "ports", ROOT / "sdk/include", IMPLIB):
            if "'" in str(directory):
                raise ValueError("Meson paths containing apostrophes are unsupported")
        edit("meson.build", "  link_args           : d3d8_ld_args,",
             f"  cpp_args            : ['-I{(ROOT / 'ports').as_posix()}', '-I{(ROOT / 'sdk/include').as_posix()}'],\n"
             f"  link_args           : d3d8_ld_args + ['{IMPLIB.as_posix()}'],\n"
             f"  link_depends        : d3d8_link_depends + ['{IMPLIB.as_posix()}'],")
        edit("meson.build", "  link_depends        : [ d3d8_link_depends ],\n", "")
    for name in ("d3d8_device.cpp", "d3d8_device.h", "d3d8_interface.h", "d3d8_interface.cpp", "meson.build"):
        key = DIRECTX + name
        comment = "# " if name == "meson.build" else "// "
        data[key] = (comment + "Modified for the experimental MML frame adapter.\n").encode() + data[key]


def write_once(path, data, verify=False):
    if not verify and not path.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(data)
    if path.read_bytes() != data:
        raise ValueError(f"existing file differs: {path}")


def materialize(verify=False, arch="x64"):
    files = snapshot()
    integrate(files, arch)
    key = hashlib.sha256()
    for name, data in sorted(files.items()):
        key.update(name.encode() + b"\0" + hashlib.sha256(data).digest())
    for path in (ROOT / "ports/present.h", ROOT / "sdk/include/mml/engine.h", ROOT / "sdk/include/mml/engine_render.h"):
        key.update(hashlib.sha256(path.read_bytes()).digest())
    work = OUT / key.hexdigest()[:16]
    for name, data in files.items():
        path = work / "src" / name
        if not path.resolve().is_relative_to((work / "src").resolve()):
            raise ValueError(name)
        write_once(path, data, verify)
    return work


def inspect(data, arch="x64"):
    with pefile.PE(data=data, fast_load=True) as pe:
        machine, magic = (0x14c, 0x10b) if arch == "x86" else (0x8664, 0x20b)
        if pe.FILE_HEADER.Machine != machine or pe.OPTIONAL_HEADER.Magic != magic:
            raise ValueError(f"expected native Windows {arch}")
        pe.parse_data_directories(directories=[0, 1])
        imports = {dep.dll.lower(): {s.name if s.name else s.ordinal for s in dep.imports}
                   for dep in getattr(pe, "DIRECTORY_ENTRY_IMPORT", [])}
        exports = {s.name: s.ordinal for s in pe.DIRECTORY_ENTRY_EXPORT.symbols if not s.forwarder}
        return imports, exports


def validate(adapter, host, renderer, arch="x64"):
    imports, exports = inspect(adapter, arch)
    _, available = inspect(host, arch)
    renderer_imports, renderer_exports = inspect(renderer, arch)
    if b"Direct3DCreate9" not in renderer_exports or b"mmlengine.dll" in renderer_imports:
        raise ValueError("unexpected D3D9 runtime")
    expected = {b"mml_engine_start", b"mml_engine_frame", b"mml_engine_stop", b"mml_engine_device", b"mml_engine_present", b"mml_engine_window"}
    if arch == "x64":
        expected.add(b"MmlHf1Factory")
        expected.add(b"MmlHf1Paced")
    if arch == "x86":
        if b"mmlengine.dll" in imports or not (expected - {b"mml_engine_window"}).issubset(available):
            raise ValueError("the Win32 engine owns callbacks")
    elif imports.get(b"mmlengine.dll") != expected or not expected.issubset(available):
        raise ValueError("incompatible MmlEngine imports/exports")
    # DXVK's own .def imports the factory by ordinal on MSVC. Resolve it
    # against this exact renderer, never accept an arbitrary nameless import.
    factory = b"Direct3DCreate9"
    if b"d3d9.dll" in imports or imports.get(b"mmld3d9.dll") not in ({factory}, {renderer_exports[factory]}):
        raise ValueError("unexpected D3D9 linkage")
    needed = {b"Direct3DCreate8", b"DebugSetMute", b"ValidatePixelShader", b"ValidateVertexShader"}
    if arch == "x86":
        needed.add(b"MmlBorrowD3D9")
    else:
        needed.add(b"MmlRetainTexture9")
    if set(exports) != needed:
        raise ValueError(f"unexpected D3D8 exports {exports}")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("-j", type=int, default=3)
    p.add_argument("--verify", action="store_true")
    p.add_argument("--arch", choices=("x86", "x64"), default="x64")
    args = p.parse_args()
    work = materialize(args.verify, args.arch)
    compiled = work / "compile"
    engine = HOST if args.arch == "x64" else ROOT / "build/ports-Win32/out/Release/MmlEngine.dll"
    if not engine.is_file() or (args.arch == "x64" and not IMPLIB.is_file()):
        raise ValueError(f"build the {args.arch} MmlEngine first")
    if not args.verify:
        glslang = dxvk.DEPS / "glslang-16.6.0/bin/glslang.exe"
        archive = dxvk.DEPS / dxvk.GLSLANG_FILE
        if dxvk.sha256(archive) != dxvk.GLSLANG_SHA256:
            raise ValueError("unexpected glslang archive")
        with zipfile.ZipFile(archive) as files:
            write_once(glslang, files.read("bin/glslang.exe"))
        env = dxvk.msvc_environment(glslang, arch=args.arch)
        # The current Windows SDK ends at D3D9. Keep the VS include order
        # intact and supply only the three missing D3D8 headers from DX8.1.
        for name, data in dx81_headers():
            write_once(work / "dx8" / name, data)
        env["INCLUDE"] += os.pathsep + str(work / "dx8")
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        env["GIT_CEILING_DIRECTORIES"] = str(work)
        meson = [sys.executable, "-B", "-m", "mesonbuild.mesonmain"]
        if not (compiled / "build.ninja").is_file():
            subprocess.run([*meson, "setup", compiled, work / "src", "--buildtype=release",
                            "--wrap-mode=nodownload", "-Denable_dxgi=false", "-Denable_d3d8=true",
                            "-Denable_d3d10=false", "-Denable_d3d11=false"], env=env, check=True)
        # DXVK passes a C++ Config (std::unordered_map) over its private
        # bridge. Never mix a locally compiled D3D8 and a MinGW D3D9.
        subprocess.run([*meson, "compile", "-C", compiled, "-j", str(args.j), "d3d8", "MmlD3D9"], env=env, check=True)
    adapter = (compiled / "src/d3d8/d3d8.dll").read_bytes()
    renderer = (compiled / "src/d3d9/MmlD3D9.dll").read_bytes()
    host = engine.read_bytes()
    validate(adapter, host, renderer, args.arch)
    out = work / "out" / hashlib.sha256(adapter + host + renderer).hexdigest()[:16]
    write_once(out / "MmlD3D8.dll", adapter, args.verify)
    write_once(out / "MmlEngine.dll", host, args.verify)
    write_once(out / "MmlD3D9.dll", renderer, args.verify)
    write_once(out / "DXVK-LICENSE.txt", (work / "src/LICENSE").read_bytes(), args.verify)
    print(json.dumps({"path": str(out.relative_to(ROOT)), "dxvk": COMMIT,
                      "adapter": hashlib.sha256(adapter).hexdigest(), "host": hashlib.sha256(host).hexdigest(),
                      "renderer": hashlib.sha256(renderer).hexdigest()}))


if __name__ == "__main__":
    main()
