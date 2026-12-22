//! Optional source annotations from tools/kb_mafia_re.py. Source stays in the
//! local checkout. A 1.0 hit is always labelled as a cross-build reference.
use serde::Deserialize;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::path::{Component, Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::SystemTime;

#[derive(Deserialize)]
struct Location {
    file: String,
    line: usize,
    kind: String,
    span: Option<[usize; 2]>,
}

#[derive(Deserialize)]
struct Sdk {
    field: String,
    va10: Option<u32>,
    start10: bool,
}

#[derive(Deserialize)]
pub struct Entry {
    pub va: u32,
    pub name: String,
    score: Option<String>,
    locations: Vec<Location>,
    sdk: Vec<Sdk>,
    va10: Option<u32>,
    how: Option<String>,
    confidence: Option<String>,
}

#[derive(Deserialize)]
pub struct Index {
    format: u32,
    revision: String,
    files: BTreeMap<String, String>,
    modules: BTreeMap<String, Vec<Entry>>,
    #[serde(skip)]
    root: PathBuf,
}

struct Cached {
    path: PathBuf,
    stamp: (SystemTime, u64),
    index: Arc<Index>,
}

static CACHE: Mutex<Option<Cached>> = Mutex::new(None);

pub fn get() -> Result<Option<Arc<Index>>, String> {
    let root = crate::game::repo_root().ok_or("cannot find repository")?.join("re");
    let path = root.join("mafia-re.local.json");
    let mut cache = CACHE.lock().map_err(|_| "source map cache unavailable")?;
    let info = match path.metadata() {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            *cache = None;
            return Ok(None);
        }
        v => v.map_err(|e| e.to_string())?,
    };
    let stamp = (info.modified().map_err(|e| e.to_string())?, info.len());
    if let Some(c) = &*cache {
        if c.path == path && c.stamp == stamp {
            return Ok(Some(c.index.clone()));
        }
    }
    let mut data: Index = serde_json::from_slice(&std::fs::read(&path).map_err(|e| e.to_string())?)
        .map_err(|e| format!("invalid Mafia-RE index: {e}"))?;
    if data.format != 1 || data.revision.len() != 40 || !data.revision.bytes().all(|c| c.is_ascii_hexdigit()) {
        return Err("refresh the local source map with python tools/kb_mafia_re.py".into());
    }
    data.root = root.join("ext/mafia-re");
    let index = Arc::new(data);
    *cache = Some(Cached { path, stamp, index: index.clone() });
    Ok(Some(index))
}

impl Entry {
    // Only a recorded twin or an explicit SDK address at a 1.0 function
    // start can identify that build. Never infer a match by proximity.
    fn older(&self) -> Option<u32> {
        self.va10.or_else(|| self.sdk.iter().find(|x| x.start10).and_then(|x| x.va10))
    }

    pub fn address(&self, build: &str) -> Option<u32> {
        match build {
            "1.2" => Some(self.va),
            "1.0" => self.older(),
            _ => None,
        }
    }

    fn summary(&self, module: &str) -> Value {
        let mut v = json!({
            "module": module, "address": format!("{:08X}", self.va), "name": self.name,
            "reccmp_12": self.score, "sdk": self.sdk.iter().map(|s| s.field.as_str()).collect::<Vec<_>>()
        });
        if let Some(a) = self.older() {
            v["address_10"] = json!(format!("{a:08X}"));
            v["mapping_10"] = json!(self.how.as_deref().unwrap_or("SDK only"));
            if let Some(c) = &self.confidence {
                v["twin_score"] = json!(c);
            }
        }
        if let Some(l) = self.locations.first() {
            v["marker"] = json!(l.kind);
            v["source"] = json!(format!("{}:{}", l.file, l.line));
        }
        v
    }
}

fn source_path(root: &Path, relative: &str) -> Result<PathBuf, String> {
    let rel = Path::new(relative);
    if !rel.components().all(|c| matches!(c, Component::Normal(_)))
        || !matches!(rel.extension().and_then(|e| e.to_str()), Some("cpp" | "h" | "hpp" | "c" | "inl" | "inc"))
    {
        return Err("invalid source map path".into());
    }
    let root = root.canonicalize().map_err(|e| e.to_string())?;
    let actual = root.join(rel).canonicalize().map_err(|e| e.to_string())?;
    if !actual.starts_with(root) {
        return Err("source map path outside checkout".into());
    }
    Ok(actual)
}

impl Index {
    pub fn at(&self, module: &str, build: &str, address: u32) -> Option<&Entry> {
        let rows = self.modules.get(module)?;
        match build {
            "1.2" => rows.binary_search_by_key(&address, |r| r.va).ok().map(|i| &rows[i]),
            "1.0" => rows.iter().find(|r| r.older() == Some(address)),
            _ => None,
        }
    }

