$ErrorActionPreference = 'Stop'
Push-Location (Join-Path $PSScriptRoot '../../..')
try {
    cargo build --release --offline --manifest-path tools/race_rust/Cargo.toml --target-dir build/race-rust --bin race-rollout
    if ($LASTEXITCODE) { throw 'Rust fleet planner build failed' }
    cargo build --release --offline --manifest-path tools/race_rust/Cargo.toml --target-dir build/race-rust --target i686-pc-windows-msvc --lib
    if ($LASTEXITCODE) { throw 'Rust x86 fleet library build failed' }
    cl /nologo /std:c++20 /O2 /EHsc /LD /I sdk/include /I third_party/json /Fo:build/bolt_pair.obj `
        tests/mods/bolt_pair/bolt_pair.cpp /link /OUT:build/bolt_pair.dll /IMPLIB:build/bolt_pair.lib `
        build/race-rust/i686-pc-windows-msvc/release/mml_race_kernels.lib ntdll.lib userenv.lib ws2_32.lib dbghelp.lib
    if ($LASTEXITCODE) { throw 'x86 game hook link failed' }
} finally {
    Pop-Location
}
