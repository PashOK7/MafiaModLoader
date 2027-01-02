//! A retail ASI cannot be deployed to a native callback host. Verify each
//! supported launch against the prepared lab before writing any startup files.
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::ffi::OsString;
use std::io::{Read, Seek, SeekFrom};
use std::os::windows::ffi::OsStrExt;
use std::path::{Path, PathBuf};

const X86: &str = "mafia-re-x86";
const X64: &str = "mafia-re-x64";
const HF1: &str = include_str!("../../ports/toiko-hf1.json");
const RUNTIME: &str = r"mml\runtime\mafia-re-x64";

fn amd64(path: &Path) -> std::io::Result<bool> {
    architecture(std::fs::File::open(path)?)
}

pub fn native_x64(path: &Path) -> bool {
    amd64(path).unwrap_or(false)
}

fn architecture(mut file: impl Read + Seek) -> std::io::Result<bool> {
    let invalid = || std::io::Error::new(std::io::ErrorKind::InvalidData, "expected an x86 or AMD64 PE");
    let mut dos = [0u8; 64];
    file.read_exact(&mut dos)?;
    if &dos[..2] != b"MZ" {
        return Err(invalid());
    }
    let offset = u32::from_le_bytes(dos[60..].try_into().unwrap());
    if offset < 64 { return Err(invalid()); }
    file.seek(SeekFrom::Start(offset.into()))?;
    let mut nt = [0u8; 26];
    file.read_exact(&mut nt)?;
    match (&nt[..6], &nt[24..]) {
        (b"PE\0\0\x4c\x01", b"\x0b\x01") => Ok(false),
        (b"PE\0\0\x64\x86", b"\x0b\x02") => Ok(true),
        _ => Err(invalid()),
    }
}

fn registered(dir: &Path, build: Option<&str>) -> bool {
    crate::game::labs().iter().any(|(id, path)| {
        let family = if id.starts_with("mafia-re-x64-") || id.ends_with(":MML64") { X64 } else { id.as_str() };
        matches!(family, X86 | X64) && build.is_none_or(|b| b == family)
            && path.canonicalize().is_ok_and(|p| Some(p) == dir.canonicalize().ok())
    })
}

pub fn separate(dir: &Path) -> Result<bool, String> {
    let file = dir.join("Game.exe");
    if dir.join("MmlEngine.dll").exists() || dir.join("mml/engine.json").exists() || registered(dir, None) {
        return Ok(true);
    }
    if !file.exists() {
        // A stand-in or a plain staging folder.
        return Ok(false);
    }
    amd64(&file).map_err(|e| format!("cannot identify {}: {e}", file.display()))
}

