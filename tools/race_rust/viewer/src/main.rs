mod map;
mod session;

use eframe::egui::{self, Color32, RichText, Vec2, vec2};
use eframe::glow::HasContext;
use map::{AMBER, CYAN, GREEN, MUTED, RED, Focus, Map};
use mml_race_kernels::search_telemetry::{self, Batch, Event, Phase, Route, Sample};
use session::{Course, Run, Settings, Tail};
use std::path::PathBuf;
use std::time::{Duration, Instant};

const PANEL: Color32 = Color32::from_rgb(19, 28, 38);
const TEXT: Color32 = Color32::from_rgb(230, 238, 245);

#[derive(Clone, Copy)]
enum Finished { Qualified, NoFinish, Cancelled, Failed }

struct Viewer {
    settings: Settings,
    renderer: String,
    course: Course,
    budget: u64,
    run: Option<Run>,
    tail: Option<Tail>,
    opened_path: String,
    route: Option<Route>,
    batches: Vec<Batch>,
    final_batch: Option<Batch>,
    finished: Option<Finished>,
    last_message: Option<Instant>,
    next_poll: Instant,
    error: Option<String>,
    dropped: usize,
    follow: bool,
    cursor: usize,
    selected: Option<usize>,
    trace_cursor: f32,
    map: Map,
}

impl Viewer {
    fn new(cc: &eframe::CreationContext<'_>, settings: Settings) -> Self {
        let mut visuals = egui::Visuals::dark();
        visuals.panel_fill = PANEL;
        visuals.window_fill = PANEL;
        visuals.override_text_color = Some(TEXT);
        visuals.selection.bg_fill = Color32::from_rgb(33, 95, 98);
        cc.egui_ctx.set_visuals(visuals);
        cc.egui_ctx.style_mut(|style| {
            style.spacing.item_spacing = vec2(9., 7.);
            style.spacing.button_padding = vec2(10., 5.);
        });
        let renderer = cc.gl.as_ref().map(|gl| unsafe { gl.get_parameter_string(eframe::glow::RENDERER) })
            .unwrap_or_else(|| "Unknown OpenGL renderer".into());
        eprintln!("Cold Search Viewer OpenGL renderer: {renderer}");
        let source = settings.source.clone();
        let auto = settings.auto;
        let mut app = Self { settings, renderer, course: Course::Countryside, budget: 300, run: None, tail: None,
            opened_path: String::new(), route: None, batches: Vec::new(), final_batch: None, finished: None,
            last_message: None, next_poll: Instant::now(), error: None, dropped: 0, follow: true, cursor: 0,
            selected: None, trace_cursor: 0.62, map: Map::default() };
        if let Some(path) = source { app.attach(path); }
        if let Some((course, budget)) = auto {
            app.course = course;
            app.budget = budget;
            app.start();
        }
        app
    }

    fn attach(&mut self, path: PathBuf) {
        self.opened_path = path.to_string_lossy().into_owned();
        self.tail = Some(Tail::new(path));
        self.route = None;
        self.batches.clear();
        self.final_batch = None;
        self.finished = None;
        self.last_message = None;
        self.next_poll = Instant::now();
        self.error = None;
        self.dropped = 0;
        self.follow = true;
        self.cursor = 0;
        self.selected = None;
        self.map.reset();
    }

    fn start(&mut self) {
        match Run::launch(&self.settings, self.course, self.budget) {
            Ok(run) => {
                self.attach(run.dir.join("telemetry.jsonl"));
                self.run = Some(run);
            }
            Err(error) => self.error = Some(error.to_string()),
        }
    }

