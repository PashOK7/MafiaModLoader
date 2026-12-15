use eframe::egui::{self, Color32, Mesh, Painter, Pos2, Rect, Shape, Stroke, vec2};
use mml_race_kernels::search_telemetry::{Batch, Point, Route, Sample, Trace};
use std::sync::Arc;

pub const PAPER: Color32 = Color32::from_rgb(12, 19, 26);
pub const CYAN: Color32 = Color32::from_rgb(112, 225, 222);
pub const GREEN: Color32 = Color32::from_rgb(137, 236, 164);
pub const AMBER: Color32 = Color32::from_rgb(255, 190, 104);
pub const RED: Color32 = Color32::from_rgb(246, 119, 111);
pub const MUTED: Color32 = Color32::from_rgb(160, 177, 194);
const GRID: Color32 = Color32::from_rgb(25, 36, 48);

pub struct Layers {
    pub surface: bool,
    pub edges: bool,
    pub corridor: bool,
    pub gates: bool,
    pub candidates: bool,
    pub wheels: bool,
}

impl Default for Layers {
    fn default() -> Self {
        Self { surface: true, edges: true, corridor: false, gates: true, candidates: true, wheels: true }
    }
}

#[derive(Clone, Copy, PartialEq)]
struct View {
    rect: Rect,
    center: Point,
    scale: f32,
}

impl View {
    fn to_screen(self, [x, z]: Point) -> Pos2 {
        self.rect.center() + vec2(x - self.center[0], self.center[1] - z) * self.scale
    }

    fn to_world(self, p: Pos2) -> Point {
        let delta = (p - self.rect.center()) / self.scale;
        [self.center[0] + delta.x, self.center[1] - delta.y]
    }

    fn fit(rect: Rect, points: impl Iterator<Item = Point>) -> Self {
        let mut min = [f32::INFINITY; 2];
        let mut max = [f32::NEG_INFINITY; 2];
        for [x, z] in points {
            min = [min[0].min(x), min[1].min(z)];
            max = [max[0].max(x), max[1].max(z)];
        }
        if !min[0].is_finite() { return Self { rect, center: [0.; 2], scale: 1. }; }
        let center = [(min[0] + max[0]) * 0.5, (min[1] + max[1]) * 0.5];
        let scale = ((rect.width() - 112.).max(40.) / (max[0] - min[0]).max(12.))
            .min((rect.height() - 112.).max(40.) / (max[1] - min[1]).max(12.));
        Self { rect, center, scale }
    }
}

#[derive(Clone, Copy)]
pub enum Focus { Route, Active, Candidate(Point) }

#[derive(Default)]
pub struct Map {
    pub layers: Layers,
    pub focus: Option<Focus>,
    view: Option<View>,
    pavement: Option<(View, Arc<Mesh>)>,
}

impl Map {
    pub fn reset(&mut self) {
        self.view = None;
        self.pavement = None;
        self.focus = None;
    }