fn check(dir: &Path, name: &str, signature: &Value) -> Result<(), String> {
    let path = dir.join(name);
    let bytes = std::fs::read(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let actual = format!("{:x}", Sha256::digest(bytes));
    if signature.as_str() != Some(actual.as_str()) {
        return Err(format!("{} differs from the reviewed engine build", path.display()));
    }
    Ok(())
}

fn game_leaf(identity: &Value) -> Result<&str, String> {
    let name = identity["modules"]["game"].as_str().ok_or("missing discovered game")?;
    if name.len() <= 4 || name.len() > 200 || !name.to_ascii_lowercase().ends_with(".exe") ||
        name.starts_with([' ', '.']) ||
        !name.chars().all(|c| c.is_alphanumeric() || "_. -()".contains(c)) ||
        Path::new(name).file_name() != Some(std::ffi::OsStr::new(name)) {
        return Err("invalid discovered game file name".into());
    }
    Ok(name)
}

// Never trust a list of launchable files supplied by the game directory.
// Ask the verifier built in this checkout to rederive the entire identity.
fn verify_installation(dir: &Path, identity: &Value) -> Result<String, String> {
    use std::os::windows::process::CommandExt;
    let name = game_leaf(identity)?;
    let tool = crate::game::repo_root().ok_or("missing MML repo")?
        .join("build/ports-x64/out/Release/MmlResolve.exe");
    let output = std::process::Command::new(&tool).arg(dir.join(name))
        .creation_flags(0x0800_0000).output()
        .map_err(|e| format!("build {} first ({e})", tool.display()))?;
    let result: Value = serde_json::from_slice(&output.stdout)
        .map_err(|_| "MmlResolve did not return a discovery report")?;
    if !output.status.success() || result["compatible"] != true || result["machine"] != "x64" {
        return Err(format!("engine discovery refused {name}: {}", result.get("error")
            .unwrap_or(&result["rejected"])));
    }
    if ["modules", "images", "music", "save_dir"].iter().any(|k| identity[*k] != result[*k]) {
        return Err("engine modules changed since staging".into());
    }
    Ok(name.to_owned())
}

pub struct Launch {
    pub build: &'static str,
    pub executable: String,
    pub directory: PathBuf,
    pub defer_window: bool,
    pub args: &'static str,
    pub environment: Option<Vec<u16>>,
}

// Keep the game thread's startup window handler until the first ping.
// The Hf1 D3D8 provider owns a separate reference by that time.
pub struct WindowStart {
    module: usize,
    hook: usize,
}

impl Drop for WindowStart {
    fn drop(&mut self) {
        unsafe {
            if self.hook != 0 {
                windows_sys::Win32::UI::WindowsAndMessaging::UnhookWindowsHookEx(self.hook as _);
            }
            windows_sys::Win32::Foundation::FreeLibrary(self.module as _);
        }
    }
}

fn startup_binary(path: &Path) -> Result<Vec<u8>, String> {
    std::fs::read(path).map_err(|e| format!("cannot read x64 startup host {} ({e})", path.display()))
}

pub fn window_start(dir: &Path) -> Result<WindowStart, String> {
    use windows_sys::Win32::System::LibraryLoader::{LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32};
    let path = dir.join(RUNTIME).join("MmlEngine.dll");
    // Only the local, verified host may run inside the server. No module
    // from the game's search path is accepted as a dependent library.
    let local = crate::game::repo_root().ok_or("missing MML repo")?.join("build/ports-x64/out/Release/MmlEngine.dll");
    if startup_binary(&local)? != startup_binary(&path)? {
        return Err("background launch needs the x64 host staged from this build".into());
    }
    let dll: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
    unsafe {
        let module = LoadLibraryExW(dll.as_ptr(), std::ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32);
        if module.is_null() { return Err(format!("Hf1 startup host: {}", std::io::Error::last_os_error())); }
        Ok(WindowStart { module: module as usize, hook: 0 })
    }
}

impl WindowStart {
    pub fn bind(&mut self, thread: u32) -> Result<(), String> {
        use windows_sys::Win32::System::LibraryLoader::GetProcAddress;
        use windows_sys::Win32::UI::WindowsAndMessaging::{SetWindowsHookExW, WH_CBT};
        if thread == 0 { return Err("missing startup thread".into()); }
        unsafe {
            let proc = GetProcAddress(self.module as _, c"MmlEngineWindowStart".as_ptr().cast()).ok_or("missing Hf1 window handler")?;
            let handler = std::mem::transmute::<unsafe extern "system" fn() -> isize,
                unsafe extern "system" fn(i32, usize, isize) -> isize>(proc);
            // The thread must have entered USER32. Until then Windows
            // reports ERROR_INVALID_PARAMETER, including for a suspended child.
            let start = std::time::Instant::now();
            loop {
                let hook = SetWindowsHookExW(WH_CBT, Some(handler), self.module as _, thread);
                if !hook.is_null() {
                    self.hook = hook as usize;
                    return Ok(());
                }
                let err = std::io::Error::last_os_error();
                if err.raw_os_error() != Some(87) || start.elapsed().as_millis() >= 1000 {
                    return Err(format!("Hf1 startup window: {err}"));
                }
                std::thread::sleep(std::time::Duration::from_millis(1));
            }
        }
    }
}

// The same per-installation switches as the desktop launcher. A profile
// selected in the desktop settings never replaces an explicit MCP request.
#[derive(Default, Debug, PartialEq, Eq)]
struct Assets {
    loose: bool,
    skip_preload: bool,
}

impl Assets {
    fn read(dir: &Path) -> Result<Self, String> {
        let path = dir.join("mml/launcher.json");
        let bytes = match std::fs::read(&path) {
            Ok(v) => v,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Self::default()),
            Err(e) => return Err(format!("{}: {e}", path.display())),
        };
        let config: Value = serde_json::from_slice(&bytes).map_err(|e| format!("{}: {e}", path.display()))?;
        Self::parse(&config)
    }

    fn parse(config: &Value) -> Result<Self, String> {
        let flag = |key: &str, default| match config.get(key) {
            Some(Value::Bool(v)) => Ok(*v),
            None if config.is_object() => Ok(default),
            _ => Err(format!("expected optional boolean {key} in mml/launcher.json")),
        };
        Ok(Self { loose: flag("loose_files", false)?, skip_preload: !flag("preload_archives", true)? })
    }
}