    fn poll(&mut self, ctx: &egui::Context) {
        let now = Instant::now();
        if self.tail.is_none() && self.run.is_none() { return; }
        ctx.request_repaint_after(Duration::from_millis(150));
        if now < self.next_poll { return; }
        self.next_poll = now + Duration::from_millis(150);
        if let Some(tail) = &mut self.tail {
            match tail.poll() {
                Ok(events) => {
                    for event in events {
                        self.last_message = Some(now);
                        match event {
                            Event::Start { version, route } if version == search_telemetry::VERSION => self.route = Some(route),
                            Event::Start { version, .. } => {
                                self.error = Some(format!("Unsupported telemetry version {version}"));
                                self.tail = None;
                                break;
                            }
                            Event::Batch { batch } => {
                                self.batches.push(batch);
                                if self.follow { self.cursor = self.batches.len() - 1; self.selected = None; }
                            }
                            Event::Finish { batch, qualified, dropped } => {
                                self.final_batch = Some(batch);
                                self.finished = Some(if qualified { Finished::Qualified } else { Finished::NoFinish });
                                self.dropped = dropped;
                                self.tail = None;
                            }
                        }
                    }
                }
                Err(error) => {
                    self.error = Some(format!("Reading telemetry: {error}"));
                    self.tail = None;
                }
            }
        }
        if let Some(run) = &mut self.run {
            match run.child.try_wait() {
                Ok(None) => {},
                Ok(Some(status)) => {
                    if !status.success() && !matches!(self.finished, Some(Finished::Cancelled | Finished::NoFinish)) {
                        let log = std::fs::read_to_string(run.dir.join("solver.log")).unwrap_or_default();
                        let detail = log.lines().rev().find(|line| line.starts_with("Error:")).unwrap_or("See solver.log in the run folder");
                        self.error = Some(format!("Search exited with {status}. {detail}"));
                        self.finished = Some(Finished::Failed);
                    } else if self.finished.is_none() && self.tail.as_ref().is_none_or(|tail| !tail.path.is_file()) {
                        self.error = Some("Search exited without telemetry. Check the solver build and solver.log.".into());
                        self.finished = Some(Finished::Failed);
                        self.tail = None;
                    }
                    self.run = None;
                }
                Err(error) => self.error = Some(error.to_string()),
            }
        }
    }

