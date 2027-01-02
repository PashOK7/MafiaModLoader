//! The game's folder and process: the config, bridge.json, launching and closing (by the exact pid), the log on disk,
//! deploying the build.

use serde_json::Value;
use std::os::windows::ffi::{OsStrExt, OsStringExt};
use std::path::{Path, PathBuf};
use windows_sys::Win32::Foundation::{CloseHandle, GetLastError, HWND, LPARAM, STILL_ACTIVE};
use windows_sys::Win32::System::Threading::{
    CREATE_NEW_PROCESS_GROUP, CREATE_UNICODE_ENVIRONMENT, CreateProcessW, DETACHED_PROCESS, GetExitCodeProcess, OpenProcess, PROCESS_INFORMATION,
    PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_TERMINATE, STARTF_USESHOWWINDOW, STARTUPINFOW, TerminateProcess,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GetForegroundWindow, GetWindowThreadProcessId, IsWindowVisible, PostMessageW, SW_SHOWNOACTIVATE, WM_CLOSE,
};

/// The repository's root: MML_REPO, else the first folder above this executable (or the current one) holding
/// mcp\Cargo.toml.
pub fn repo_root() -> Option<PathBuf> {
    if let Ok(r) = std::env::var("MML_REPO") { return Some(PathBuf::from(r)); }
    let starts = [std::env::current_exe().ok(), std::env::current_dir().ok()];
    for s in starts.into_iter().flatten() {
        for dir in s.ancestors() {
            if dir.join("mcp").join("Cargo.toml").exists() && dir.join("CMakeLists.txt").exists() {
                return Some(dir.to_path_buf());
            }
        }
    }
    None
}

tokio::task_local! {
    /// The game a tool call is for (its `game` argument: main.rs sets it around the call).
    static GAME: PathBuf;
    static BUILD: &'static str;
}

/// Resolve symbols against the crashed image, even when the active game's log is missing or newer.
pub fn with_build<R>(build: Option<&str>, f: impl FnOnce() -> R) -> R {
    match build {
        Some("1.0") => BUILD.sync_scope("1.0", f),
        Some("1.2") => BUILD.sync_scope("1.2", f),
        Some("mafia-re-x64") => BUILD.sync_scope("mafia-re-x64", f),
        Some("mafia-re-x86") => BUILD.sync_scope("mafia-re-x86", f),
        _ => f(),
    }
}

/// Runs `f` for the game in `dir` (None: the default game).
pub async fn with_game<F: std::future::Future>(dir: Option<PathBuf>, f: F) -> F::Output {
    match dir {
        Some(d) => GAME.scope(d, f).await,
        None => f.await,
    }
}

/// Runs `f` for the game in `dir` on this thread: work moved off the call's task (spawn_blocking) does not see its
/// `game` otherwise, and would read the default game's build, log and files.
pub fn with_game_sync<R>(dir: PathBuf, f: impl FnOnce() -> R) -> R {
    GAME.sync_scope(dir, f)
}

fn config() -> Result<Value, String> {
    let root = repo_root().ok_or("cannot find the repository (set MML_REPO or MML_GAME_DIR)")?;
    let cfg = root.join("mml.config.json");
    let text = std::fs::read_to_string(&cfg)
        .map_err(|_| format!("no {}: copy mml.config.example.json there and set game_dir (or set MML_GAME_DIR)", cfg.display()))?;
    serde_json::from_str(&text).map_err(|e| format!("{}: {e}", cfg.display()))
}

/// The game's folder: the call's (`game`), else MML_GAME_DIR, else mml.config.json's game_dir.
pub fn game_dir() -> Result<PathBuf, String> {
    if let Ok(d) = GAME.try_with(|d| d.clone()) { return Ok(d); }
    if let Ok(d) = std::env::var("MML_GAME_DIR") { return Ok(PathBuf::from(d)); }
    config()?["game_dir"].as_str().map(PathBuf::from).ok_or_else(|| "mml.config.json: no game_dir".to_string())
}

