"""Build the native Windows x64 port, or identify an Hf1 installation offline.

Run from any directory. Only 'deps' fetches third-party graphics sources.
Cargo uses the committed locks. No subcommand installs or starts a game.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import build_engine_dxvk as renderer
import engine_lab as lab
import fetch

ROOT = lab.ROOT
DEPS = ROOT / "third_party/_deps"


def run(*args, env=None):
    cmd = list(map(str, args))
    print("+", subprocess.list2cmdline(cmd), flush=True)
    subprocess.run(cmd, check=True, cwd=ROOT, env=env)


def pinned(url, target, expected):
    """Use the project's downloader. Never replace a different local file."""
    if not target.exists():
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
            part = Path(tmp) / "download"
            fetch.download(url, part)
            lab.require(lab.sha(part.read_bytes()) == expected, f"unexpected download for {target.name}")
            renderer.write_once(target, part.read_bytes())
    lab.require(lab.sha(target.read_bytes()) == expected, f"unexpected local file {target}")


def dependencies():
    import deps
    url, digest, include = deps.PINNED["vulkan"]
    vk = DEPS / "vulkan"
    if not vk.exists():
        deps.fetch("vulkan", url, digest, False, include)
    lab.require((vk / "vulkan/vulkan.h").is_file() and (vk / ".pinned").is_file() and
                (vk / ".pinned").read_text().strip() == digest, f"check Vulkan headers in {vk}")
    for name, digest in renderer.DX81_HEADERS.items():
        pinned(f"https://raw.githubusercontent.com/Marvisak/dx81sdk/{renderer.DX81_REV}/include/{name}",
               renderer.DX81 / name, digest)
    dx = renderer.dxvk
    pinned(f"https://github.com/KhronosGroup/glslang/releases/download/16.6.0/{dx.GLSLANG_FILE}",
           dx.DEPS / dx.GLSLANG_FILE, dx.GLSLANG_SHA256)
    if not renderer.SRC.exists():
        run("git", "clone", "--branch", renderer.TAG, "--depth", "1",
            "https://github.com/doitsujin/dxvk.git", renderer.SRC)
    lab.require(renderer.git("rev-parse", "HEAD").decode().strip() == renderer.COMMIT,
                f"expected DXVK {renderer.COMMIT} in {renderer.SRC}")
    # Refuse to switch an existing submodule to a different revision.
    status = renderer.git("submodule", "status", "--recursive").decode().splitlines()
    lab.require(status and all(s.startswith((" ", "-")) for s in status), "DXVK submodule mismatch")
    if any(s.startswith("-") for s in status):
        run("git", "-C", renderer.SRC, "submodule", "update", "--init", "--recursive", "--depth", "1")
    renderer.snapshot()
    print("Verified the graphics build inputs.")


def build(jobs, generator, tests):
    for tool in ("git", "cmake", "cargo", "ninja"):
        lab.require(shutil.which(tool), f"{tool} is required on PATH")
    lab.require(renderer.SRC.is_dir() and (DEPS / "vulkan/vulkan/vulkan.h").is_file() and
                (renderer.dxvk.DEPS / renderer.dxvk.GLSLANG_FILE).is_file(),
                "missing graphics inputs, run python tools/hf1.py deps")
    list(renderer.dx81_headers())
    env = os.environ.copy()
    # Limit concurrent translation units even on a large workstation.
    env["_CL_"] = (env.get("_CL_", "") + f" /MP{jobs}").strip()
    for arch in ("Win32", "x64"):
        dest = ROOT / ("build/ports-" + arch)
        run("cmake", "-S", "ports", "-B", dest, "-G", generator, "-A", arch,
            f"-DPython3_EXECUTABLE={sys.executable}", "-DBUILD_TESTING=" + ("ON" if tests else "OFF"))
        targets = ["--target", "EngineCompat32"] if arch == "Win32" and not tests else []
        run("cmake", "--build", dest, "--config", "Release", "--parallel", "1", *targets, env=env)
        if arch == "x64" or tests:
            target = ("x86_64" if arch == "x64" else "i686") + "-pc-windows-msvc"
            run("cargo", "build", "--release", "--locked", "--target", target, "--jobs", jobs,
                "--manifest-path", "mods/examples/hello_rust/Cargo.toml", "--target-dir", "build/engine-rust")
    run(sys.executable, "-B", "tools/build_engine_dxvk.py", "-j", jobs)
    run(sys.executable, "-B", "tools/engine_lab.py", "--build", lab.X64)
    run(sys.executable, "-B", "tools/engine_lab.py", "--build", lab.X64, "--check")
    if tests:
        run("cargo", "build", "--locked", "--release", "--jobs", jobs, "--manifest-path", "mcp/Cargo.toml")
        for test in ("test_hf1", "test_engine_lab", "test_engine_port", "test_compat32", "test_engine_dxvk"):
            run(sys.executable, "-B", f"tests/{test}.py")
    print("Verified the x64 bundle. Desktop launcher:", renderer.PORT / "out/Release/Hf1Launcher.exe")


def verify(folder):
    """Accept an installed Hf1 only if all images and the native sites match."""
    images = {}
    for key, expected in lab.HF1["images"].items():
        file = folder / key
        lab.require(file.is_file(), f"missing {file}, select the inner Mafia-RE-x64 folder")
        data = file.read_bytes()
        actual = lab.sha(data)
        lab.require(actual == expected, f"unexpected {key} with SHA-256 {actual}, expected {expected}")
        images[key] = data
    return images


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("deps", help="fetch the pinned graphics dependencies under third_party/_deps")
    b = commands.add_parser("build", help="compile and validate the loader, launcher, worker and examples")
    b.add_argument("-j", "--jobs", type=int, default=4)
    b.add_argument("--generator", default="Visual Studio 17 2022")
    b.add_argument("--tests", action="store_true", help="also build the MCP server and run port tests")
    scan = commands.add_parser("inspect", help="read-only x64 ABI and engine module discovery")
    scan.add_argument("--game", type=Path, required=True, help="directory with the game executable and DLLs")
    scan.add_argument("--exe", help="select one game executable by filename")
    scan.add_argument("--detail", action="store_true", help="include every resolved site and its module")
    v = commands.add_parser("verify", help="read installed images or check an original package in memory")
    source = v.add_mutually_exclusive_group(required=True)
    source.add_argument("--game", type=Path, help="inner Mafia-RE-x64 folder")
    source.add_argument("--patch", type=Path, help="original Mafia-RE-Ultra-Hf1.exe")
    v.add_argument("--retail", type=Path, help="matching clean 1.2 folder, required with --patch")
    args = parser.parse_args()
    if args.action == "verify":
        if bool(args.patch) != bool(args.retail):
            parser.error("--patch and --retail must be used together")
        images = lab.reviewed_images(args.patch, args.retail) if args.patch else verify(args.game)
        lab.verify_readers(images, lab.X64)
        lab.verify_profile(images["Game.exe"])
        print(f"Verified {lab.HF1['release']} ({len(images)} images and native profile).")
    elif args.action == "inspect":
        print(json.dumps(lab.discover(args.game, args.exe, args.detail), indent=2))
    elif args.action == "deps":
        dependencies()
    else:
        if args.jobs < 1:
            parser.error("use a positive job count")
        build(args.jobs, args.generator, args.tests)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, fetch.FetchError, subprocess.CalledProcessError) as error:
        sys.exit(f"Hf1: {error}")