    fn toolbar(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label(RichText::new("Cold search").size(30.).strong());
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.label(RichText::new(&self.renderer).monospace().size(11.).color(MUTED));
            });
        });
        ui.horizontal(|ui| {
            let running = self.run.is_some();
            ui.add_enabled_ui(!running, |ui| {
                egui::ComboBox::from_id_salt("course").selected_text(self.course.name()).width(150.).show_ui(ui, |ui| {
                    for course in Course::ALL { ui.selectable_value(&mut self.course, course, course.name()); }
                });
                ui.label("Budget");
                ui.add(egui::DragValue::new(&mut self.budget).range(15..=600).speed(1.).suffix(" s"));
                if ui.add(egui::Button::new(RichText::new("Start cold search").strong().color(map::PAPER))
                    .fill(CYAN)).clicked() { self.start(); }
            });
            if running && ui.button("Stop search").clicked() && let Some(run) = &mut self.run {
                match run.child.kill() {
                    Ok(()) => { self.finished = Some(Finished::Cancelled); self.tail = None; }
                    Err(error) => self.error = Some(error.to_string()),
                }
            }
            ui.separator();
            let enabled = self.run.is_none();
            ui.add_enabled(enabled, egui::TextEdit::singleline(&mut self.opened_path)
                .hint_text("Telemetry JSONL path").desired_width(260.));
            if ui.add_enabled(enabled && !self.opened_path.trim().is_empty(), egui::Button::new("Open stream")).clicked() {
                self.attach(PathBuf::from(self.opened_path.trim().trim_matches('"')));
            }
        });
        if let Some(error) = &self.error { ui.colored_label(RED, error); }
    }

    fn statistics(&mut self, ui: &mut egui::Ui) {
        let latest = self.final_batch.as_ref().or_else(|| self.batches.last());
        let (label, color) = match self.finished {
            Some(Finished::Qualified) => ("COMPLETE · QUALIFIED", GREEN),
            Some(Finished::NoFinish) => ("COMPLETE · NO QUALIFIED FINISH", AMBER),
            Some(Finished::Cancelled) => ("STOPPED", MUTED),
            Some(Finished::Failed) => ("FAILED", RED),
            None if latest.is_some() => ("SEARCHING", CYAN),
            None if self.tail.is_some() => ("WAITING FOR SEARCH", AMBER),
            None => ("READY", MUTED),
        };
        ui.label(RichText::new(label).size(12.).monospace().strong().color(color));
        if let Some(route) = &self.route {
            ui.heading(&route.name);
            ui.label(RichText::new(format!("{} gates  /  {} releases", route.gates.len(), route.releases)).color(MUTED));
            let elapsed = latest.map_or(0., |batch| batch.elapsed_s);
            ui.add(egui::ProgressBar::new((elapsed / route.budget_s as f64) as f32).fill(CYAN)
                .text(format!("{elapsed:.1} / {} s", route.budget_s)));
        }
        if let Some(batch) = latest {
            if let Some(leader) = &batch.leader {
                let mean = leader.times_s.iter().sum::<f64>() / leader.times_s.len() as f64;
                ui.label(RichText::new(format!("{mean:.3} s")).size(30.).color(GREEN).strong());
                ui.label(RichText::new("Confirmed mean across releases").size(12.).color(MUTED));
            } else {
                ui.label(RichText::new("Waiting for a confirmed finish").size(12.).color(MUTED));
            }
            ui.separator();
            metric(ui, "CUDA rollouts", format!("{} / {} batches", batch.cuda_rollouts, batch.cuda_batches));
            metric(ui, "CUDA kernel + sync", format!("{:.1} ms", batch.gpu_kernel_ms));
            metric(ui, "CUDA transfers", format!("{:.1} ms", batch.gpu_transfer_ms));
            if let Some(rollouts) = batch.rust_rollouts { metric(ui, "Rust rollouts", rollouts); }
            if let Some(pending) = batch.rust_pending { metric(ui, "Rust confirmation pending", pending); }
            metric(ui, "Generated proposals", batch.proposals);
            if self.dropped > 0 { metric(ui, "Dropped display updates", self.dropped); }
        }
        ui.separator();
        if let Some(batch) = self.batches.get(self.cursor) {
            let title = match batch.phase { Phase::Seed => "Seed candidates", Phase::Linked => "Linked search",
                Phase::Feasibility => "Feasibility seeds", Phase::Refine => "Full-route refinement" };
            ui.label(RichText::new(title).strong().color(AMBER));
            metric(ui, "Sweep / gate target", format!("{} / {}", batch.sweep + 1, batch.target_gates));
            metric(ui, "Nominal CUDA passes", format!("{} / {}", batch.batch_passed, batch.batch_policies));
            metric(ui, "CUDA road / pose rejects", batch.batch_off_road);
            ui.add_space(4.);
            ui.label(RichText::new("Sampled candidates").strong());
            for (i, candidate) in batch.candidates.iter().enumerate() {
                let (desc, color) = if let Some(time) = candidate.time_s { (format!("{time:.3} s"), GREEN) }
                    else if let Some(tick) = candidate.off_road_tick { (format!("Road flag · tick {tick}"), RED) }
                    else { ("Target not reached".into(), AMBER) };
                let text = RichText::new(format!("{desc:<23} {:>2}/{:<2}", candidate.gates, batch.target_gates))
                    .monospace().size(11.).color(color);
                if ui.selectable_label(self.selected == Some(i), text).clicked() {
                    self.selected = Some(i);
                    self.map.focus = Some(Focus::Candidate(candidate.end));
                }
            }
        }
        ui.add_space(6.);
        ui.label(RichText::new("OpenGL display · CUDA screening · Rust verification").size(11.).color(MUTED));
        ui.label(RichText::new("OptiX / Tensor: idle in this search").size(11.).color(MUTED));
    }

    fn timeline(&mut self, ui: &mut egui::Ui) {
        if self.batches.is_empty() { return; }
        ui.horizontal(|ui| {
            if ui.checkbox(&mut self.follow, "Follow latest").changed() && self.follow {
                self.cursor = self.batches.len() - 1;
                self.selected = None;
            }
            let last = self.batches.len() - 1;
            if ui.add(egui::Slider::new(&mut self.cursor, 0..=last).show_value(false).trailing_fill(true)).changed() {
                self.follow = self.cursor == last;
                self.selected = None;
            }
            ui.monospace(format!("Batch {}/{} · {:.2} s", self.cursor + 1, last + 1, self.batches[self.cursor].elapsed_s));
            if self.finished.is_none() && let Some(at) = self.last_message {
                ui.label(RichText::new(format!("Update {:.1} s ago", at.elapsed().as_secs_f32())).color(MUTED));
            }
        });
        let parent = self.batches[self.cursor].parent.as_ref();
        if let Some(trace) = parent.filter(|trace| !trace.samples.is_empty()) {
            ui.horizontal(|ui| {
                ui.label("Parent simulation");
                ui.add(egui::Slider::new(&mut self.trace_cursor, 0.0..=1.0).show_value(false));
                let sample = sample_at(&trace.samples, self.trace_cursor).unwrap();
                ui.monospace(format!("{:5.1} km/h   Gear {}   Gas {:3.0}%   Brake {:3.0}%   Steer {:+.1}°   Tick {}",
                    sample.speed_kmh, sample.gear, sample.throttle * 100., sample.brake * 100., sample.steer.to_degrees(), sample.tick));
            });
        }
    }
}