/// The labs of mml.config.json (`labs`: a build -> its folder), in their order.
pub fn labs() -> Vec<(String, PathBuf)> {
    let Ok(cfg) = config() else { return vec![] };
    let list: Vec<(String, PathBuf)> = cfg["labs"].as_object().map(|o| {
        o.iter().filter_map(|(k, v)| v.as_str().map(|p| (k.clone(), PathBuf::from(p)))).collect()
    }).unwrap_or_default();
    with_portable(list)
}

fn with_portable(mut list: Vec<(String, PathBuf)>) -> Vec<(String, PathBuf)> {
    // Expose an isolated installation explicitly. Never silently reroute a
    // retail command just because the other binary is the one running.
    let mut portable = Vec::new();
    for (id, dir) in &list {
        let path = dir.join("MML64");
        let alias = format!("{id}:MML64");
        if !path.join("mml/engine.json").is_file() || portable_game(&path).is_none() { continue; }
        if list.iter().any(|(key, p)| key == &alias || p == &path) { continue; }
        portable.push((alias, path));
    }
    list.extend(portable);
    list
}

/// Keep the storage and executable directories distinct. A game itself
/// installed under a directory named MML64 still has its own executable.
pub fn portable_game(storage: &Path) -> Option<&Path> {
    if !storage.file_name()?.eq_ignore_ascii_case(std::ffi::OsStr::new("MML64")) || storage.join("Game.exe").is_file() {
        return None;
    }
    let dir = storage.parent()?;
    let real = storage.canonicalize().ok()?;
    if real.parent()? != dir.canonicalize().ok()? || real.join("mml").canonicalize().ok()? != real.join("mml") {
        return None;
    }
    Some(dir)
}

/// A tool's `game`: a lab's build ("1.2", "1.0": mml.config.json's `labs`) or a game's folder (one with Game.exe).
pub fn resolve(game: &str) -> Result<PathBuf, String> {
    let labs = labs();
    if let Some((_, dir)) = labs.iter().find(|(b, _)| b == game) { return Ok(dir.clone()); }
    let dir = PathBuf::from(game);
    if dir.join("Game.exe").is_file() || dir.join("mml/engine.json").is_file() { return Ok(dir); }
    let known: Vec<String> = labs.iter().map(|(b, d)| format!("\"{b}\" ({})", d.display())).collect();
    Err(format!("game \"{game}\": not a lab ({}) nor a folder with Game.exe", if known.is_empty() { "none in mml.config.json".into() } else { known.join(", ") }))
}

fn process_image(pid: u32) -> Option<PathBuf> {
    use windows_sys::Win32::System::Threading::QueryFullProcessImageNameW;
    let mut path = vec![0u16; 32768];
    let mut len = path.len() as u32;
    unsafe {
        let handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if handle.is_null() { return None; }
        let ok = QueryFullProcessImageNameW(handle, 0, path.as_mut_ptr(), &mut len);
        CloseHandle(handle);
        if ok == 0 { return None; }
    }
    Some(PathBuf::from(std::ffi::OsString::from_wide(&path[..len as usize])))
}

fn info_in(dir: &Path) -> Option<Value> {
    let v: Value = serde_json::from_slice(&std::fs::read(dir.join("mml/bridge.json")).ok()?).ok()?;
    if let Some(game) = portable_game(dir) {
        let root = game.canonicalize().ok()?;
        let pid = u32::try_from(v["pid"].as_u64()?).ok()?;
        let image = process_image(pid)?;
        if v["build"] != "mafia-re-x64" || v["engine_port"] != true || v["pointer_bytes"] != 8 ||
            Path::new(v["game_dir"].as_str()?).canonicalize().ok()? != root ||
            image.canonicalize().ok()?.parent()? != root || !crate::engine::native_x64(&image) {
            return None;
        }
    }
    Some(v)
}

pub fn bridge_info() -> Option<Value> {
    info_in(&game_dir().ok()?)
}