// CreateProcessW accepts a sorted UTF-16 block with a second terminating NUL.
// No variables in the caller or in future retail game launches are changed.
fn child_environment(dir: &Path, root: Option<&Path>, fullscreen: bool, background: bool, start: Option<&Value>, assets: Assets) -> Vec<u16> {
    let mut pairs: Vec<(OsString, OsString)> = std::env::vars_os()
        .filter(|(name, _)| {
            let key = name.to_string_lossy().to_ascii_uppercase();
            if assets.skip_preload && key == "MML_HF1_LOAD" { return false; }
            !matches!(key.as_str(), "MAFIA_RE_ROOT" | "MAFIA_RE_D3D8_X64" | "MAFIA_RE_FULLSCREEN"
                | "DXVK_LOG_PATH" | "MML_ASI_PID" | "MML_ENGINE_BACKGROUND" | "MML_ENGINE_START" | "MAFIA_RE_MODS")
        })
        .collect();
    if let Some(req) = start {
        pairs.push(("MML_ENGINE_START".into(), req.to_string().into()));
    }
    if let Some(root) = root {
        pairs.push(("MAFIA_RE_ROOT".into(), root.into()));
        if assets.loose {
            pairs.push(("MAFIA_RE_MODS".into(), "1".into()));
        }
        if assets.skip_preload {
            pairs.push(("MML_HF1_LOAD".into(), "no-preload".into()));
        }
        pairs.push(("MAFIA_RE_D3D8_X64".into(), dir.join(RUNTIME).join("MmlD3D8.dll").into()));
        pairs.push(("DXVK_LOG_PATH".into(), dir.into()));
        if background && !fullscreen {
            pairs.push(("MML_ENGINE_BACKGROUND".into(), "1".into()));
        }
        if fullscreen {
            pairs.push(("MAFIA_RE_FULLSCREEN".into(), "1".into()));
        }
    }
    pairs.sort_by_cached_key(|p| p.0.to_string_lossy().to_uppercase());
    let mut block = Vec::new();
    for (key, value) in pairs {
        block.extend(key.encode_wide());
        block.push(b'=' as u16);
        block.extend(value.encode_wide());
        block.push(0);
    }
    block.push(0);
    block
}