impl eframe::App for Viewer {
    fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        self.poll(ctx);
        egui::TopBottomPanel::top("toolbar").frame(egui::Frame::new().fill(PANEL).inner_margin(14.)).show(ctx, |ui| self.toolbar(ui));
        egui::SidePanel::right("stats").exact_width(290.).frame(egui::Frame::new().fill(PANEL).inner_margin(14.)).show(ctx, |ui| {
            egui::ScrollArea::vertical().show(ui, |ui| self.statistics(ui));
        });
        egui::CentralPanel::default().frame(egui::Frame::new().fill(PANEL).inner_margin(12.)).show(ctx, |ui| {
            if self.route.is_none() {
                ui.centered_and_justified(|ui| {
                    ui.label(RichText::new("Start a route or open a telemetry stream").color(MUTED).size(17.));
                });
                return;
            }
            ui.horizontal_wrapped(|ui| {
                if ui.button("Fit route").clicked() { self.map.focus = Some(Focus::Route); }
                if ui.button("Fit active window").clicked() { self.map.focus = Some(Focus::Active); }
                ui.separator();
                ui.checkbox(&mut self.map.layers.surface, "Mesh");
                ui.checkbox(&mut self.map.layers.edges, "Edges");
                ui.checkbox(&mut self.map.layers.corridor, "Proposal limits");
                ui.checkbox(&mut self.map.layers.gates, "Gates");
                ui.checkbox(&mut self.map.layers.candidates, "Candidates");
                ui.checkbox(&mut self.map.layers.wheels, "Wheels");
            });
            self.timeline(ui);
            ui.horizontal_wrapped(|ui| {
                ui.colored_label(CYAN, "Rust parent rollout");
                ui.colored_label(GREEN, "Confirmed guide / CUDA pass");
                ui.colored_label(AMBER, "Active window / braking");
                ui.colored_label(RED, "CUDA road / pose reject");
                ui.label(RichText::new("Drag to pan · scroll to zoom").color(MUTED).size(11.));
            });
            let batch = self.batches.get(self.cursor);
            let leader = if self.follow { self.final_batch.as_ref().or(batch) } else { batch }.and_then(|b| b.leader.as_ref());
            let selected_sample = batch.and_then(|b| b.parent.as_ref()).and_then(|trace| sample_at(&trace.samples, self.trace_cursor));
            self.map.draw(ui, self.route.as_ref().unwrap(), batch, leader, selected_sample, self.selected);
        });
    }
}

fn sample_at(samples: &[Sample], percent: f32) -> Option<Sample> {
    samples.get((samples.len().saturating_sub(1) as f32 * percent).round() as usize).copied()
}

fn metric(ui: &mut egui::Ui, name: &str, value: impl std::fmt::Display) {
    ui.horizontal(|ui| {
        ui.label(RichText::new(name).color(MUTED).size(12.));
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            ui.label(RichText::new(value.to_string()).monospace().size(12.));
        });
    });
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let settings = Settings::parse()?;
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size(Vec2::new(1450., 890.))
            .with_min_inner_size(Vec2::new(940., 625.)),
        ..eframe::NativeOptions::default()
    };
    eframe::run_native("Mafia • Cold Search Viewer", options, Box::new(move |cc| Ok(Box::new(Viewer::new(cc, settings)))))?;
    Ok(())
}