fn close_request(info: &Value, wait_s: Option<u32>) -> Option<(u32, u32)> {
    let pid = u32::try_from(info.get("pid")?.as_u64()?).ok()?;
    // Hf1 pumps window messages while loading large scenes. The host can
    // safely return WM_CLOSE to the game only after the load unwinds.
    let hf1 = info["engine_port"] == true && info["build"] == "mafia-re-x64" && info["pointer_bytes"] == 8;
    Some((pid, wait_s.unwrap_or(if hf1 { 120 } else { 10 })))
}

pub fn close_target(wait_s: Option<u32>) -> Option<(u32, u32)> {
    close_request(&bridge_info()?, wait_s)
}

/// The pid of the game running with the loader in `dir` (its bridge.json's, alive), if any.
pub fn running_pid(dir: &Path) -> Option<u32> {
    let pid = u32::try_from(info_in(dir)?.get("pid")?.as_u64()?).ok()?;
    alive(pid).then_some(pid)
}

pub fn alive(pid: u32) -> bool {
    unsafe {
        let h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if h.is_null() { return false; }
        let mut code = 0u32;
        let ok = GetExitCodeProcess(h, &mut code) != 0;
        CloseHandle(h);
        ok && code == STILL_ACTIVE as u32
    }
}

/// Starts Game.exe in its folder, detached. `background`: its window shown without being activated (the startup
/// information's SW_SHOWNOACTIVATE, which the game's first ShowWindow takes; the loader keeps the game from
/// activating it afterwards: start.json's "background").
pub fn launch(background: bool, port: Option<&crate::engine::Launch>) -> Result<(u32, Option<crate::engine::WindowStart>), String> {
    let dir = game_dir()?;
    let game = port.map_or(dir.as_path(), |p| p.directory.as_path());
    let exe = game.join(port.map_or("Game.exe", |p| p.executable.as_str()));
    if !exe.exists() { return Err(format!("no {}", exe.display())); }
    let wide = |s: &std::ffi::OsStr| s.encode_wide().chain(Some(0)).collect::<Vec<u16>>();
    let app = wide(exe.as_os_str());
    let suffix = port.map_or("", |p| p.args);
    let mut line = wide(std::ffi::OsStr::new(&format!("\"{}\"{suffix}", exe.display())));
    let env = port.and_then(|p| p.environment.as_ref());
    let deferred = background && port.is_some_and(|p| p.defer_window);
    let mut guard = if deferred { Some(crate::engine::window_start(&dir)?) } else { None };
    let flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP |
        if env.is_some() { CREATE_UNICODE_ENVIRONMENT } else { 0 };
    let cwd = wide(game.as_os_str());
    unsafe {
        let mut si: STARTUPINFOW = std::mem::zeroed();
        si.cb = std::mem::size_of::<STARTUPINFOW>() as u32;
        if background {
            si.dwFlags = STARTF_USESHOWWINDOW;
            // LS3D creates its popup before loading a D3D8 provider. Hide
            // this first show, then let that provider place it at the bottom.
            si.wShowWindow = if deferred { 0 } else { SW_SHOWNOACTIVATE as u16 };
        }
        let mut pi: PROCESS_INFORMATION = std::mem::zeroed();
        let ok = CreateProcessW(app.as_ptr(), line.as_mut_ptr(), std::ptr::null(), std::ptr::null(), 0,
                                flags, env.map_or(std::ptr::null(), |v| v.as_ptr().cast()), cwd.as_ptr(), &si, &mut pi);
        if ok == 0 { return Err(format!("cannot start {}: error {}", exe.display(), GetLastError())); }
        if let Some(window) = guard.as_mut() {
            if let Err(e) = window.bind(pi.dwThreadId) {
                eprintln!("{e} (the game may activate its window)");
            }
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        Ok((pi.dwProcessId, guard))
    }
}

/// The process whose window is the one in front (0: none).
pub fn foreground_pid() -> u32 {
    let mut pid = 0u32;
    unsafe {
        let w = GetForegroundWindow();
        if !w.is_null() { GetWindowThreadProcessId(w, &mut pid); }
    }
    pid
}

unsafe extern "system" fn close_windows(hwnd: HWND, lparam: LPARAM) -> i32 {
    let mut pid = 0u32;
    unsafe {
        GetWindowThreadProcessId(hwnd, &mut pid);
        if pid == lparam as u32 && IsWindowVisible(hwnd) != 0 {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
    }
    1
}

// Hold one process handle across WM_CLOSE, the grace period and forced exit.
// TerminateProcess only requests termination. Wait for the process to release
// its files before allowing the caller to restore the previous runtime.
fn close_process(pid: u32, force: bool, wait_s: u32) -> Result<String, String> {
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
    use windows_sys::Win32::Foundation::{WAIT_OBJECT_0, WAIT_TIMEOUT};
    use windows_sys::Win32::System::Threading::{PROCESS_SYNCHRONIZE, WaitForSingleObject};
    if !(1..=120).contains(&wait_s) { return Err("game_close wait_s must be 1..120".into()); }
    unsafe {
        let handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SYNCHRONIZE | PROCESS_TERMINATE, 0, pid);
        if handle.is_null() { return Err(format!("cannot open pid {pid} to close it (error {})", GetLastError())); }
        let process = OwnedHandle::from_raw_handle(handle);
        let h = process.as_raw_handle();
        let wait = |ms| match WaitForSingleObject(h, ms) {
            WAIT_OBJECT_0 => Ok(true),
            WAIT_TIMEOUT => Ok(false),
            _ => Err(format!("cannot wait for pid {pid} (error {})", GetLastError())),
        };
        if !force {
            EnumWindows(Some(close_windows), pid as LPARAM);
            if wait(wait_s * 1000)? {
                let mut code = 0;
                if GetExitCodeProcess(h, &mut code) == 0 { return Err(format!("cannot read exit code for pid {pid}")); }
                return Ok(if code == 0 { format!("pid {pid} closed") } else { format!("pid {pid} exited with code {code:#x}") });
            }
        }
        let terminated = TerminateProcess(h, 1) != 0;
        if !terminated && !wait(0)? { return Err(format!("TerminateProcess failed for pid {pid}")); }
        if !wait(10000)? { return Err(format!("pid {pid} has not finished terminating")); }
    }
    Ok(if force { format!("pid {pid} ended") } else { format!("pid {pid} ended (it did not close in {wait_s} s)") })
}

pub async fn close(pid: u32, force: bool, wait_s: u32) -> Result<String, String> {
    tokio::task::spawn_blocking(move || close_process(pid, force, wait_s)).await.map_err(|e| e.to_string())?
}

#[cfg(test)]
mod close_tests {
    use super::*;
    use std::os::windows::process::CommandExt;
    use std::process::{Command, Stdio};
    use windows_sys::Win32::System::Threading::CREATE_NO_WINDOW;

    #[test]
    fn allow_hf1_scene_shutdown_without_overriding_explicit_deadlines() {
        use serde_json::json;
        let mut info = json!({"pid": 42, "engine_port": true, "build": "mafia-re-x64", "pointer_bytes": 8});
        assert_eq!(close_request(&info, None), Some((42, 120)));
        assert_eq!(close_request(&info, Some(4)), Some((42, 4)));
        info["pointer_bytes"] = json!(4);
        assert_eq!(close_request(&info, None), Some((42, 10)));
        assert_eq!(close_request(&json!({"pid": 42}), None), Some((42, 10)));
        assert_eq!(close_request(&json!({"pid": 4294967297u64}), None), None);
    }

    #[test]
    fn portable_is_explicit_and_stale_pid_is_ignored() {
        let home = Path::new(env!("CARGO_MANIFEST_DIR")).join("target")
            .join(format!("test-mixed-{}", std::process::id()));
        std::fs::create_dir(&home).unwrap();
        let storage = home.join("MML64");
        let mml = storage.join("mml");
        std::fs::create_dir_all(&mml).unwrap();
        let root = vec![("1.2".to_owned(), home.clone())];
        assert_eq!(with_portable(root.clone()), root);
        let marker = mml.join("engine.json");
        std::fs::write(&marker, "{}").unwrap();
        let labs = with_portable(root.clone());
        assert_eq!(labs[0], root[0]);
        assert_eq!(labs[1], ("1.2:MML64".to_owned(), storage.clone()));
        assert_eq!(with_portable(labs.clone()), labs);
        let bridge = mml.join("bridge.json");
        let other = serde_json::json!({"pid": std::process::id(), "game_dir": home, "pointer_bytes": 8,
                                       "engine_port": true, "build": "mafia-re-x64"});
        std::fs::write(&bridge, other.to_string()).unwrap();
        assert_eq!(running_pid(&storage), None);
        assert!(process_image(std::process::id()).is_some());
        let present = storage.join("Game.exe");
        std::fs::write(&present, b"example").unwrap();
        assert_eq!(portable_game(&storage), None);
        assert_eq!(with_portable(root.clone()), root);
        for p in [present, bridge, marker] { std::fs::remove_file(p).unwrap(); }
        for d in [mml, storage, home] { std::fs::remove_dir(d).unwrap(); }
    }

    #[test]
    fn waits_for_real_exit() {
        // Only the child of this test blocks on its private pipe.
        const CHILD: &str = "MML_TEST_CLOSE_CHILD";
        if std::env::var_os(CHILD).is_some() {
            std::io::stdin().read_line(&mut String::new()).unwrap();
            return;
        }
        let child = || Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "game::close_tests::waits_for_real_exit"])
            .env(CHILD, "1").stdin(Stdio::piped()).stdout(Stdio::null())
            .creation_flags(CREATE_NO_WINDOW).spawn().unwrap();
        let mut normal = child();
        let pid = normal.id();
        assert!(close_process(pid, false, 0).is_err());
        assert!(close_process(pid, false, 121).is_err());
        drop(normal.stdin.take());
        assert_eq!(close_process(pid, false, 10).unwrap(), format!("pid {pid} closed"));
        assert!(normal.try_wait().unwrap().unwrap().success());
        for force in [true, false] {
            let mut stalled = child();
            let pid = stalled.id();
            let result = close_process(pid, force, 1).unwrap();
            assert!(result.starts_with(&format!("pid {pid} ended")));
            assert_eq!(stalled.try_wait().unwrap().unwrap().code(), Some(1));
        }
    }
}

