use mml_race_kernels::search_telemetry::Event;
use std::fs::{File, OpenOptions};
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{SystemTime, UNIX_EPOCH};

#[derive(Clone, Copy, PartialEq)]
pub enum Course { Countryside, Forest, FairPlay }

impl Course {
    pub const ALL: [Self; 3] = [Self::Countryside, Self::Forest, Self::FairPlay];

    pub fn name(self) -> &'static str {
        match self { Self::Countryside => "Countryside", Self::Forest => "Forest", Self::FairPlay => "Fair Play" }
    }

    pub fn id(self) -> &'static str {
        match self { Self::Countryside => "countryside", Self::Forest => "forest", Self::FairPlay => "fair-play" }
    }
}

pub struct Settings {
    pub workspace: PathBuf,
    pub fixtures: PathBuf,
    pub solver: PathBuf,
    pub image: PathBuf,
    pub source: Option<PathBuf>,
    pub auto: Option<(Course, u64)>,
}

impl Settings {
    pub fn parse() -> Result<Self, Box<dyn std::error::Error>> {
        let exe = std::env::current_exe()?;
        let cwd = std::env::current_dir()?;
        let root = cwd.ancestors().chain(exe.ancestors())
            .find(|path| path.join("tools/race_rust/Cargo.toml").is_file());
        let mut workspace = root.map(Path::to_path_buf);
        let mut fixtures = None;
        let mut solver = None;
        let mut image = None;
        let mut source = None;
        let mut auto = None;
        let mut args = std::env::args_os().skip(1);
        while let Some(arg) = args.next() {
            let mut value = || args.next().ok_or_else(|| format!("Missing value for {}", arg.to_string_lossy()));
            match arg.to_str() {
                Some("--workspace") => workspace = Some(PathBuf::from(value()?)),
                Some("--fixtures") => fixtures = Some(PathBuf::from(value()?)),
                Some("--solver") => solver = Some(PathBuf::from(value()?)),
                Some("--image") => image = Some(PathBuf::from(value()?)),
                Some("--open") => source = Some(PathBuf::from(value()?)),
                Some("--start") => {
                    let id = value()?;
                    let course = Course::ALL.into_iter().find(|course| id == course.id()).ok_or("Unknown route")?;
                    let seconds = value()?.to_string_lossy().parse()?;
                    if !(15..=600).contains(&seconds) { return Err("Search budget must be 15 to 600 seconds".into()); }
                    auto = Some((course, seconds));
                }
                _ => return Err(format!("Unknown argument {}", arg.to_string_lossy()).into()),
            }
        }
        if source.is_some() && auto.is_some() { return Err("Choose either --open or --start".into()); }
        let workspace = workspace.ok_or("Set --workspace to the MafiaModLoader checkout")?;
        let workspace = std::fs::canonicalize(workspace)?;
        let sibling = exe.with_file_name("race-rollout.exe");
        let solver = solver.unwrap_or_else(|| {
            if sibling.is_file() { sibling } else { workspace.join("tools/race_rust/target/release/race-rollout.exe") }
        });
        Ok(Self {
            fixtures: fixtures.unwrap_or_else(|| workspace.join("build/joint-cold-20261202")),
            image: image.unwrap_or_else(|| workspace.join("build/shared-rollouts-20261202/resident-spread.cubin")),
            workspace, solver, source, auto,
        })
    }
}

pub struct Run {
    pub dir: PathBuf,
    pub child: Child,
}

