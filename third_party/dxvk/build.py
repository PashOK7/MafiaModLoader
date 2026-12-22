"""Build the DLSS pack's 32-bit DXVK from a pinned source and the local patch."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import zipfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEPS = HERE.parent / '_deps' / 'dxvk-recovery'
PATCH = HERE / 'allocation-recovery.patch'
DXVK_REF = 'v3.1.1'
DXVK_COMMIT = 'b1a1c99ab52b687cf950d62c88bc2fa316b41663'
GLSLANG_FILE = 'glslang-16.6.0-windows-x86_64-release.zip'
GLSLANG_SHA256 = '82bf434e69b9bb4829de7e2b4bc2c5e7a7861e53d66cf75e5cc70f5f694a8d9b'


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def msvc_environment(glslang, arch='x86'):
    if arch not in ('x86', 'x64'):
        raise ValueError(arch)
    vswhere = Path(os.environ['ProgramFiles(x86)']) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    install = subprocess.check_output(
        [vswhere, '-latest', '-products', '*', '-requires',
         'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'],
        text=True,
    ).strip()
    if not install:
        raise RuntimeError('Visual Studio with x86/x64 C++ tools is required')
    vsdevcmd = Path(install) / 'Common7/Tools/VsDevCmd.bat'
    output = subprocess.check_output(
        f'"{os.environ["COMSPEC"]}" /d /u /c call "{vsdevcmd}" -arch={arch} -host_arch=x64 -no_logo >nul && set',
        encoding='utf-16-le',
    )
    env = dict(line.split('=', 1) for line in output.splitlines() if '=' in line and not line.startswith('='))
    path_key = next(key for key in env if key.upper() == 'PATH')
    env[path_key] = str(glslang.parent) + os.pathsep + env[path_key]
    return env


def glslang_compiler():
    archive = DEPS / GLSLANG_FILE
    with TemporaryDirectory(dir=DEPS) as scratch:
        if not archive.is_file():
            download = Path(scratch) / archive.name
            subprocess.run(
                [sys.executable, ROOT / 'tools/fetch.py',
                 f'https://github.com/KhronosGroup/glslang/releases/download/16.6.0/{GLSLANG_FILE}', download],
                check=True,
            )
            if sha256(download) != GLSLANG_SHA256:
                raise RuntimeError('glslang archive SHA-256 mismatch')
            download.replace(archive)
        if sha256(archive) != GLSLANG_SHA256:
            raise RuntimeError(f'glslang archive SHA-256 mismatch: {archive}')
    with zipfile.ZipFile(archive) as release:
        return Path(release.extract('bin/glslang.exe', DEPS / 'glslang-16.6.0'))


def build():
    if os.name != 'nt':
        raise RuntimeError('The DLSS pack DXVK build requires Windows and Visual Studio')

    patch_sha = sha256(PATCH)
    key = f'{DXVK_COMMIT} {patch_sha} {GLSLANG_SHA256}'
    work = DEPS / f'{DXVK_REF}-{patch_sha[:16]}'
    source = work / 'src'
    compiled = work / 'build'
    binary = DEPS / 'x32/d3d9.dll'
    receipt = DEPS / 'x32/d3d9.build'
    if binary.is_file() and receipt.is_file() and receipt.read_text().splitlines() == [key, sha256(binary)]:
        return

    source.parent.mkdir(parents=True, exist_ok=True)
    if not source.exists():
        subprocess.run(['git', 'clone', '--depth', '1', '--branch', DXVK_REF,
                        'https://github.com/doitsujin/dxvk.git', source], check=True)
    git = ['git', '-C', source, '-c', 'core.abbrev=7']
    if subprocess.check_output(git + ['rev-parse', 'HEAD'], text=True).strip() != DXVK_COMMIT:
        raise RuntimeError(f'Unexpected DXVK source revision in {source}')
    diff = subprocess.check_output(git + ['diff', '--binary', 'HEAD'])
    if not diff:
        subprocess.run(git + ['apply', '--check', PATCH], check=True)
        subprocess.run(git + ['apply', PATCH], check=True)
    if subprocess.check_output(git + ['diff', '--binary', 'HEAD']).replace(b'\r\n', b'\n') != PATCH.read_bytes().replace(b'\r\n', b'\n'):
        raise RuntimeError(f'DXVK source does not match the recovery patch in {source}')
    subprocess.run(git + ['submodule', 'update', '--init', '--recursive', '--depth', '1'], check=True)

    env = msvc_environment(glslang_compiler())
    meson = [sys.executable, '-m', 'mesonbuild.mesonmain']
    if not (compiled / 'build.ninja').is_file():
        subprocess.run(meson + ['setup', compiled, source, '--buildtype=release',
                                '-Denable_dxgi=false', '-Denable_d3d8=false',
                                '-Denable_d3d10=false', '-Denable_d3d11=false'],
                       env=env, check=True)
    subprocess.run(meson + ['compile', '-C', compiled, 'd3d9'], env=env, check=True)

    binary.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=binary.parent) as scratch:
        staged = Path(scratch) / binary.name
        shutil.copyfile(compiled / 'src/d3d9/d3d9.dll', staged)
        stamp = Path(scratch) / receipt.name
        stamp.write_text(f'{key}\n{sha256(staged)}\n', encoding='ascii')
        staged.replace(binary)
        stamp.replace(receipt)


if __name__ == '__main__':
    build()