/// The game's build as the loader last told it ("game: Mafia 1.0" in its log; "1.2" when not told): the knowledge
/// base names addresses for 1.2 only, so 1.0's are named through their twins.
pub fn current_build() -> String {
    if let Ok(build) = BUILD.try_with(|b| *b) { return build.into(); }
    if let Some(info) = bridge_info().filter(|v| v["engine_port"] == true) {
        return info["build"].as_str().unwrap_or("mafia-re-unknown").to_owned();
    }
    for prev in [false, true] {
        let Ok(dir) = game_dir() else { break };
        let p = dir.join("mml").join("logs").join(if prev { "mml.prev.log" } else { "mml.log" });
        if let Ok(text) = std::fs::read_to_string(&p) {
            if let Some(line) = text.lines().rev().find(|l| l.contains("game: Mafia ") || l.contains("MML engine ABI ")) {
                if line.contains("MML engine ABI ") {
                    return line.split(", ").nth(1).unwrap_or("mafia-re-unknown").to_owned();
                }
                return line.rsplit("game: Mafia ").next().unwrap_or("1.2").trim().to_string();
            }
        }
    }
    "1.2".into()
}

pub fn log_file_tail(previous: bool, lines: usize) -> Result<String, String> {
    let p = game_dir()?.join("mml").join("logs").join(if previous { "mml.prev.log" } else { "mml.log" });
    let text = std::fs::read_to_string(&p).map_err(|e| format!("{}: {e}", p.display()))?;
    let all: Vec<&str> = text.lines().collect();
    Ok(all[all.len().saturating_sub(lines)..].join("\n"))
}

