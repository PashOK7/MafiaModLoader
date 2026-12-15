//! Test mod: the Rust mod kit (sdk/rust/mml) with no game (tests/run_tests.py). `kit_rs.status` tells what it saw:
//! its loads (kept across reloads as bytes), frames (as JSON), calls posted from another thread, its settings.
//! `kit_rs.add {"a", "b"}` takes typed params, `kit_rs.fail` replies an error, `kit_rs.panic` panics (logged, the
//! mod faulted and unloaded as a C mod's fault is), `kit_rs.post` posts from a thread of its own, `kit_rs.timer`
//! adds a timer and removes it (its closure freed), and asks for one of 0 ms (refused). At its unload a value it
//! held logs its drop.
mod checks;

use std::cell::Cell;
use std::rc::Rc;
use std::sync::atomic::{AtomicU32, Ordering};

use mml::{serde_json, EventType, Frame, Host};
use serde::{Deserialize, Serialize};

static POSTED: AtomicU32 = AtomicU32::new(0);
static SCENE_DRAWS: AtomicU32 = AtomicU32::new(0);
static SCENE_COPIES: AtomicU32 = AtomicU32::new(0);
static COLLECT_PENDING: AtomicU32 = AtomicU32::new(0);
static COLLECT_DRAWS: AtomicU32 = AtomicU32::new(0);
static COLLECT_SUCCESS: AtomicU32 = AtomicU32::new(0);
static COLLECT_MISSING: AtomicU32 = AtomicU32::new(0);

/// Held by a call posted at the unload, which never runs: its drop is logged when the unload frees it
struct PostedAtUnload;
impl Drop for PostedAtUnload {
    fn drop(&mut self) {
        mml::info!(mml::host(), "kit_rs: a call posted at the unload dropped unrun");
    }
}

struct Dropped(Host);
impl Drop for Dropped {
    fn drop(&mut self) {
        mml::info!(self.0, "kit_rs: its closures dropped");
    }
}

#[derive(Deserialize)]
struct Add {
    a: i64,
    b: i64,
}

#[derive(Serialize)]
struct Status {
    loads: u32,
    frames: u64,
    posted: u32,
    name: String,
    speed: f64,
    missing: f64,
    build: String,
    id: String,
    dir_ends: bool,
    mission: String,
}