    pub fn named(&self, build: &str, key: &str) -> Result<Option<(&str, &Entry)>, String> {
        let mut hit = None;
        for (module, rows) in &self.modules {
            for entry in rows {
                if entry.address(build).is_some() && !key.is_empty()
                    && (entry.name.eq_ignore_ascii_case(key)
                        || entry.sdk.iter().any(|s| s.field.eq_ignore_ascii_case(key))) {
                    if hit.is_some() {
                        return Err("ambiguous Mafia-RE name, select an address with kb_search".into());
                    }
                    hit = Some((module.as_str(), entry));
                }
            }
        }
        Ok(hit)
    }

    fn read(&self, file: &str) -> Result<String, String> {
        let digest = self.files.get(file).ok_or("file absent from source inventory")?;
        let data = std::fs::read(source_path(&self.root, file)?).map_err(|e| e.to_string())?;
        if format!("{:x}", Sha256::digest(&data)) != *digest {
            return Err(format!("changed source {file}, refresh with python tools/kb_mafia_re.py"));
        }
        Ok(String::from_utf8_lossy(&data).trim_start_matches('\u{feff}').to_string())
    }

    pub fn describe(&self, module: &str, entry: &Entry, build: &str, code: bool, limit: usize) -> Value {
        let mut out = entry.summary(module);
        out["revision"] = json!(self.revision);
        out["source_build"] = json!("1.2");
        if build == "1.0" {
            out["reference_only"] = json!("1.2 source via a 1.0 mapping. Verify the native 1.0 code.");
        }
        let locations: Vec<_> = entry.locations.iter().map(|l|
            json!({"file": l.file, "marker_line": l.line, "kind": l.kind, "body_lines": l.span})
        ).collect();
        out["locations"] = json!(locations);
        if !code { return out; }
        let bodies: Vec<_> = entry.locations.iter().filter(|l| l.span.is_some()).collect();
        if bodies.len() != 1 || matches!(entry.score.as_deref(), Some("missing" | "stub")) {
            out["code_unavailable"] = json!(if bodies.len() > 1 {
                "multiple definitions share this address. Inspect the individual markers"
            } else { "no unambiguous definition at this marker" });
            return out;
        }
        let loc = bodies[0];
        let [lo, hi] = loc.span.unwrap();
        match self.read(&loc.file) {
            Ok(text) => {
                let lines: Vec<_> = text.lines().collect();
                if lo > loc.line && lo <= hi && hi <= lines.len() {
                    let last = hi.min((lo - 1).saturating_add(limit));
                    out["code"] = json!(lines[lo - 1..last].join("\n"));
                    if last < hi { out["remaining_lines"] = json!(hi - last); }
                } else {
                    out["code_unavailable"] = json!("invalid line range in source map");
                }
            }
            Err(e) => out["code_unavailable"] = json!(e),
        }
        out
    }

    pub fn search(&self, query: &str, module: Option<&str>, limit: usize) -> Value {
        let q = query.strip_prefix("0x").unwrap_or(query);
        let mut hits = Vec::new();
        for (name, rows) in &self.modules {
            if module.is_some_and(|x| !name.eq_ignore_ascii_case(x)) { continue; }
            for r in rows {
                if r.name.to_lowercase().contains(query)
                    || r.sdk.iter().any(|s| s.field.to_lowercase().contains(query))
                    || r.locations.iter().any(|s| s.file.to_lowercase().contains(query))
                    || format!("{:08x}", r.va).contains(q)
                    || r.older().is_some_and(|v| format!("{v:08x}").contains(q)) {
                    let exact = r.name.eq_ignore_ascii_case(query)
                        || r.sdk.iter().any(|s| s.field.eq_ignore_ascii_case(query))
                        || u32::from_str_radix(q, 16).is_ok_and(|n| n == r.va || Some(n) == r.older());
                    hits.push((!exact, name, r));
                }
            }
        }
        hits.sort_by_key(|h| h.0);
        let rows: Vec<_> = hits.into_iter().take(limit).map(|(_, m, r)| r.summary(m)).collect();
        json!({"revision": self.revision, "matches": rows})
    }

    // Opt-in literal search also covers unmarked helpers, declarations and headers.
    pub fn text(&self, query: &str, limit: usize) -> Value {
        let mut hits = Vec::new();
        let mut unreadable = Vec::new();
        'files: for file in self.files.keys() {
            if hits.len() >= limit { break; }
            match self.read(file) {
                Ok(text) => {
                    for (i, line) in text.lines().enumerate() {
                        if line.to_lowercase().contains(query) {
                            hits.push(json!({"file": file, "line": i+1, "text": line.trim().chars().take(320).collect::<String>()}));
                            if hits.len() >= limit { break 'files; }
                        }
                    }
                }
                Err(e) => unreadable.push((file, e)),
            }
        }
        json!({"matches": hits, "unavailable": unreadable})
    }
}