pub struct Deployed {
    pub copied: Vec<String>,
    pub skipped: Vec<String>,
    pub mods: Vec<String>,
    pub kept: Vec<String>,   // the game folder's own `enabled` kept over the build's (a mod switched on in a lab)
    pub others: Vec<String>, // the game folder's mods the build does not define (its own, or a removed one's): left
}

/// One file put in place. A file the game may hold open (a mod's game file: a sound it streams) cannot be renamed
/// over, so the copy goes beside it (`<name>.mmltmp`, which the loader never takes for a game file), the old one is
/// deleted (the loader opens the mods' files sharing deletion: the game reads the old one until it closes it) and
/// the copy renamed. A file with the same size and time as its source is left alone (nothing changes in the game).
fn put_file(src: &Path, dst: &Path) -> Result<bool, String> {
    let err = |e: std::io::Error| format!("{} -> {}: {e}", src.display(), dst.display());
    let from = std::fs::metadata(src).map_err(err)?;
    if let Ok(to) = std::fs::metadata(dst) {
        if to.len() == from.len() && to.modified().ok() == from.modified().ok() { return Ok(false); }
    }
    let mut tmp = dst.as_os_str().to_owned();
    tmp.push(".mmltmp");
    let tmp = std::path::PathBuf::from(tmp);
    std::fs::copy(src, &tmp).map_err(err)?;
    if dst.exists() {
        if let Err(e) = std::fs::remove_file(dst) {
            let _ = std::fs::remove_file(&tmp);
            return Err(err(e));
        }
    }
    std::fs::rename(&tmp, dst).map_err(err)?;
    Ok(true)
}