fn load(host: Host) -> Result<(), String> {
    let loads = host.state_get("loads").map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap_or([0; 4]))) + 1;
    let frames = Rc::new(Cell::new(host.state_get_json::<u64>("frames").unwrap_or(0)));
    let guard = Rc::new(Dropped(host));

    let f = frames.clone();
    host.subscribe(EventType::FRAME, move |ev| f.set(f.get() + (ev.dt() >= 0.0) as u64));
    let f = frames.clone();
    host.command_json("status", "what it saw", move |()| {
        let _ = &guard;
        Ok(Status {
            loads,
            frames: f.get(),
            posted: POSTED.load(Ordering::SeqCst),
            name: host.config_string("name", "?"),
            speed: host.config_number("speed", -1.0),
            missing: host.config_number("nothing.here", -7.0),
            build: host.game_build(),
            id: host.id(),
            dir_ends: host.dir().ends_with("\\kit_rs\\"),
            mission: host.mission_name(),
        })
    });
    host.command_json("add", "a + b (params: {a, b})", |p: Add| Ok(p.a + p.b));
    host.command("fail", "an error reply", |_| Err("refused on purpose".to_owned()));
    host.command("panic", "panics", |_| -> Result<String, String> { panic!("kit_rs panics on purpose") });
    let poster = host.poster();
    host.command("post", "a call posted from another thread", move |_| {
        std::thread::spawn(move || poster.post(|_| {
            POSTED.fetch_add(1, Ordering::SeqCst);
        }))
        .join()
        .map_err(|_| "the thread panicked".to_owned())?;
        Ok("true".to_owned())
    });
    host.command("timer", "a timer added and removed; one of 0 ms refused", move |_| {
        let id = host.timer_once(10, |_| ()).unwrap_or(0);
        let removed = id != 0 && host.interact_remove(id);
        let zero = host.timer_once(0, |_| ()).is_none();
        Ok(format!("{{\"id\":{id},\"removed\":{removed},\"zero_refused\":{zero}}}"))
    });

    host.command("offline", "the safe layer's checks with no game (run_tests.py)", move |_| Ok(checks::offline(host).to_string()));
    host.command("view_features", "supported scene-view flags through the safe Rust API", move |_| {
        Ok(host.scene_view_features().map_or("null".to_owned(), |f| f.to_string()))
    });
    #[derive(Deserialize)]
    struct CameraTest {
        mode: String,
        priority: Option<i32>,
    }
    host.command_json("camera_provider", "test a prioritized Rust camera provider", move |p: CameraTest| {
        if p.mode == "off" {
            return Ok(host.camera_provider_release());
        }
        let mode = p.mode;
        if !["on", "decline", "invalid", "fault"].contains(&mode.as_str()) {
            return Err("unknown camera fixture mode".to_owned());
        }
        let ok = host.camera_provider(p.priority.unwrap_or(20), move |camera| {
            camera.world[13] = 18.0;
            match mode.as_str() {
                "decline" => false,
                "invalid" => { camera.world[13] = f32::NAN; true }
                "fault" => panic!("camera provider fixture fault"),
                _ => true,
            }
        });
        Ok(ok && host.action_slot("Aim X").is_some_and(|action| host.camera_action_capture(action, true)))
    });
    #[derive(Deserialize)]
    struct DriveTest {
        start: Option<bool>,
        mute: Option<bool>,
    }
    let observing = Cell::new(false);
    let solves = Rc::new(Cell::new(0u64));
    let impacts = Rc::new(Cell::new(0u64));
    host.command_json("drive", "observe the player's vehicle and test FFB ownership", move |p: DriveTest| {
        if p.start == Some(true) && !observing.get() {
            let steps = solves.clone();
            let hits = impacts.clone();
            if !host.vehicle_contact_threshold(0.0)
                || !host.subscribe(EventType::VEHICLE_PHYSICS_STEP, move |event| {
                    if let Some(s) = event.telemetry() {
                        if s.dt == event.dt() && s.mass > 0.0 && s.wheel_count == 4 &&
                            s.wheels[..4].iter().all(|w| w.radius > 0.0 && w.contact.suspension_force.is_finite()) {
                            steps.set(steps.get() + 1);
                        }
                    }
                })
                || !host.subscribe(EventType::VEHICLE_CONTACT, move |event| {
                    if event.crash().is_some_and(|c| c.speed > 0.0) {
                        hits.set(hits.get() + 1);
                    }
                }) {
                return Err("vehicle events unavailable".to_owned());
            }
            observing.set(true);
        }
        let accepted = p.mute.map(|enabled| host.ffb_mute(enabled));
        let ffb = host.ffb_state().ok_or("no stock feedback manager")?;
        Ok(serde_json::json!({"accepted": accepted, "owned": ffb.owned, "muted": ffb.muted,
                              "steps": solves.get(), "contacts": impacts.get()}))
    });
    let car_phases = Rc::new(Cell::new([0u32; 6]));
    #[derive(Deserialize)]
    struct CarTest { mode: String }
    host.command_json("car_interaction", "observe or veto player car entry", move |p: CarTest| {
        if p.mode == "state" { return Ok(car_phases.get()); }
        let phases = car_phases.clone();
        let reject = p.mode == "veto";
        if !host.car_interaction_hook(move |event| {
            let mut counts = phases.get();
            if let Some(count) = counts.get_mut(event.phase as usize) { *count += 1; }
            phases.set(counts);
            reject && event.phase == mml::sys::MML_CAR_ENTRY_RESOLVED as u32
        }) { return Err("car interaction SDK unavailable".to_owned()); }
        Ok(car_phases.get())
    });
    #[derive(Deserialize)]
    struct RailwayTest {
        human: u32, railway: u32, carriage: i32, world: [f32; 3], operation: String,
    }
    host.command_json("railway", "exercise the typed railway SDK", move |p: RailwayTest| {
        let actor = |addr: u32| mml::Actor::from_ptr(addr as usize as *mut _).ok_or("missing actor");
        let human = actor(p.human)?;
        let railway = actor(p.railway)?;
        let [x, y, z] = p.world;
        let nearest = host.railway_carriage_at(railway, mml::Vec3 { x, y, z });
        let carriage = host.railway_carriage_frame(railway, p.carriage);
        let cabin = host.railway_cabin_ray(railway, p.carriage,
            mml::Vec3 { x: 0.0, y: 0.8, z: 0.0 }, mml::Vec3 { x: 0.0, y: -0.8, z: 0.0 });
        let changed = match p.operation.as_str() {
            "board" => host.railway_set_passenger(human, Some((railway, p.carriage))),
            "leave" => host.railway_set_passenger(human, None),
            _ => false,
        };
        Ok(mml::serde_json::json!({
            "nearest": nearest, "frame": carriage.map(|(f, _)| f.as_ptr() as usize),
            "speed": carriage.map(|(_, speed)| speed), "floor": cabin.map(|(point, normal)| [point.y, normal.y]),
            "changed": changed,
            "passenger": host.railway_passenger(human).map(|(rail, index)| (rail.as_ptr() as usize, index))
        }))
    });
    #[derive(Deserialize)]
    struct RoadSeatTest { human: u32, car: u32, operation: String, seat: i32, destination: Option<i32> }
    host.command_json("road_seat", "exercise native road seat operations", move |p: RoadSeatTest| {
        let human = mml::Actor::from_ptr(p.human as usize as *mut _).ok_or("missing human")?;
        let car = mml::Actor::from_ptr(p.car as usize as *mut _).ok_or("missing car")?;
        let frame = host.actor_frame(human).ok_or("human model unavailable")?;
        let before = host.frame_world(frame).ok_or("world pose unavailable")?;
        if p.operation == "probe_motion" {
            let actor = host.actor_state(human).ok_or("actor state unavailable")?;
            let person = host.human_motion_state(human, mml::sys::MML_HUMAN_MOTION_TRACK |
                mml::sys::MML_HUMAN_MOTION_VELOCITY).ok_or("human motion unavailable")?;
            let world = host.actor_world_position(human).ok_or("actor world position unavailable")?;
            let native = host.car_dynamics(car).ok_or("car dynamics unavailable")?;
            let car_frame = host.actor_frame(car).ok_or("car model unavailable")?;
            let wheels: std::collections::BTreeSet<_> = host.frame_children(car_frame, true).into_iter()
                .filter_map(|visual| host.car_wheel_index(car, visual)).collect();
            let step = mml::Vec3 { x: 0.125, y: 0., z: 0. };
            let spin = mml::Vec3 { x: 0., y: 0.25, z: 0. };
            if !host.car_add_velocity(car, Some(step), Some(spin)) { return Err("car impulse failed".into()); }
            let after = host.car_dynamics(car).ok_or("updated car dynamics unavailable")?;
            if !host.car_add_velocity(car, Some(mml::Vec3 { x: -step.x, ..step }),
                                     Some(mml::Vec3 { y: -spin.y, ..spin })) {
                return Err("restoring velocity failed".into());
            }
            return Ok(serde_json::json!({
                "kind": actor.kind, "alive": actor.alive, "clip": person.clip,
                "world_error": (world.x-before[12]).abs() + (world.y-before[13]).abs() + (world.z-before[14]).abs(),
                "listed": host.actors(Some(mml::sys::MML_ACTOR_CAR as i32)).contains(&car),
                "mass": native.mass, "wheels": wheels,
                "linear": after.velocity.x-native.velocity.x,
                "angular": after.angular_velocity.y-native.angular_velocity.y
            }));
        }
        let changed = match p.operation.as_str() {
            "attach" => host.road_seat_attach(human, car, p.seat),
            "move" => host.road_seat_move(human, car, p.seat, p.destination.ok_or("missing destination")?),
            "detach" => host.road_seat_detach(human, car),
            _ => false,
        };
        let after = host.frame_world(frame).ok_or("world pose unavailable")?;
        Ok(serde_json::json!({
            "changed": changed, "flags": host.road_car_flags(car),
            "owners": host.road_seats(car).iter().map(|slot| slot.owner as usize).collect::<Vec<_>>(),
            "seated": host.road_seat_of(human).map(|(car, index)| (car.as_ptr() as usize, index)),
            "displacement": (12..15).map(|i| (before[i] - after[i]).powi(2)).sum::<f32>().sqrt()
        }))
    });
    let pedestrian_steps = Rc::new(Cell::new(0u32));
    host.command_json("pedestrian_motion", "independent pedestrian step provider", move |p: CarTest| {
        if p.mode == "state" { return Ok(pedestrian_steps.get()); }
        if p.mode == "off" {
            return host.ped_motion_release().then_some(0).ok_or("release failed".to_owned());
        }
        let steps = pedestrian_steps.clone();
        let ok = host.ped_motion_provider(move |phase, ped| {
            if phase != mml::PedMotionPhase::StepSweep || !(0x142..=0x149).contains(&ped.animation) { return false; }
            steps.set(steps.get() + 1);
            true
        }, |_| {});
        ok.then_some(0).ok_or("registration failed".to_owned())
    });
    let projectile_impacts = Rc::new(Cell::new(0u32));
    host.command_json("projectile", "nearer projectile test provider", move |p: CarTest| {
        if p.mode == "state" { return Ok(projectile_impacts.get()); }
        let impact_count = projectile_impacts.clone();
        let fault = p.mode == "fault";
        let ok = host.projectile_trace(move |segment| {
            if segment.damage != 7.25 { return None; }
            assert!(!fault, "projectile test query fault");
            Some(mml::ProjectileHit { distance: segment.limit * 0.25, kind: 1, object: 0, part: 0 })
        }, move |_, _| {
            impact_count.set(impact_count.get() + 1);
            true
        }, |_| 0);
        if !ok { return Err("projectile SDK unavailable".to_owned()); }
        projectile_impacts.set(0);
        Ok(0u32)
    });
    host.subscribe(EventType::RENDER_WORLD,move |ev| {
        if !ev.world() { return; }
        let pending=COLLECT_PENDING.swap(0,Ordering::Relaxed);if pending==0 { return; }
        let flags=match pending {
            2=>mml::sys::MML_SCENE_COLLECT_BILLBOARDS,
            3=>mml::sys::MML_SCENE_COLLECT_XZ_DISK,
            _=>0,
        };
        if flags&!host.scene_draw_collect_features()!=0 { return; }
        if let Some(collection)=host.scene_draw_collect_flags([-2000.0,-50.0,-500.0],[-1000.0,300.0,700.0],flags) {
            assert!(collection.missing.iter().all(|m| (0..3).all(|a|m.lo[a].is_finite()&&m.hi[a].is_finite()&&m.lo[a]<=m.hi[a])));
            COLLECT_DRAWS.store(collection.draws,Ordering::Relaxed);
            COLLECT_MISSING.store(collection.missing.len() as u32,Ordering::Relaxed);
            COLLECT_SUCCESS.store(1,Ordering::Relaxed);
        }
    });
    host.command("scene_collect","one-shot native scene preparation through safe Rust",move |args| {
        if args.contains("true") {
            COLLECT_SUCCESS.store(0,Ordering::Relaxed);COLLECT_DRAWS.store(0,Ordering::Relaxed);
            let kind=if args.contains("disk") { 3 } else if args.contains("billboards") { 2 } else { 1 };
            COLLECT_PENDING.store(kind,Ordering::Relaxed);
        }
        let outside_refused=host.scene_draw_collect([-2000.0,-50.0,-500.0],[-1000.0,300.0,700.0]).is_none();
        Ok(format!("{{\"pending\":{},\"success\":{},\"draws\":{},\"missing\":{},\"outside_refused\":{}}}",COLLECT_PENDING.load(Ordering::Relaxed)!=0,COLLECT_SUCCESS.load(Ordering::Relaxed)!=0,COLLECT_DRAWS.load(Ordering::Relaxed),COLLECT_MISSING.load(Ordering::Relaxed),outside_refused))
    });
    host.command("scene_owned","test the Rust scene job API",move |_| {
        unsafe extern "C" fn increment(user:*mut core::ffi::c_void) {
            unsafe { *(user as *mut u32)+=1; }
        }
        let mut count=0u32;
        let ticket=unsafe { host.scene_owned_submit(increment,core::ptr::addr_of_mut!(count).cast()) }
            .ok_or("scene job was refused")?;
        let ran=host.scene_owned_join(ticket,false);
        Ok((ran&&count==1&&!host.scene_owned_join(ticket,false)).to_string())
    });
    host.command("residency","owner-scoped native city residency through safe Rust",move |args| {
        let accepted=if args.contains("camera") { Some(host.scene_residency_camera(Some(608.0))) }
            else if args.contains("true") { Some(host.scene_residency(Some(([-2000.0,-30.0,-500.0],[-1000.0,240.0,700.0])))) }
            else if args.contains("false") { Some(host.scene_residency(None)) } else { None };
        let s=host.scene_residency_state().ok_or("no residency query")?;
        Ok(format!("{{\"accepted\":{},\"requested\":{},\"ready\":{},\"owners\":{},\"required\":{},\"available\":{}}}",
            accepted.map_or("null",|v|if v {"true"} else {"false"}),s.requested,s.ready,s.owners,s.required,s.available))
    });
    host.command("scene_source", "native source through the safe Rust callback and owned geometry copy; on true/false", move |args| {
        let mut registered=false;
        if args.contains("true") {
            SCENE_DRAWS.store(0,Ordering::Relaxed);SCENE_COPIES.store(0,Ordering::Relaxed);
            registered=host.scene_draw_observe(|draw| {
                if draw.raw().kind==3 && draw.raw().flags&mml::sys::MML_SCENE_DRAW_COLLECTION!=0 {
                    let descriptor=draw.billboard().expect("current native billboard descriptor");
                    assert!(descriptor.world.iter().all(|v|v.is_finite()));
                }
                let index=SCENE_DRAWS.fetch_add(1,Ordering::Relaxed);
                if index<32 && draw.raw().flags&mml::sys::MML_SCENE_DRAW_BACKDROP==0 {
                    if let Some(geometry)=draw.geometry() {
                        assert!(geometry.triangles.iter().flatten().all(|&i| (i as usize)<geometry.vertices.len()));
                        assert!(geometry.vertices.iter().all(|v| v.pos.iter().all(|p|p.is_finite())));
                        SCENE_COPIES.fetch_add(1,Ordering::Relaxed);
                    }
                }
            });
        }else if args.contains("false"){host.scene_draw_unobserve();}
        Ok(format!("{{\"registered\":{},\"draws\":{},\"copies\":{}}}",registered,SCENE_DRAWS.load(Ordering::Relaxed),SCENE_COPIES.load(Ordering::Relaxed)))
    });
    host.command("atmosphere", "safe SDK atmosphere request/query/release", move |args| {
        let mut s=mml::AtmosphereSettings::neutral();
        s.extinction=0.002;
        s.priority=if args.contains("high") { 20 } else { 0 };
        if args.contains("nan") { s.extinction=f32::NAN; }
        let accepted=if args.contains("query") { true } else {
            host.scene_atmosphere(if args.contains("off") { None } else { Some(s) })
        };
        let state=host.scene_atmosphere_state().ok_or("no atmosphere query")?;
        Ok(format!("{{\"accepted\":{accepted},\"requested\":{},\"selected\":{},\"owners\":{}}}",
            state.requested!=0,state.selected!=0,state.request_count))
    });
    let live = checks::Live {
        particles: Rc::new(Cell::new(0)),
        vehicles: Rc::new(Cell::new(0)),
        exhausts: Rc::new(Cell::new(0)),
        captured: Rc::new(Cell::new(-1)),
    };
    host.command("live", "the safe layer's checks in a running freeride (twice: the second sees the first's scans)", move |_| {
        Ok(checks::live(host, &live).to_string())
    });

    let visibility = Rc::new(Cell::new(None::<(Frame, i32, i32)>));
    let samples = Rc::new(Cell::new([None::<bool>; 4]));
    let (target, seen) = (visibility.clone(), samples.clone());
    host.subscribe(EventType::VIEW_WORLD, move |ev| {
        let Some((frame, a, b)) = target.get() else { return; };
        let slot = if ev.view() == a { 0 } else if ev.view() == b { 1 } else { return; };
        let mut values = seen.get();
        values[slot] = host.frame_is_on(frame);
        seen.set(values);
    });
    for (event, slot) in [(EventType::RENDER_WORLD, 2), (EventType::RENDER_END, 3)] {
        let (target, seen) = (visibility.clone(), samples.clone());
        host.subscribe(event, move |_| {
            let Some((frame, _, _)) = target.get() else { return; };
            let mut values = seen.get();
            values[slot] = host.frame_is_on(frame);
            seen.set(values);
        });
    }
    host.command("frame_visibility", "main and per-view visibility for a live test frame", move |args| {
        let value: serde_json::Value = serde_json::from_str(args).map_err(|err| err.to_string())?;
        match value["mode"].as_str() {
            Some("start") => {
                let addr = value["frame"].as_u64().ok_or("expected frame address")?;
                let frame = Frame::from_ptr(addr as usize as *mut _).ok_or("expected live frame")?;
                if host.frame_is_on(frame) != Some(true) { return Err("frame starts hidden".into()); }
                let pose = host.frame_local_pose(frame).ok_or("expected local pose")?;
                let parent = host.frame_parent(frame).ok_or("frame has no parent")?;
                let info = host.frame_info(frame).ok_or("frame metadata unavailable")?;
                let rotation = host.frame_quat_from_matrix(&[
                    1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.,
                ]).ok_or("native matrix conversion unavailable")?;
                if !info.name.to_ascii_lowercase().ends_with("neck") ||
                   host.frame_find_child(parent, "neck") != Some(frame) ||
                   !host.frame_children(parent, false).contains(&frame) || (rotation[0].abs() - 1.).abs() > 1e-5 ||
                   !host.frame_local_scale(frame, pose.scale) ||
                   !host.frame_pose_batch(parent, &[mml::FramePoseWrite {
                       frame, position: Some(&pose.pos), rotation: Some(&pose.rotation),
                   }]) {
                    return Err("frame tree and batch round trip failed".into());
                }
                if !host.frame_local_write(frame, Some(pose.pos), Some(pose.rotation)) ||
                   !host.frame_refresh(frame, false) || !host.frame_set_on(frame, true) {
                    return Err("frame pose round trip failed".into());
                }
                let a = host.scene_view(160, 120, |_| true).ok_or("view A")?;
                let b = host.scene_view(160, 120, |_| true).ok_or("view B")?;
                visibility.set(Some((frame, a, b)));
                samples.set([None; 4]);
                if !host.frame_view_on(frame, a, Some(false)) || !host.frame_view_on(frame, b, Some(true)) ||
                   !host.frame_view_on(frame, 0, Some(false)) {
                    return Err("visibility registration failed".into());
                }
            }
            Some("release") => {
                let (frame, a, _) = visibility.get().ok_or("no test frame")?;
                samples.set([None; 4]);
                host.scene_view_remove(a);
                if !host.frame_view_on(frame, 0, None) { return Err("visibility release failed".into()); }
            }
            _ => {}
        }
        serde_json::to_string(&samples.get()).map_err(|err| err.to_string())
    });

    // a scene view and a pass that sees it (the bridge on: a mod with "gfx": true started with the game)
    let seen = Rc::new(Cell::new((0u32, 0u32, 0u32)));   // (passes run, views seen in the last, its frames drawn)
    let view = Rc::new(Cell::new(0));
    let (sn, vw) = (seen.clone(), view.clone());
    host.command("view", "a scene view (the game camera's, 256x128) and a pass reading it; again: what the pass saw", move |_| {
        if vw.get() == 0 {
            let v = host.scene_view(256, 128, |cam| {
                cam.world[13] += 10.0; // ten metres above the game camera
                true
            });
            let s = sn.clone();
            let p = host.gfx_pass(500, move |f| {
                let me = f.views().iter().find(|v| v.width == 256 && v.height == 128);
                let (n, _, _) = s.get();
                s.set((n + 1, f.views().len() as u32, me.map_or(0, |v| v.frames)));
            });
            vw.set(v.unwrap_or(-1));
            return Ok(format!("{{\"view\":{},\"pass\":{}}}", v.unwrap_or(0), p.unwrap_or(0)));
        }
        let (n, views, drawn) = sn.get();
        Ok(format!("{{\"view\":{},\"passes\":{n},\"views\":{views},\"drawn\":{drawn}}}", vw.get()))
    });
    host.command("page", "a page of the game's controls over the pause menu (its title, a text, a check box, Back)", move |_| {
        use mml::MenuControl as C;
        let mut check = C::new(3, "chck", 30.0, 90.0, 240.0, 25.0, Some("A check box from Rust"));
        check.flags = 0;
        let controls = [
            C::new(1, "wind", 250.0, 150.0, 300.0, 220.0, Some("kit_rs: a page")),
            C::new(2, "stxt", 30.0, 50.0, 240.0, 25.0, Some("Made by a mod in Rust")),
            check,
            C::new(4, "butt", 75.0, 160.0, 150.0, 30.0, Some("Back")),
        ];
        let ok = host.menu_open("page", &controls, move |id| {
            if id == 4 {
                host.menu_close();
            }
        });
        Ok(ok.to_string())
    });

    let f = frames.clone();
    // the game's own Direct3D 9 device in RENDER_WORLD (typed by the feature "windows"): its viewport read and a
    // magenta square cleared into the world's picture, under the HUD
    let d9 = Rc::new(Cell::new((false, 0u32, 0u32, 0u32))); // (on, frames, viewport width, height)
    let d = d9.clone();
    host.subscribe(EventType::RENDER_WORLD, move |ev| {
        let (on, n, _, _) = d.get();
        if !on || !ev.world() {
            return;
        }
        let Some(dev) = host.d3d9_device() else { return };
        let mut vp = mml::windows::Win32::Graphics::Direct3D9::D3DVIEWPORT9::default();
        unsafe {
            if dev.GetViewport(&mut vp).is_err() {
                return;
            }
            let r = mml::windows::Win32::Graphics::Direct3D9::D3DRECT { x1: 20, y1: 140, x2: 120, y2: 240 };
            let _ = dev.Clear(1, &r, mml::windows::Win32::Graphics::Direct3D9::D3DCLEAR_TARGET as u32, 0xFFFF00FF, 1.0, 0);
        }
        d.set((true, n + 1, vp.Width, vp.Height));
    });
    let d = d9.clone();
    host.command("d3d9", "the game's Direct3D 9 device in RENDER_WORLD: {\"on\": true} draws a square; what it saw", move |args| {
        let (on, n, w, h) = d.get();
        let on = if args.contains("true") { true } else if args.contains("false") { false } else { on };
        d.set((on, n, w, h));
        Ok(format!("{{\"on\":{on},\"frames\":{n},\"viewport\":[{w},{h}],\"device8\":{}}}", !host.render_device(8).is_null()))
    });

    // an item of the pause menu, moved by MenuItem::set: under Options (108) first, then under Load Game (103)
    let clicks = Rc::new(Cell::new(0u32));
    let item = Rc::new(std::cell::RefCell::new(None::<mml::MenuItem>));
    let (cl, it) = (clicks.clone(), item.clone());
    host.command("item", "a pause menu item ({\"move\": true}: under Load Game, renamed); its clicks", move |args| {
        if it.borrow().is_none() {
            let c = cl.clone();
            *it.borrow_mut() = host.menu_item("gamemenu", 108, "kit_rs: under Options", move |_| c.set(c.get() + 1));
        }
        let moved = args.contains("true") && it.borrow().as_ref().is_some_and(|i| i.set(103, "kit_rs: moved"));
        Ok(format!("{{\"handle\":{},\"moved\":{moved},\"clicks\":{}}}", it.borrow().as_ref().map_or(0, |i| i.handle()), cl.get()))
    });

    let poster = host.poster();
    host.on_unload(move || {
        host.state_put("loads", &loads.to_le_bytes());
        host.state_put_json("frames", &f.get());
        let held = PostedAtUnload;
        poster.post(move |h| mml::error!(h, "kit_rs: a call posted at the unload ran ({})", core::mem::size_of_val(&held)));
    });
    mml::info!(host, "kit_rs loaded (load {loads})");
    Ok(())
}

mml::entry!(load);