    pub fn draw(&mut self, ui: &mut egui::Ui, route: &Route, batch: Option<&Batch>,
                leader: Option<&mml_race_kernels::search_telemetry::Leader>, sample: Option<Sample>,
                selected: Option<usize>) {
        let size = ui.available_size().max(vec2(300., 245.));
        let (response, painter) = ui.allocate_painter(size, egui::Sense::drag());
        let rect = response.rect;
        let painter = painter.with_clip_rect(rect);
        painter.rect_filled(rect, 9., PAPER);
        let route_view = || View::fit(rect, route.stations.iter().flat_map(|row| row.iter().copied()));
        let mut view = match (self.focus.take(), self.view) {
            (Some(Focus::Route), _) | (_, None) => route_view(),
            (Some(Focus::Active), Some(_)) => {
                let focus = batch.and_then(|batch| batch.windows.first());
                if let Some(&[from, to]) = focus.filter(|[from, to]| from <= to && *to < route.stations.len()) {
                    View::fit(rect, route.stations[from..=to].iter().flat_map(|row| row.iter().copied()))
                } else { route_view() }
            }
            (Some(Focus::Candidate(center)), Some(current)) => View { center, scale: current.scale.max(4.), rect },
            (None, Some(current)) => View { rect, ..current },
        };
        if response.dragged() {
            let dx = ui.input(|input| input.pointer.delta()) / view.scale;
            view.center[0] -= dx.x;
            view.center[1] += dx.y;
        }
        if response.hovered() && let Some(p) = response.hover_pos() {
            let scroll = ui.input(|input| input.smooth_scroll_delta.y);
            if scroll != 0. {
                let anchor = view.to_world(p);
                view.scale = (view.scale * (scroll * 0.005).exp()).clamp(0.025, 140.);
                let shifted = view.to_world(p);
                view.center[0] += anchor[0] - shifted[0];
                view.center[1] += anchor[1] - shifted[1];
            }
        }
        self.view = Some(view);
        self.grid(&painter, view);
        if self.layers.surface { self.surface(&painter, view, route); }

        // The sampled ribbon is drawn over the triangles so gaps between the two remain visible.
        let center: Vec<_> = route.stations.iter().map(|row| view.to_screen(row[0])).collect();
        painter.add(Shape::line(center, Stroke::new(0.8, Color32::from_rgb(70, 87, 107))));
        if self.layers.edges {
            for side in [1, 2] {
                let edge = route.stations.iter().map(|row| view.to_screen(row[side])).collect();
                painter.add(Shape::line(edge, Stroke::new(1.35, MUTED)));
            }
        }
        if self.layers.corridor {
            for side in [0, 1] {
                for pair in route.proposal_bounds.windows(2).step_by(2) {
                    painter.line_segment([view.to_screen(pair[0][side]), view.to_screen(pair[1][side])], Stroke::new(1., AMBER));
                }
            }
        }
        if let Some(batch) = batch {
            for &[from, to] in &batch.windows {
                if from > to || to >= route.stations.len() { continue; }
                let line = route.stations[from..=to].iter().map(|row| view.to_screen(row[0])).collect();
                painter.add(Shape::line(line, Stroke::new(7., Color32::from_rgba_unmultiplied(255, 180, 90, 77))));
            }
            if self.layers.candidates {
                for (i, candidate) in batch.candidates.iter().enumerate() {
                    let color = if candidate.time_s.is_some() { GREEN }
                        else if candidate.off_road_tick.is_some() { RED } else { AMBER };
                    let highlight = selected == Some(i);
                    for span in &candidate.guide {
                        let points = span.points.iter().map(|&point| view.to_screen(point)).collect();
                        painter.add(Shape::line(points, Stroke::new(if highlight { 2.8 } else { 1.2 },
                            if highlight { color } else { color.gamma_multiply(0.32) })));
                    }
                    let at = view.to_screen(candidate.end);
                    painter.circle_filled(at, if highlight { 5. } else { 2.6 }, color);
                    if highlight { painter.circle_stroke(at, 8., Stroke::new(1.2, color)); }
                }
            }
        }
        if self.layers.gates {
            for (i, &gate) in route.gates.iter().enumerate() {
                let [a, b] = gate.map(|point| view.to_screen(point));
                if !rect.intersects(Rect::from_two_pos(a, b).expand(20.)) { continue; }
                let timed = route.timing_gate == Some(i);
                let color = if timed { AMBER } else { Color32::from_rgb(113, 143, 172) };
                painter.line_segment([a, b], Stroke::new(if timed { 2.5 } else { 1.0 }, color));
                if timed || view.scale > 1.6 || (i % 5 == 0) {
                    painter.text(b + vec2(5., -4.), egui::Align2::LEFT_BOTTOM,
                        if timed { "START".into() } else { (i + 1).to_string() }, egui::FontId::monospace(11.), color);
                }
            }
        }
        if let Some(leader) = leader {
            let line = leader.guide.iter().map(|&p| view.to_screen(p)).collect();
            painter.add(Shape::line(line, Stroke::new(2.5, GREEN)));
        }
        if let Some(trace) = batch.and_then(|batch| batch.parent.as_ref()) {
            self.trace(&painter, view, trace, sample);
        }
        self.scale_bar(&painter, view);
    }

    fn grid(&self, painter: &Painter, view: View) {
        let min = view.to_world(view.rect.left_bottom());
        let max = view.to_world(view.rect.right_top());
        let step = spacing(58. / view.scale);
        for axis in 0..2 {
            let first = (min[axis] / step).ceil() as i32;
            let end = (max[axis] / step).floor() as i32;
            for i in first..=end.min(first + 100) {
                let mut a = min;
                let mut b = max;
                a[axis] = i as f32 * step;
                b[axis] = a[axis];
                painter.line_segment([view.to_screen(a), view.to_screen(b)], Stroke::new(0.7, GRID));
            }
        }
    }

    fn surface(&mut self, painter: &Painter, view: View, route: &Route) {
        if self.pavement.as_ref().is_none_or(|(last, _)| *last != view) {
            let mut mesh = Mesh::default();
            for tri in &route.pavement {
                let points = tri.corners.map(|p| view.to_screen(p));
                let bounds = Rect::from_two_pos(points[0], points[1]).union(Rect::from_two_pos(points[0], points[2]));
                if !view.rect.intersects(bounds) { continue; }
                let color = match tri.material {
                    1 => Color32::from_rgb(36, 55, 66),
                    4 => Color32::from_rgb(72, 60, 49),
                    _ if route.materials.contains(&tri.material) => Color32::from_rgb(44, 66, 59),
                    _ => Color32::from_rgb(43, 36, 46),
                };
                let offset = mesh.vertices.len() as u32;
                for p in points { mesh.colored_vertex(p, color); }
                mesh.add_triangle(offset, offset + 1, offset + 2);
            }
            self.pavement = Some((view, Arc::new(mesh)));
        }
        if let Some((_, mesh)) = &self.pavement { painter.add(Shape::Mesh(mesh.clone())); }
    }