/// JSON as the loader reads a manifest (nlohmann's, comments allowed): `//` and `/* */` outside strings taken out.
fn json_with_comments(text: &str) -> Option<serde_json::Value> {
    let (mut out, mut chars) = (String::with_capacity(text.len()), text.chars().peekable());
    let (mut in_str, mut escaped) = (false, false);
    while let Some(c) = chars.next() {
        if in_str {
            out.push(c);
            if escaped { escaped = false; } else if c == '\\' { escaped = true; } else if c == '"' { in_str = false; }
            continue;
        }
        match (c, chars.peek()) {
            ('"', _) => { in_str = true; out.push(c); }
            ('/', Some('/')) => { while let Some(&n) = chars.peek() { if n == '\n' { break; } chars.next(); } }
            ('/', Some('*')) => {
                chars.next();
                let mut prev = ' ';
                for n in chars.by_ref() { if prev == '*' && n == '/' { break; } prev = n; }
                out.push(' ');
            }
            _ => out.push(c),
        }
    }
    serde_json::from_str(&out).ok()
}

/// The manifest's own `enabled` (absent: the loader's default, true); None when it is not JSON.
fn manifest_enabled(text: &str) -> Option<bool> {
    let v = json_with_comments(text)?;
    Some(v.get("enabled").and_then(|e| e.as_bool()).unwrap_or(true))
}