impl Run {
    pub fn launch(settings: &Settings, course: Course, budget: u64) -> Result<Self, Box<dyn std::error::Error>> {
        let course_files = match course {
            Course::Countryside => ("countryside-native-asphalt.json", "countryside-feasible-request.json"),
            Course::Forest => ("forest-calibrated.json", "forest-request.json"),
            Course::FairPlay => ("fair-play-prepared.json", "fair-play-prepared.json"),
        };
        let scene = settings.fixtures.join(course_files.0);
        let request = settings.fixtures.join(course_files.1);
        let expect_file = |path: &Path| -> io::Result<PathBuf> {
            if path.is_file() { std::fs::canonicalize(path) }
            else { Err(io::Error::new(io::ErrorKind::NotFound, format!("Missing {}", path.display()))) }
        };
        let solver = expect_file(&settings.solver)?;
        let scene = expect_file(&scene)?;
        let request = expect_file(&request)?;
        let image = expect_file(&settings.image)?;
        let stamp = SystemTime::now().duration_since(UNIX_EPOCH)?.as_millis();
        let root = settings.workspace.join("build/race-search-runs");
        std::fs::create_dir_all(&root)?;
        let dir = root.join(format!("{}-{stamp}-{}", course.id(), std::process::id()));
        std::fs::create_dir(&dir)?;
        std::fs::create_dir(dir.join("confirmed"))?;
        let workers = std::thread::available_parallelism().map_or(1, usize::from).min(4);
        let new_file = |name| OpenOptions::new().write(true).create_new(true).open(dir.join(name));
        let mut command = Command::new(solver);
        command.current_dir(&settings.workspace)
            .env("MML_JOINT_TELEMETRY", dir.join("telemetry.jsonl"))
            .env("MML_JOINT_ROUTE_LABEL", course.name())
            .env("MML_JOINT_CONFIRM_WORKERS", workers.to_string())
            .env("MML_JOINT_EVIDENCE", dir.join("confirmed"))
            .stdout(new_file("report.json")?).stderr(new_file("solver.log")?);
        if course == Course::FairPlay {
            command.args(["fair-play", "joint-prepared"]).arg(request).arg(dir.join("plan.json"))
                .arg(image).arg(budget.to_string()).stdin(Stdio::null());
        } else {
            command.arg("route-joint").arg(scene).arg(budget.to_string()).arg(image)
                .stdin(File::open(request)?);
        }
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            command.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
        }
        let child = command.spawn()?;
        Ok(Self { dir, child })
    }
}

pub struct Tail {
    pub path: PathBuf,
    file: Option<File>,
    partial: Vec<u8>,
}

impl Tail {
    pub fn new(path: PathBuf) -> Self { Self { path, file: None, partial: Vec::new() } }

    pub fn poll(&mut self) -> Result<Vec<Event>, Box<dyn std::error::Error>> {
        if self.file.is_none() {
            match File::open(&self.path) {
                Ok(file) => self.file = Some(file),
                Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
                Err(error) => return Err(error.into()),
            }
        }
        let file = self.file.as_mut().unwrap();
        file.take(2 * 1024 * 1024).read_to_end(&mut self.partial)?;
        split_events(&mut self.partial)
    }
}

fn split_events(partial: &mut Vec<u8>) -> Result<Vec<Event>, Box<dyn std::error::Error>> {
    let Some(end) = partial.iter().rposition(|&b| b == b'\n') else {
        if partial.len() > 8 * 1024 * 1024 { return Err("Telemetry record exceeds 8 MiB".into()); }
        return Ok(Vec::new());
    };
    let events = partial[..end].split(|&b| b == b'\n').map(serde_json::from_slice)
        .collect::<Result<Vec<_>, _>>()?;
    partial.drain(..=end);
    Ok(events)
}

#[cfg(test)]
#[test]
fn consumes_each_complete_packet_only_once() {
    use mml_race_kernels::search_telemetry::Batch;
    let data = serde_json::to_vec(&Event::Batch { batch: Batch { cuda_batches: 2, ..Batch::default() } }).unwrap();
    let halfway = data.len() / 2;
    let mut buffer = data[..halfway].to_vec();
    assert!(split_events(&mut buffer).unwrap().is_empty());
    buffer.extend_from_slice(&data[halfway..]);
    buffer.push(b'\n');
    buffer.extend_from_slice(&data[..halfway]);
    let complete = split_events(&mut buffer).unwrap();
    assert!(matches!(complete.as_slice(), [Event::Batch { batch }] if batch.cuda_batches == 2));
    assert_eq!(buffer, data[..halfway]);
    assert!(split_events(&mut buffer).unwrap().is_empty());
}