pub fn prepare(dir: &Path, fullscreen: Option<bool>, background: bool, start: Option<&Value>) -> Result<Option<Launch>, String> {
    if !separate(dir)? {
        return Ok(None);
    }
    let marker = dir.join("mml/engine.json");
    let bytes = std::fs::read(&marker).map_err(|e| {
        format!("experimental engine lab needs {} ({e}). Run tools/engine_lab.py to verify the build", marker.display())
    })?;
    let manifest: Value = serde_json::from_slice(&bytes).map_err(|e| e.to_string())?;
    let build = match manifest["build"].as_str() {
        Some(X86) => X86,
        Some(X64) => X64,
        _ => return Err("unrecognized engine manifest".into()),
    };
    if manifest["schema"] != 1 || !dir.is_absolute() || !registered(dir, Some(build)) {
        return Err(format!("expected a registered {build} lab and engine manifest schema 1"));
    }
    let portable = crate::game::portable_game(dir);
    if portable.is_some() && (build != X64 || manifest.get("discovery").is_none()) {
        return Err("isolated MML64 requires a verified x64 discovery manifest".into());
    }
    let game = portable.unwrap_or(dir);
    let local = &manifest["files"];
    let runtime = if build == X64 { dir.join(RUNTIME) } else { dir.to_owned() };
    check(&runtime, "MmlEngine.dll", &local["MmlEngine.dll"])?;
    let executable = match manifest.get("discovery") {
        Some(id) if build == X64 => verify_installation(game, id)?,
        Some(_) => return Err("unexpected discovery marker for source build".into()),
        None => "Game.exe".to_owned(),
    };
    for path in [game.join(&executable), runtime.join("MmlEngine.dll")] {
        if amd64(&path).map_err(|e| e.to_string())? != (build == X64) {
            return Err(format!("architecture mismatch for {} in {build}", path.display()));
        }
    }
    if build == X86 {
        for name in ["Game.exe", "LS3DF.dll", "IJoy.dll", "rw_data.dll"] {
            check(dir, name, &local[name])?;
        }
        if fullscreen == Some(true) || !dir.join("A1.dta").is_file() {
            return Err("source lab needs its own game data and uses the game's display settings".into());
        }
        return Ok(Some(Launch { build, executable, directory: dir.to_owned(), defer_window: false, args: "",
            environment: Some(child_environment(dir, None, false, background, start, Assets::default())) }));
    }
    if manifest.get("discovery").is_none() {
        let hf1: Value = serde_json::from_str(HF1).expect("embedded Hf1 fingerprints");
        for (name, sum) in hf1["images"].as_object().expect("Hf1 images") {
            check(dir, name, sum)?;
        }
    }
    for name in ["MmlD3D8.dll", "MmlD3D9.dll"] {
        check(&runtime, name, &local[name])?;
        if !amd64(&runtime.join(name)).map_err(|e| e.to_string())? {
            return Err(format!("expected AMD64 runtime {name}"));
        }
    }
    // Hf1 explicitly rejects a forward slash after the drive colon.
    let dir = std::path::absolute(dir).map_err(|e| e.to_string())?;
    let game = std::path::absolute(game).map_err(|e| e.to_string())?;
    let root = if game.join("A1.dta").is_file() { game.as_path() }
        else { game.parent().ok_or("missing asset folder")? };
    let absolute = dir.join(RUNTIME).join("MmlD3D8.dll");
    let path: Vec<u16> = absolute.as_os_str().encode_wide().collect();
    if !root.join("A1.dta").is_file() || path.len() >= 32768 || path.get(1..3) != Some(&[58, 92][..]) {
        return Err("Hf1 needs A1.dta in the game directory or its parent and a drive-qualified Windows path".into());
    }
    Ok(Some(Launch {
        build, executable, directory: game.clone(),
        defer_window: background && !fullscreen.unwrap_or(false),
        args: " --steam-menu",
        environment: Some(child_environment(&dir, Some(root), fullscreen.unwrap_or(!background), background, start, Assets::read(&dir)?)),
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn missing_startup_host_identifies_the_exact_location() {
        let missing = Path::new(env!("CARGO_MANIFEST_DIR")).join("target")
            .join(format!("missing-host-{}", std::process::id())).join("MmlEngine.dll");
        assert!(startup_binary(&missing).unwrap_err().contains(&missing.display().to_string()));
    }

    #[test]
    fn reject_missing_or_inconsistent_pe_headers() {
        let mut image = [0u8; 90];
        let read = |image| architecture(std::io::Cursor::new(image));
        assert!(read(image).is_err());
        image[..2].copy_from_slice(b"MZ");
        image[60] = 64;
        image[64..70].copy_from_slice(b"PE\0\0\x4c\x01");
        image[88..90].copy_from_slice(b"\x0b\x01");
        assert!(!read(image).unwrap());
        image[68..70].copy_from_slice(b"\x64\x86");
        assert!(read(image).is_err());
        image[89] = 2;
        assert!(read(image).unwrap());
        image[68..70].copy_from_slice(b"\x64\xaa");
        assert!(read(image).is_err());
        image[60] = 65;
        assert!(read(image).is_err());
    }

    #[test]
    fn loose_assets_are_explicit_and_local() {
        use serde_json::json;
        assert_eq!(Assets::parse(&json!({"profile":0})).unwrap(), Assets::default());
        for v in [json!({"loose_files":"0"}), json!({"loose_files":null}), json!([]),
                  json!({"preload_archives":0}), json!({"preload_archives":"false"})] {
            assert!(Assets::parse(&v).is_err());
        }
        let root = Path::new(r"W:\Game assets");
        let before = std::env::var_os("MAFIA_RE_MODS");
        for loose in [true, false] {
            for preload in [true, false] {
                let assets = Assets::parse(&json!({"loose_files":loose, "preload_archives":preload})).unwrap();
                assert_eq!(assets, Assets { loose, skip_preload: !preload });
                let block = child_environment(root, Some(root), false, false, None, assets);
                let vars: Vec<_> = block.split(|&v| v == 0).map(String::from_utf16_lossy).collect();
                let matching = |key: &str| vars.iter().filter(|s| s.to_ascii_uppercase().starts_with(key))
                    .map(String::as_str).collect::<Vec<_>>();
                let mods = matching("MAFIA_RE_MODS=");
                if loose { assert_eq!(mods, ["MAFIA_RE_MODS=1"]); } else { assert!(mods.is_empty()); }
                if !preload { assert_eq!(matching("MML_HF1_LOAD="), ["MML_HF1_LOAD=no-preload"]); }
            }
        }
        assert_eq!(before, std::env::var_os("MAFIA_RE_MODS"));
    }

    #[test]
    fn child_block_uses_only_the_selected_port() {
        let root = Path::new(r"W:\Game assets");
        let dir = root.join("Mafia-RE-x64");
        let saved = std::env::var_os("MAFIA_RE_D3D8_X64");
        for full in [true, false] {
            let block = child_environment(&dir, Some(root), full, true, None, Assets::default());
            assert!(block.ends_with(&[0, 0]));
            let pairs: Vec<String> = block.split(|&x| x == 0).map(String::from_utf16_lossy).collect();
            assert!(pairs.contains(&r"MAFIA_RE_ROOT=W:\Game assets".to_string()));
            assert!(pairs.contains(&r"MAFIA_RE_D3D8_X64=W:\Game assets\Mafia-RE-x64\mml\runtime\mafia-re-x64\MmlD3D8.dll".to_string()));
            assert_eq!(pairs.iter().filter(|s| s.starts_with("MML_ENGINE_BACKGROUND=")).count(), usize::from(!full));
            assert_eq!(pairs.iter().filter(|s| s.starts_with("MAFIA_RE_FULLSCREEN=")).count(), usize::from(full));
        }
        assert_eq!(std::env::var_os("MAFIA_RE_D3D8_X64"), saved);
    }

    #[test]
    fn dynamic_executable_must_be_a_local_leaf() {
        for name in ["..\\game.exe", "game.exe:copy.exe", "A/file.exe", ".exe",
                     "test.dll", "folder\\..\\name.exe", "x.exe\0bad", "ab\"c.exe", "A:game.exe"] {
            assert!(game_leaf(&serde_json::json!({"modules":{"game":name}})).is_err(), "{name}");
        }
        for name in ["Another build.exe", "\u{041c}\u{0430}\u{0444}\u{0438}\u{044f} 64.exe"] {
            let v = serde_json::json!({"modules":{"game":name}});
            assert_eq!(game_leaf(&v).unwrap(), name);
        }
    }

    #[test]
    fn known_release_uses_only_leaf_names() {
        let doc: Value = serde_json::from_str(HF1).unwrap();
        let images = doc["images"].as_object().unwrap();
        assert_eq!(images.len(), 11);
        for (name, sum) in images {
            assert_eq!(Path::new(name).file_name(), Some(std::ffi::OsStr::new(name)));
            assert_eq!(sum.as_str().unwrap().len(), 64);
        }
    }
}