/// The build's manifest with `enabled` set to `want`, the rest as it is (its text kept, the key changed in place or
/// put first); checked by reading it back: the same object but for `enabled`. None when it cannot be made so.
fn manifest_with_enabled(text: &str, want: bool) -> Option<String> {
    let mut built = json_with_comments(text)?;
    let obj = built.as_object_mut()?;
    let key = regex::Regex::new(r#""enabled"\s*:\s*(true|false)"#).ok()?;
    let candidate = if obj.contains_key("enabled") {
        key.replacen(text, 1, format!("\"enabled\": {want}").as_str()).into_owned()
    } else {
        let at = text.find('{')? + 1;
        format!("{} \"enabled\": {want},{}", &text[..at], &text[at..])
    };
    obj.insert("enabled".into(), serde_json::Value::Bool(want));
    if json_with_comments(&candidate).as_ref() == Some(&built) { return Some(candidate); }
    serde_json::to_string_pretty(&built).ok().map(|s| s + "\n")   // (the key found was not the top level's: its comments go)
}

/// A mod's manifest put in place. A game folder whose copy says `enabled` itself (a mod switched on or off there, by
/// hand or a lab's own choice) keeps that: the build's manifest goes in with the folder's `enabled`. Left alone when
/// that is what is there already.
fn put_manifest(src: &Path, dst: &Path, id: &str, kept: &mut Vec<String>) -> Result<bool, String> {
    let theirs = std::fs::read_to_string(dst).ok();
    let lab = theirs.as_deref().and_then(|t| json_with_comments(t)?.get("enabled").and_then(|e| e.as_bool()));
    let Some(want) = lab else { return put_file(src, dst) };
    let text = std::fs::read_to_string(src).map_err(|e| format!("{}: {e}", src.display()))?;
    let built = manifest_enabled(&text).unwrap_or(true);
    if built == want { return put_file(src, dst); }
    let new = manifest_with_enabled(&text, want).ok_or_else(|| format!("{}: not a JSON object", src.display()))?;
    kept.push(format!("{id}: enabled {want} (the game folder's; the build's is {built})"));
    if theirs.as_deref() == Some(new.as_str()) { return Ok(false); }
    let mut tmp = dst.as_os_str().to_owned();
    tmp.push(".mmltmp");
    let tmp = std::path::PathBuf::from(tmp);
    let err = |e: std::io::Error| format!("{}: {e}", dst.display());
    std::fs::write(&tmp, new.as_bytes()).map_err(err)?;
    if dst.exists() { std::fs::remove_file(dst).map_err(err)?; }
    std::fs::rename(&tmp, dst).map_err(err)?;
    Ok(true)
}

/// A mod's folder copied with its subfolders (its `files\`: the game files it ships); the build's leftovers skipped.
/// `mod_id`: the mod whose folder this is (its manifest, at the top, keeps the game folder's `enabled`).
fn copy_dir(from: &Path, to: &Path, mod_id: Option<&str>, copied: &mut Vec<String>, kept: &mut Vec<String>) -> Result<(), String> {
    std::fs::create_dir_all(to).map_err(|e| format!("{}: {e}", to.display()))?;
    for e in std::fs::read_dir(from).map_err(|e| format!("{}: {e}", from.display()))? {
        let e = e.map_err(|e| e.to_string())?;
        let src = e.path();
        let dst = to.join(e.file_name());
        if src.is_dir() {
            copy_dir(&src, &dst, None, copied, kept)?;
            continue;
        }
        let ext = src.extension().and_then(|x| x.to_str()).unwrap_or("").to_ascii_lowercase();
        if ["ilk", "exp", "lib", "mmltmp"].contains(&ext.as_str()) { continue; }
        let manifest = mod_id.filter(|_| e.file_name().eq_ignore_ascii_case("mod.json"));
        let put = match manifest {
            Some(id) => put_manifest(&src, &dst, id, kept)?,
            None => put_file(&src, &dst)?,
        };
        if put { copied.push(dst.display().to_string()); }
    }
    Ok(())
}

/// build/x86/out -> the game's folder: every mod the build defines (or the ones named), and the loader when the game
/// is not running. Leftover folders in the build's output are skipped and named; nothing in the game's folder is
/// deleted (its mods the build does not define are named in `others`).
pub fn deploy(only: Option<&[String]>, running: bool) -> Result<Deployed, String> {
    let root = repo_root().ok_or("cannot find the repository")?;
    let out = root.join("build").join("x86").join("out");
    let out64 = root.join("build").join("x64").join("out");   // the sidecar and the mods' 64-bit halves (x64 preset)
    let game = game_dir()?;
    if crate::engine::separate(&game)? || bridge_info().is_some_and(|v| v["engine_port"] == true) {
        return Err("retail deploy refused for an engine port or AMD64 executable. Use tools/engine_lab.py".into());
    }
    let mut d = Deployed { copied: vec![], skipped: vec![], mods: vec![], kept: vec![], others: vec![] };
    let asi = out.join("MafiaModLoader.asi");
    if asi.exists() {
        if running {
            d.skipped.push("MafiaModLoader.asi (the game is running: game_close, then deploy again)".into());
        } else {
            let scripts = game.join("scripts");
            let host_dir = if scripts.join("MafiaModLoader.asi").is_file() { &scripts } else { &game };
            for f in ["MafiaModLoader.asi", "MafiaModLoader.pdb"] {
                let src = out.join(f);
                let dst = host_dir.join(f);
                if src.exists() && put_file(&src, &dst)? {
                    d.copied.push(dst.display().to_string());
                }
            }
        }
    }
    let defined = build_mods(&out)?;
    let mods = out.join("mml").join("mods");
    for e in std::fs::read_dir(&mods).map_err(|e| format!("{}: {e} (build first)", mods.display()))? {
        let e = e.map_err(|e| e.to_string())?;
        let id = e.file_name().to_string_lossy().to_string();
        if e.path().is_dir() && !defined.contains(&id) && only.is_none_or(|o| o.contains(&id)) {
            d.skipped.push(format!("{id} (build/x86/out/mml/mods/{id}: not a mod of this build, a removed one's \
                old output; not deployed: configure again to remove it)"));
        }
    }
    for id in only.unwrap_or(defined.as_slice()) {
        let src = mods.join(id);
        if !defined.contains(id) {
            if !src.is_dir() { d.skipped.push(format!("{id} (not a mod of this build)")); }
            continue;
        }
        if !src.is_dir() {
            d.skipped.push(format!("{id} (not built yet: build/x86/out/mml/mods/{id} is missing)"));
            continue;
        }
        copy_dir(&src, &game.join("mml").join("mods").join(id), Some(id), &mut d.copied, &mut d.kept)?;
        // its 64-bit half (the x64 preset's build: <id>/x64/), merged into the same folder
        let half = out64.join("mml").join("mods").join(id);
        if half.is_dir() {
            copy_dir(&half, &game.join("mml").join("mods").join(id), None, &mut d.copied, &mut d.kept)?;
        }
        d.mods.push(id.clone());
    }
    // the sidecar (build/x64/out/mml/sidecar), when the game is not running (its exe is locked while it runs)
    let side = out64.join("mml").join("sidecar");
    if side.is_dir() && only.is_none() {
        if running {
            d.skipped.push("mml/sidecar (the game is running: its sidecar's exe is locked; game_close, then deploy)".into());
        } else {
            copy_dir(&side, &game.join("mml").join("sidecar"), None, &mut d.copied, &mut d.kept)?;
        }
    }
    if let Ok(rd) = std::fs::read_dir(game.join("mml").join("mods")) {
        d.others = rd.flatten().filter(|e| e.path().is_dir())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .filter(|id| !defined.contains(id)).collect();
        d.others.sort();
    }
    Ok(d)
}

/// The mods the build defines (build/x86/out/mml/build_mods.txt, one id a line, written by CMake's configure from the
/// mml_add_mod / mml_add_files_mod calls). A folder in build/x86/out/mml/mods that is not listed is a removed mod's
/// old output: CMake never deletes a target's outputs when the target goes.
fn build_mods(out: &Path) -> Result<Vec<String>, String> {
    let list = out.join("mml").join("build_mods.txt");
    let text = std::fs::read_to_string(&list).map_err(|e| format!("{}: {e} (configure and build again: \
        cmake --preset x86, cmake --build --preset x86-release)", list.display()))?;
    Ok(text.lines().map(str::trim).filter(|l| !l.is_empty()).map(String::from).collect())
}