    fn trace(&self, painter: &Painter, view: View, trace: &Trace, selected: Option<Sample>) {
        if self.layers.wheels {
            for w in 0..4 {
                let points = trace.samples.iter().map(|sample| view.to_screen(sample.wheels[w])).collect();
                painter.add(Shape::line(points, Stroke::new(1., CYAN.gamma_multiply(0.5))));
            }
        }
        for pair in trace.samples.windows(2) {
            let color = if pair[1].brake > 0.04 { AMBER } else { CYAN };
            painter.line_segment([view.to_screen(pair[0].center), view.to_screen(pair[1].center)], Stroke::new(1.8, color));
        }
        if let Some(sample) = selected {
            let at = view.to_screen(sample.center);
            painter.circle_stroke(at, 7., Stroke::new(2., CYAN));
            if self.layers.wheels {
                for point in sample.wheels { painter.circle_filled(view.to_screen(point), 2.5, CYAN); }
            }
        }
    }

    fn scale_bar(&self, painter: &Painter, view: View) {
        let metres = spacing(70. / view.scale);
        let start = view.rect.left_bottom() + vec2(18., -17.);
        let end = start + vec2(metres * view.scale, 0.);
        painter.line_segment([start, end], Stroke::new(2., MUTED));
        painter.text(start + vec2(0., -5.), egui::Align2::LEFT_BOTTOM,
            format!("{metres} m"), egui::FontId::monospace(11.), MUTED);
    }
}

fn spacing(target: f32) -> f32 {
    let order = 10_f32.powf(target.log10().floor());
    [5., 2., 1.].into_iter().map(|n| n * order).find(|&n| n <= target).unwrap_or(order)
}

#[cfg(test)]
#[test]
fn draws_contact_mesh_and_changes_zoom_for_an_active_window() {
    use egui::{CentralPanel, Context, RawInput, pos2};
    use mml_race_kernels::search_telemetry::Pavement;

    let context = Context::default();
    let input = || RawInput { screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(900., 650.))), ..RawInput::default() };
    let mut map = Map::default();
    let route = Route {
        name: "Fixture".into(), budget_s: 30, releases: 1, timing_gate: Some(0),
        stations: [0., 10., 20., 500.].map(|x| [[x, 0.], [x, -3.], [x, 3.]]).to_vec(),
        proposal_bounds: Vec::new(), gates: vec![[[10., -3.], [10., 3.]]],
        pavement: vec![Pavement { corners: [[0., -3.], [0., 3.], [10., 3.]], material: 1 }],
        materials: vec![1],
    };
    let batch = Batch { windows: vec![[0, 2]], ..Batch::default() };
    let output = context.run(input(), |ctx| {
        CentralPanel::default().show(ctx, |ui| map.draw(ui, &route, Some(&batch), None, None, None));
    });
    assert!(output.shapes.iter().any(|entry| matches!(&entry.shape, Shape::Mesh(mesh) if mesh.indices.len() == 3)));
    let wide = map.view.unwrap();
    map.focus = Some(Focus::Active);
    let _ = context.run(input(), |ctx| {
        CentralPanel::default().show(ctx, |ui| map.draw(ui, &route, Some(&batch), None, None, None));
    });
    let active = map.view.unwrap();
    assert_eq!(active.center, [10., 0.]);
    assert!(active.scale > wide.scale * 5.);
    let point = [10., 2.];
    assert!(active.to_world(active.to_screen(point)).into_iter().zip(point).all(|(a, b)| (a - b).abs() < 1e-4));
}

#[cfg(test)]
#[test]
#[ignore = "requires captured search streams; set MML_VIEWER_STREAMS"]
fn recorded_route_draws_mesh_and_candidate_trajectories() {
    use crate::session::Tail;
    use mml_race_kernels::search_telemetry::Event;
    let paths = std::env::var_os("MML_VIEWER_STREAMS").expect("set the recorded stream paths");
    for path in std::env::split_paths(&paths) {
        assert!(path.is_file(), "{}", path.display());
        let mut tail = Tail::new(path);
        let mut route = None;
        let mut batch = None;
        loop {
            let events = tail.poll().unwrap();
            if events.is_empty() { break; }
            for event in events {
                match event {
                    Event::Start { route: geometry, .. } => route = Some(geometry),
                    Event::Batch { batch: current } if current.parent.is_some() && !current.candidates.is_empty() => {
                        batch = Some(current);
                    }
                    _ => {},
                }
            }
        }
        let route = route.expect("route header");
        let batch = batch.expect("candidate and parent rollout");
        let context = egui::Context::default();
        let mut map = Map::default();
        let input = egui::RawInput { screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, vec2(1000., 700.))),
            ..egui::RawInput::default() };
        let output = context.run(input, |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| map.draw(ui, &route, Some(&batch), batch.leader.as_ref(), None, None));
        });
        assert!(output.shapes.iter().any(|entry| matches!(&entry.shape, Shape::Mesh(mesh) if mesh.indices.len() > 99)));
        assert!(output.shapes.iter().any(|entry| matches!(&entry.shape, Shape::Circle(_))));
        assert!(output.shapes.len() > 100, "{}", route.name);
        println!("{} | {} gates | {} draw shapes", route.name, route.gates.len(), output.shapes.len());
    }
}
