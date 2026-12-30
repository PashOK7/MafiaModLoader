//! People: skeletons and poses, animations and getting up, the inventory's rounds, a mod's own items, their skinning
//! (docs/MODDING.md "People, skeletons, poses", "Animations, getting up", "A mod's own items", "People's skinning").
use crate::{cstring, guard, keep, release, slot, sys, text, track, untrack, Actor, Frame, Host, HumanHit, K_FRAME};
use core::ffi::{c_int, c_void};
use core::ptr;

/// A traffic pedestrian (pedestrians_list): its `element` is what human_hit, human_skeleton, bone_set and
/// human_get_up take (an Actor made from it with Actor::from_ptr).
pub use sys::MmlPedestrian as Pedestrian;
/// A shape drawn in the world (draw_world): sys::MML_DRAW_LINE, _BOX, _SPHERE, _CAPSULE
pub use sys::MmlDrawShape as DrawShape;
pub use sys::MmlActorScale as ActorScale;
/// A capsule in the world's space: the segment a-b and its radius (bullet_shape)
pub use sys::MmlCapsule as Capsule;
pub use sys::MmlProjectileSegment as ProjectileSegment;
pub use sys::MmlProjectileHit as ProjectileHit;
pub use sys::{MmlDogHit as DogHit, MmlDogState as DogState};
pub use sys::MmlFrameLocalPose as FrameLocalPose;
pub use sys::MmlRagdollGrip as RagdollGrip;
pub use sys::MmlDroppedItem as DroppedItem;
pub use sys::{MmlActorState as ActorState, MmlHumanMotionState as HumanMotionState, MmlPedestrianState as PedestrianState};
pub struct FrameInfo { pub kind: u32, pub name: String, pub rotation: [f32; 4] }
pub struct FramePoseWrite<'a> {
    pub frame: Frame,
    pub position: Option<&'a crate::Vec3>,
    pub rotation: Option<&'a [f32; 4]>,
}

unsafe extern "C-unwind" fn on_ragdoll_grip<F>(
    client: *mut sys::MmlMod, request: *mut RagdollGrip, user: *mut c_void,
) -> c_int
where F: Fn(*mut sys::MmlMod, &mut RagdollGrip) -> bool {
    guard("a ragdoll grip provider", || {
        request.as_mut().is_some_and(|request| (*(user as *const F))(client, request)) as c_int
    })
}

impl Host {
    /// Register the physics provider for controller grips. The client pointer is an opaque identity.
    pub fn ragdoll_grip_provider<F>(&self, provider: F) -> bool
    where F: Fn(*mut sys::MmlMod, &mut RagdollGrip) -> bool + 'static {
        let Some(register) = host_fn!(self, ragdoll_grip_provider) else { return false; };
        let user = keep(provider);
        let ok = unsafe {
            register(self.module, as_c!(on_ragdoll_grip::<F>, *mut sys::MmlMod, *mut RagdollGrip, *mut c_void; c_int),
                     user) != 0
        };
        if ok { slot("ragdoll_grip_provider", user); } else { release(user); }
        ok
    }

    pub fn ragdoll_grip_provider_release(&self) -> bool {
        let Some(register) = host_fn!(self, ragdoll_grip_provider) else { return false; };
        let ok = unsafe { register(self.module, None, ptr::null_mut()) != 0 };
        if ok { slot("ragdoll_grip_provider", ptr::null_mut()); }
        ok
    }

    /// Query or drive a provider's ragdoll grip from the game thread.
    ///
    /// # Safety
    /// A non-null actor must be a live engine actor. `release_velocity`, if non-null,
    /// must point to a readable `Vec3` for the duration of this call.
    pub unsafe fn ragdoll_grip(&self, request: &mut RagdollGrip) -> bool {
        request.size = core::mem::size_of::<RagdollGrip>() as u32;
        host_fn!(self, ragdoll_grip).is_some_and(|f| f(self.module, request) != 0)
    }

    /// The native dropped inventory items in the current world. For the game thread.
    pub fn dropped_items(&self) -> Vec<DroppedItem> {
        let Some(f) = host_fn!(self, dropped_items) else { return Vec::new(); };
        let count = unsafe { f(self.module, ptr::null_mut(), 0) };
        if count <= 0 { return Vec::new(); }
        let mut items = Vec::with_capacity(count as usize);
        let written = unsafe { f(self.module, items.as_mut_ptr(), count) };
        if (0..=count).contains(&written) {
            unsafe { items.set_len(written as usize); }
        }
        items
    }

    pub fn dropped_item(&self, id: u32) -> Option<DroppedItem> {
        let f = host_fn!(self, dropped_item_state)?;
        let mut item: DroppedItem = unsafe { core::mem::zeroed() };
        item.size = core::mem::size_of::<DroppedItem>() as u32;
        (unsafe { f(self.module, id, &mut item) } != 0).then_some(item)
    }

    pub fn dropped_item_control(&self, id: u32, enabled: bool) -> bool {
        host_fn!(self, dropped_item_control)
            .is_some_and(|f| unsafe { f(self.module, id, i32::from(enabled)) } != 0)
    }

    pub fn dropped_item_pose(&self, id: u32, position: &crate::Vec3, rotation: &[f32; 4]) -> bool {
        host_fn!(self, dropped_item_pose)
            .is_some_and(|f| unsafe { f(self.module, id, position, rotation.as_ptr()) } != 0)
    }

    pub fn dropped_item_grab(&self, id: u32, held: bool, release_velocity: Option<&crate::Vec3>) -> bool {
        host_fn!(self, dropped_item_grab).is_some_and(|f| unsafe {
            f(self.module, id, i32::from(held), release_velocity.map_or(ptr::null(), |v| v))
        } != 0)
    }

    pub fn dropped_item_pickup(&self, id: u32) -> bool {
        host_fn!(self, dropped_item_pickup).is_some_and(|f| unsafe { f(self.module, id) } != 0)
    }

    pub fn dropped_item_spawn(
        &self,
        item: i32,
        loaded: i32,
        reserve: i32,
        position: &crate::Vec3,
        rotation: Option<&[f32; 4]>,
    ) -> Option<u32> {
        let f = host_fn!(self, dropped_item_spawn)?;
        let id = unsafe {
            f(self.module, item, loaded, reserve, position, rotation.map_or(ptr::null(), |r| r.as_ptr()))
        };
        (id != 0).then_some(id)
    }

    pub fn actor_state(&self, actor: Actor) -> Option<ActorState> {
        let f = host_fn!(self, actor_state)?;
        let mut state: ActorState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<ActorState>() as u32;
        (unsafe { f(self.module, actor.as_ptr(), &mut state) } != 0).then_some(state)
    }
    pub fn actor_world_position(&self, actor: Actor) -> Option<crate::Vec3> {
        let f = host_fn!(self, actor_world_position)?;
        let mut world = crate::Vec3 { x: 0., y: 0., z: 0. };
        (unsafe { f(self.module, actor.as_ptr(), &mut world) } != 0).then_some(world)
    }
    pub fn actors(&self, kind: Option<i32>) -> Vec<Actor> {
        let Some(f) = host_fn!(self, actors_list) else { return Vec::new(); };
        let kind = kind.unwrap_or(-1);
        let count = unsafe { f(self.module, kind, ptr::null_mut(), 0) };
        if count <= 0 { return Vec::new(); }
        let mut actors = vec![ptr::null_mut(); count as usize];
        let found = unsafe { f(self.module, kind, actors.as_mut_ptr(), count) };
        actors.truncate(found.max(0) as usize);
        actors.into_iter().filter_map(Actor::from_ptr).collect()
    }
    pub fn human_motion_state(&self, human: Actor, flags: u32) -> Option<HumanMotionState> {
        let f = host_fn!(self, human_motion_state)?;
        let mut state: HumanMotionState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<HumanMotionState>() as u32;
        (unsafe { f(self.module, human.as_ptr(), flags, &mut state) } != 0).then_some(state)
    }
    pub fn human_clear_fall_speed(&self, human: Actor) -> bool {
        host_fn!(self, human_clear_fall_speed).is_some_and(|f| unsafe { f(self.module, human.as_ptr()) != 0 })
    }
    /// Take or release exclusive control of an on-foot person's position.
    pub fn human_kinematic(&self, human: Actor, enabled: bool) -> bool {
        host_fn!(self, human_kinematic).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), enabled as i32) != 0 })
    }
    /// Place a person whose position this mod controls, using world coordinates.
    pub fn human_kinematic_move(&self, human: Actor, position: crate::Vec3) -> bool {
        host_fn!(self, human_kinematic_move).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), &position) != 0 })
    }
    pub fn pedestrian_state(&self, element: Actor) -> Option<PedestrianState> {
        let f = host_fn!(self, pedestrian_state)?;
        let mut state: PedestrianState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<PedestrianState>() as u32;
        (unsafe { f(self.module, element.as_ptr(), &mut state) } != 0).then_some(state)
    }
    pub fn pedestrian_sync_frame_position(&self, element: Actor, position: crate::Vec3) -> bool {
        host_fn!(self, pedestrian_sync_frame_position).is_some_and(|f| unsafe {
            f(self.module, element.as_ptr(), &position) != 0
        })
    }
}
pub use sys::{MmlPedCarImpact as PedCarImpact, MmlPedMotion as PedMotion};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PedMotionPhase { StepSweep, CarSweep, CarHit }

unsafe extern "C-unwind" fn filter_motion<F: Fn(PedMotionPhase, &PedMotion) -> bool, I>(
    phase: c_int, ped: *const PedMotion, user: *mut c_void,
) -> c_int {
    guard("a pedestrian motion filter", || {
        let phase = match sys::MmlPedMotionPhase(phase) {
            sys::MmlPedMotionPhase::MML_PED_STEP_SWEEP => PedMotionPhase::StepSweep,
            sys::MmlPedMotionPhase::MML_PED_CAR_SWEEP => PedMotionPhase::CarSweep,
            sys::MmlPedMotionPhase::MML_PED_CAR_HIT => PedMotionPhase::CarHit,
            _ => return 0,
        };
        (*(user as *const (F, I))).0(phase, &*ped) as c_int
    })
}

unsafe extern "C-unwind" fn observe_impact<F, I: Fn(&PedCarImpact)>(impact: *const PedCarImpact, user: *mut c_void) {
    guard("a pedestrian car impact observer", || (*(user as *const (F, I))).1(&*impact))
}

impl Host {
    /// The filter opts into a native movement correction. The observer sees the native hit before and after.
    pub fn ped_motion_provider<F, I>(&self, filter: F, impact: I) -> bool
    where F: Fn(PedMotionPhase, &PedMotion) -> bool + 'static, I: Fn(&PedCarImpact) + 'static {
        let Some(register) = host_fn!(self, ped_motion_provider) else { return false; };
        let data = keep((filter, impact));
        let provider = sys::MmlPedMotionProvider {
            size: core::mem::size_of::<sys::MmlPedMotionProvider>() as u32,
            filter: as_c!(filter_motion::<F, I>, c_int, *const PedMotion, *mut c_void; c_int),
            impact: as_c!(observe_impact::<F, I>, *const PedCarImpact, *mut c_void; ()),
            user: data,
        };
        let ok = unsafe { register(self.module, &provider) != 0 };
        if ok { slot("ped_motion_provider", data); } else { release(data); }
        ok
    }

    pub fn ped_motion_release(&self) -> bool {
        let Some(register) = host_fn!(self, ped_motion_provider) else { return false; };
        let ok = unsafe { register(self.module, ptr::null()) != 0 };
        if ok { slot("ped_motion_provider", ptr::null_mut()); }
        ok
    }
}

impl Host {
    pub fn frame_parent(&self, frame: Frame) -> Option<Frame> {
        let f = host_fn!(self, frame_parent)?;
        Frame::from_ptr(unsafe { f(self.module, frame.as_ptr()) })
    }
    pub fn frame_info(&self, frame: Frame) -> Option<FrameInfo> {
        let f = host_fn!(self, frame_info)?;
        let mut info: sys::MmlFrameInfo = unsafe { core::mem::zeroed() };
        info.size = core::mem::size_of::<sys::MmlFrameInfo>() as u32;
        if unsafe { f(self.module, frame.as_ptr(), &mut info) } == 0 { return None; }
        Some(FrameInfo { kind: info.type_, name: unsafe { text(info.name) }, rotation: info.rotation })
    }
    pub fn frame_find_child(&self, frame: Frame, name: &str) -> Option<Frame> {
        let f = host_fn!(self, frame_find_child)?;
        let name = cstring(name);
        Frame::from_ptr(unsafe { f(self.module, frame.as_ptr(), name.as_ptr()) })
    }
    pub fn frame_children(&self, frame: Frame, descendants: bool) -> Vec<Frame> {
        let Some(f) = host_fn!(self, frame_children) else { return Vec::new(); };
        let mode = descendants as c_int;
        let count = unsafe { f(self.module, frame.as_ptr(), mode, ptr::null_mut(), 0) };
        if count <= 0 { return Vec::new(); }
        let mut frames = vec![ptr::null_mut(); count as usize];
        let actual = unsafe { f(self.module, frame.as_ptr(), mode, frames.as_mut_ptr(), count) };
        frames.truncate(actual.max(0) as usize);
        frames.into_iter().filter_map(Frame::from_ptr).collect()
    }
    pub fn frame_local_scale(&self, frame: Frame, scale: crate::Vec3) -> bool {
        host_fn!(self, frame_local_scale).is_some_and(|f| unsafe { f(self.module, frame.as_ptr(), &scale) != 0 })
    }
    pub fn frame_world_to_parent(&self, frame: Frame, world: crate::Vec3) -> Option<crate::Vec3> {
        let f = host_fn!(self, frame_world_to_parent)?;
        let mut local = crate::Vec3 { x: 0., y: 0., z: 0. };
        (unsafe { f(self.module, frame.as_ptr(), &world, &mut local) } != 0).then_some(local)
    }
    pub fn frame_quat_from_matrix(&self, matrix: &[f32; 16]) -> Option<[f32; 4]> {
        let f = host_fn!(self, frame_quat_from_matrix)?;
        let mut rotation = [0.; 4];
        (unsafe { f(self.module, matrix.as_ptr(), rotation.as_mut_ptr()) } != 0).then_some(rotation)
    }
    pub fn frame_pose_batch(&self, root: Frame, writes: &[FramePoseWrite<'_>]) -> bool {
        if writes.is_empty() || writes.len() > 256 { return false; }
        let Some(f) = host_fn!(self, frame_pose_batch) else { return false; };
        let raw: Vec<_> = writes.iter().map(|w| sys::MmlFramePoseWrite {
            frame: w.frame.as_ptr(),
            position: w.position.map_or(ptr::null(), |p| p),
            rotation: w.rotation.map_or(ptr::null(), |q| q.as_ptr()),
        }).collect();
        unsafe { f(self.module, root.as_ptr(), raw.as_ptr(), raw.len() as c_int) != 0 }
    }
    pub fn frame_local_pose(&self, frame: Frame) -> Option<FrameLocalPose> {
        let f = host_fn!(self, frame_local_pose)?;
        let mut pose: FrameLocalPose = unsafe { core::mem::zeroed() };
        pose.size = core::mem::size_of::<FrameLocalPose>() as u32;
        (unsafe { f(self.module, frame.as_ptr(), &mut pose) } != 0).then_some(pose)
    }
    pub fn frame_local_write(&self, frame: Frame, pos: Option<crate::Vec3>, rot: Option<[f32; 4]>) -> bool {
        let Some(f) = host_fn!(self, frame_local_write) else { return false; };
        let pos = pos.as_ref().map_or(ptr::null(), |v| v);
        let rot = rot.as_ref().map_or(ptr::null(), |q| q.as_ptr());
        unsafe { f(self.module, frame.as_ptr(), pos, rot) != 0 }
    }
    pub fn frame_refresh(&self, frame: Frame, parent_changed: bool) -> bool {
        host_fn!(self, frame_refresh).is_some_and(|f| unsafe {
            f(self.module, frame.as_ptr(), parent_changed as c_int) != 0
        })
    }
    pub fn frame_is_on(&self, frame: Frame) -> Option<bool> {
        let f = host_fn!(self, frame_is_on)?;
        let state = unsafe { f(self.module, frame.as_ptr()) };
        (state >= 0).then_some(state != 0)
    }
    pub fn frame_set_on(&self, frame: Frame, on: bool) -> bool {
        host_fn!(self, frame_set_on).is_some_and(|f| unsafe { f(self.module, frame.as_ptr(), on as c_int) != 0 })
    }
    /// Override visibility for the main view (0) or a scene view owned by this mod.
    /// None releases this owner's override.
    pub fn frame_view_on(&self, frame: Frame, view: i32, on: Option<bool>) -> bool {
        host_fn!(self, frame_view_on).is_some_and(|f| unsafe {
            f(self.module, frame.as_ptr(), view, on.map_or(-1, c_int::from)) != 0
        })
    }
}

unsafe extern "C-unwind" fn on_dog_step<F: Fn(&DogState, u32) -> bool>(
    state: *const DogState, elapsed: u32, user: *mut c_void,
) -> c_int {
    guard("a dog AI filter", || (*(user as *const F))(&*state, elapsed) as c_int)
}

impl Host {
    pub fn dog_ai_filter<F: Fn(&DogState, u32) -> bool + 'static>(&self, filter: F) -> bool {
        let Some(register) = host_fn!(self, dog_ai_filter) else { return false; };
        let data = keep(filter);
        let ok = unsafe { register(self.module, as_c!(on_dog_step::<F>, *const DogState, u32, *mut c_void; c_int), data) != 0 };
        if ok { slot("dog_ai_filter", data); } else { release(data); }
        ok
    }
    pub fn dog_ai_release(&self) -> bool {
        let Some(register) = host_fn!(self, dog_ai_filter) else { return false; };
        let ok = unsafe { register(self.module, None, ptr::null_mut()) != 0 };
        if ok { slot("dog_ai_filter", ptr::null_mut()); }
        ok
    }
    pub fn dog_state(&self, actor: Actor) -> Option<DogState> {
        let f = host_fn!(self, dog_state)?;
        let mut state: DogState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<DogState>() as u32;
        (unsafe { f(self.module, actor.as_ptr(), &mut state) } != 0).then_some(state)
    }
    pub fn dog_place(&self, actor: Actor, local_pos: crate::Vec3, local_facing: crate::Vec3) -> bool {
        host_fn!(self, dog_place).is_some_and(|f| unsafe { f(self.module, actor.as_ptr(), &local_pos, &local_facing) != 0 })
    }
    pub fn dog_resume(&self, actor: Actor) -> bool {
        host_fn!(self, dog_resume).is_some_and(|f| unsafe { f(self.module, actor.as_ptr()) != 0 })
    }
    pub fn dog_bullet_hit(&self, actor: Actor, origin: crate::Vec3, direction: crate::Vec3, damage: f32,
                          attacker: Option<Actor>) -> bool {
        host_fn!(self, dog_bullet_hit).is_some_and(|f| unsafe {
            f(self.module, actor.as_ptr(), &origin, &direction, damage, attacker.map_or(ptr::null_mut(), Actor::as_ptr)) != 0
        })
    }
    pub fn blood_impact(&self, at: crate::Vec3, velocity: crate::Vec3, amount: f32) -> bool {
        host_fn!(self, blood_impact).is_some_and(|f| unsafe { f(self.module, &at, &velocity, amount) != 0 })
    }
}

unsafe extern "C-unwind" fn query_projectile<F: Fn(&ProjectileSegment) -> Option<ProjectileHit>, G, E>(
    segment: *const ProjectileSegment, hit: *mut ProjectileHit, user: *mut c_void,
) -> c_int {
    guard("a projectile query", || {
        if let Some(candidate) = (*(user as *const (F, G, E))).0(&*segment) {
            *hit = candidate;
            1
        } else { 0 }
    })
}

unsafe extern "C-unwind" fn impact_projectile<F, G: Fn(&ProjectileSegment, &ProjectileHit) -> bool, E>(
    segment: *const ProjectileSegment, hit: *const ProjectileHit, user: *mut c_void,
) -> c_int {
    guard("a projectile impact", || (*(user as *const (F, G, E))).1(&*segment, &*hit) as c_int)
}

unsafe extern "C-unwind" fn exclude_projectile<F, G, E: Fn(&mut [*mut c_void]) -> usize>(
    objects: *mut *mut c_void, capacity: c_int, user: *mut c_void,
) -> c_int {
    guard("projectile exclusions", || {
        let buffer = core::slice::from_raw_parts_mut(objects, capacity as usize);
        (*(user as *const (F, G, E))).2(buffer).min(buffer.len()) as c_int
    })
}

impl Host {
    /// Contribute one candidate to a moving projectile. Only the closest provider receives the impact.
    pub fn projectile_trace<F, G, E>(&self, query: F, impact: G, exclude: E) -> bool
    where
        F: Fn(&ProjectileSegment) -> Option<ProjectileHit> + 'static,
        G: Fn(&ProjectileSegment, &ProjectileHit) -> bool + 'static,
        E: Fn(&mut [*mut c_void]) -> usize + 'static,
    {
        let Some(register) = host_fn!(self, projectile_trace) else { return false; };
        let provider = sys::MmlProjectileProvider {
            size: core::mem::size_of::<sys::MmlProjectileProvider>() as u32,
            query: as_c!(query_projectile::<F, G, E>, *const ProjectileSegment, *mut ProjectileHit, *mut c_void; c_int),
            impact: as_c!(impact_projectile::<F, G, E>, *const ProjectileSegment, *const ProjectileHit, *mut c_void; c_int),
            exclude: as_c!(exclude_projectile::<F, G, E>, *mut *mut c_void, c_int, *mut c_void; c_int),
        };
        let data = keep((query, impact, exclude));
        let ok = unsafe { register(self.module, &provider, data) != 0 };
        if ok { slot("projectile_trace", data); } else { release(data); }
        ok
    }

    pub fn projectile_trace_release(&self) -> bool {
        let Some(register) = host_fn!(self, projectile_trace) else { return false; };
        let ok = unsafe { register(self.module, ptr::null(), ptr::null_mut()) != 0 };
        if ok { slot("projectile_trace", ptr::null_mut()); }
        ok
    }

    /// Resolve a corpse's registered procedural hit from the winning impact callback.
    /// `Some(None)` means another hit filter took the shot.
    pub fn projectile_human_hit(&self, segment: &ProjectileSegment, person: Actor,
                                shape: c_int) -> Option<Option<HumanHit>> {
        let report = host_fn!(self, projectile_human_hit)?;
        let mut hit = HumanHit::default();
        match unsafe { report(self.module, segment, person.as_ptr(), shape, &mut hit) } {
            1 => Some(Some(hit)),
            0 => Some(None),
            _ => None,
        }
    }
}

unsafe extern "C-unwind" fn on_hit<F: Fn(Actor, bool, &mut HumanHit) -> bool>(
    person: *mut c_void,
    pedestrian: c_int,
    hit: *mut sys::MmlHumanHit,
    user: *mut c_void,
) -> c_int {
    guard("a hit filter", || match Actor::from_ptr(person) {
        Some(a) if (*(user as *const F))(a, pedestrian != 0, &mut *hit) => sys::MML_HIT_TAKEN as c_int,
        _ => sys::MML_HIT_GAME as c_int,
    })
}

unsafe extern "C-unwind" fn on_gone<F: Fn(Frame)>(frame: *mut c_void, user: *mut c_void) {
    guard("a frame watch", || {
        if let Some(fr) = Frame::from_ptr(frame) {
            (*(user as *const F))(fr)
        }
        untrack(K_FRAME, frame as usize as c_int);   // the watch ends here (the closure freed once it has returned)
    })
}

/// A bone of a person's skeleton (human_skeleton), in sys::MML_BONE_* order.
#[derive(Clone, Debug)]
pub struct Bone {
    /// "pelvis", "back1"... "root"
    pub name: String,
    /// its LS3D frame; None: this model has no such bone
    pub frame: Option<Frame>,
    /// its world matrix now (row vectors)
    pub world: [f32; 16],
    /// its local rotation (w x y z) and position, in its parent's space
    pub rot: [f32; 4],
    pub pos: [f32; 3],
}

/// What a person plays (human_anim_state).
#[derive(Clone, Debug, Default)]
pub struct HumanAnim {
    /// the game's number of the animation playing, 0 none
    pub playing: i32,
    pub asked: i32,
    /// its file ("" none)
    pub name: String,
    /// 1 his own life, 4 an animation with a track, 6 his action queue
    pub state: i32,
    /// 1 on the back, -1 on the front, 0 neither
    pub lying: i32,
    pub time_ms: i32,
    pub length_ms: i32,
}

/// A bone of a skin (skin_set): a joint under the mesh by its name in the .4ds ("" the mesh's own space) and the
/// mesh's space at rest to the joint's (row vectors).
#[derive(Clone, Debug)]
pub struct SkinBone {
    pub joint: String,
    pub bind: [f32; 16],
}

/// A LOD's skin (skin_set, skin_get): up to 8 bones a vertex (`count` each, `index` and `weight` 8 a vertex).
#[derive(Clone, Debug, Default)]
pub struct SkinLod {
    pub bones: Vec<SkinBone>,
    pub count: Vec<u8>,
    pub index: Vec<u16>,
    pub weight: Vec<f32>,
}

/// LS3D's own skin of a model's mesh with its rest mesh (skin_get).
#[derive(Clone, Debug, Default)]
pub struct SkinMesh {
    pub mesh: String,
    pub lods: i32,
    pub skin: SkinLod,
    /// the vertices weighted by no bone (the last ones)
    pub rigid: u32,
    pub pos: Vec<f32>,
    pub normal: Vec<f32>,
    pub uv: Vec<f32>,
    pub index: Vec<u16>,
}

/// A mod's own item (item_define).
#[derive(Clone, Debug, Default)]
pub struct ItemDef<'a> {
    /// the mod's name for it ("rod")
    pub name: &'a str,
    /// what the game shows (None: the name)
    pub label: Option<&'a str>,
    /// the model put on the ground when dropped (None: like's)
    pub model: Option<&'a str>,
    /// the game's item it is made like (0: 16, a key)
    pub like: i32,
    /// sys::MML_ITEM_*; -1 like's
    pub flags: i32,
    /// the line when it is picked up (None: "<label> collected")
    pub collected: Option<&'a str>,
}

pub use sys::MmlOrderState as OrderState;

impl Host {
    /// An order for a person with a script (actor_spawn's people, the missions' NPCs): `code` in the missions'
    /// language and the people's own enemy_* commands (`enemy_move_to_frame 0, 1, run`; docs/SCRIPTS.md "Orders"),
    /// put into his own program and run by his AI; act[i] from `acts`, flt[i] from `flts`, frm[i] a frame at
    /// `points[i]`. Its id, None refused (the log says why).
    pub fn human_order(&self, human: Actor, code: &str, acts: &[Option<Actor>], flts: &[f32], points: &[[f32; 3]]) -> Option<i32> {
        let c = cstring(code);
        let acts: Vec<*mut core::ffi::c_void> = acts.iter().map(|a| a.map_or(ptr::null_mut(), Actor::as_ptr)).collect();
        let id = unsafe {
            f!(self, human_order)(
                self.module,
                human.as_ptr(),
                c.as_ptr(),
                acts.as_ptr(),
                acts.len() as c_int,
                flts.as_ptr(),
                flts.len() as c_int,
                points.as_ptr() as *const f32,
                points.len() as c_int,
            )
        };
        if id > 0 { Some(id) } else { None }
    }
    /// Where his order stands; None: no order of the loader's for him
    pub fn human_order_state(&self, human: Actor) -> Option<OrderState> {
        let mut s = OrderState { size: core::mem::size_of::<OrderState>() as u32, ..Default::default() };
        if unsafe { f!(self, human_order_state)(self.module, human.as_ptr(), &mut s) } != 0 { Some(s) } else { None }
    }
    /// The game's road network: the node nearest to `at` (what its drives, `enemy_car_moveto`, run between): its
    /// index and place; None: no mission, or a mission with no road network
    pub fn road_near(&self, at: [f32; 3]) -> Option<(i32, [f32; 3])> {
        let mut out = [0.0f32; 3];
        let id = unsafe { f!(self, road_near)(self.module, at.as_ptr(), out.as_mut_ptr()) };
        if id > 0 { Some((id - 1, out)) } else { None }
    }

    /// A person's bones (sys::MML_BONE_COUNT, in MML_BONE_* order); None: not a person known, or no skeleton
    pub fn human_skeleton(&self, human: Actor) -> Option<Vec<Bone>> {
        let mut b = vec![sys::MmlBone::default(); sys::MML_BONE_COUNT as usize];
        let n = unsafe { f!(self, human_skeleton)(self.module, human.as_ptr(), b.as_mut_ptr(), b.len() as c_int) };
        if n <= 0 {
            return None;
        }
        Some(
            b.iter()
                .map(|b| Bone { name: unsafe { text(b.name) }, frame: Frame::from_ptr(b.frame), world: b.world, rot: b.rot, pos: b.pos })
                .collect(),
        )
    }
    /// A bone's local rotation (w x y z) and/or position written, its world matrix made again: in RENDER_BEGIN,
    /// every frame the pose is to be drawn
    pub fn bone_set(&self, frame: Frame, rot: Option<[f32; 4]>, pos: Option<[f32; 3]>) -> bool {
        let r = rot.as_ref().map_or(ptr::null(), |r| r.as_ptr());
        let p = pos.as_ref().map_or(ptr::null(), |p| p.as_ptr());
        unsafe { f!(self, bone_set)(self.module, frame.as_ptr(), r, p) != 0 }
    }
    /// The actors within `radius` of a point, nearest first (type 0 any, 2 a person, 4 a car)
    pub fn world_near(&self, at: [f32; 3], radius: f32, kind: i32) -> Vec<Actor> {
        let near = f!(self, world_near);
        let mut v = vec![ptr::null_mut(); 64];
        let mut n = unsafe { near(self.module, at.as_ptr(), radius, kind, v.as_mut_ptr(), v.len() as c_int) }.max(0) as usize;
        if n > v.len() {
            v.resize(n, ptr::null_mut());
            n = (unsafe { near(self.module, at.as_ptr(), radius, kind, v.as_mut_ptr(), v.len() as c_int) }.max(0) as usize).min(v.len());
        }
        v.truncate(n);
        v.into_iter().filter_map(Actor::from_ptr).collect()
    }

    // ---- animations
    /// An animation of anims\ played as a mission plays one (flags sys::MML_ANIM_SIMPLE): its length in ms, 0 no
    /// such file, -1 refused
    pub fn human_anim_play(&self, human: Actor, anim: &str, flags: i32) -> i32 {
        let a = cstring(anim);
        unsafe { f!(self, human_anim_play)(self.module, human.as_ptr(), a.as_ptr(), flags) }
    }
    /// his own animation again at once
    pub fn human_anim_stop(&self, human: Actor) -> bool {
        unsafe { f!(self, human_anim_stop)(self.module, human.as_ptr()) > 0 }
    }
    /// one of his own animations played as another from now on (with None: his own again)
    pub fn human_anim_replace(&self, human: Actor, own: &str, with: Option<&str>) -> bool {
        let o = cstring(own);
        let w = with.map(cstring);
        unsafe { f!(self, human_anim_replace)(self.module, human.as_ptr(), o.as_ptr(), w.as_ref().map_or(ptr::null(), |w| w.as_ptr())) > 0 }
    }
    pub fn human_anim_state(&self, human: Actor) -> Option<HumanAnim> {
        let mut a = sys::MmlHumanAnim { size: core::mem::size_of::<sys::MmlHumanAnim>() as u32, ..Default::default() };
        if unsafe { f!(self, human_anim_state)(self.module, human.as_ptr(), &mut a) } <= 0 {
            return None;
        }
        Some(HumanAnim {
            playing: a.playing,
            asked: a.asked,
            name: unsafe { text(a.name) },
            state: a.state,
            lying: a.lying,
            time_ms: a.time_ms,
            length_ms: a.length_ms,
        })
    }
    /// A body the mod posed handed back to the game: he gets up from where and how it lies (blend_ms from the pose)
    pub fn human_get_up(&self, human: Actor, blend_ms: i32) -> bool {
        unsafe { f!(self, human_get_up)(self.module, human.as_ptr(), blend_ms) > 0 }
    }
    /// Cancel this mod's get-up blend before posing the body again; leave the game's animation running.
    pub fn human_get_up_cancel(&self, human: Actor) -> bool {
        unsafe { f!(self, human_get_up_cancel)(self.module, human.as_ptr()) > 0 }
    }
    /// A measured vehicle contact handled by the native game; call after the solver has returned.
    pub fn human_vehicle_contact(&self, human: Actor, vehicle: Actor, velocity: [f32; 3], point: [f32; 3]) -> bool {
        unsafe { f!(self, human_vehicle_contact)(self.module, human.as_ptr(), vehicle.as_ptr(), velocity.as_ptr(), point.as_ptr()) > 0 }
    }
    /// Hand over the current physics pose, in SDK bone order, without waiting for a rendered frame.
    pub fn human_get_up_pose(&self, human: Actor, pose: &[Bone], blend_ms: i32) -> bool {
        if pose.len() != sys::MML_BONE_COUNT as usize { return false; }
        let raw: Vec<sys::MmlBone> = pose.iter().map(|b| sys::MmlBone {
            name: ptr::null(), frame: b.frame.map_or(ptr::null_mut(), |f| f.as_ptr()),
            world: b.world, rot: b.rot, pos: b.pos,
        }).collect();
        unsafe { f!(self, human_get_up_pose)(self.module, human.as_ptr(), raw.as_ptr(), raw.len() as i32, blend_ms) > 0 }
    }

    // ---- what strikes people, before the game (docs/MODDING.md "Hits before the game")
    /// Every hit a person or a traffic pedestrian (the bool) takes, before the game reacts: the closure may change it
    /// and returns true to take it (the game's Hit does not run), false to let the game have it.
    pub fn hit_filter<F: Fn(Actor, bool, &mut HumanHit) -> bool + 'static>(&self, f: F) -> bool {
        let user = keep(f);
        let ok = unsafe {
            f!(self, hit_filter)(self.module, as_c!(on_hit::<F>, *mut c_void, c_int, *mut sys::MmlHumanHit, *mut c_void; c_int), user) != 0
        };
        if ok { slot("hit_filter", user) } else { release(user) }
        ok
    }
    pub fn hit_filter_remove(&self) -> bool {
        let ok = unsafe { f!(self, hit_filter)(self.module, None, ptr::null_mut()) != 0 };
        slot("hit_filter", ptr::null_mut());
        ok
    }
    /// The game's own Hit given to a person or a traffic pedestrian's element (type, dir, pos, damage, attacker, part)
    pub fn human_hit(&self, person: Actor, hit: &HumanHit) -> bool {
        unsafe { f!(self, human_hit)(self.module, person.as_ptr(), hit) != 0 }
    }
    /// A person's (or a pedestrian's) body for the bullets, as capsules in the world's space (given again as it
    /// moves); an empty slice takes the mod's away
    pub fn bullet_shape(&self, person: Actor, parts: &[Capsule]) -> bool {
        unsafe { f!(self, bullet_shape)(self.module, person.as_ptr(), parts.as_ptr(), parts.len() as c_int) != 0 }
    }

    /// Suspend or restore an articulated corpse's native moving collision proxies.
    pub fn human_corpse_collision(&self, person: Actor, suppress: bool) -> bool {
        host_fn!(self, human_corpse_collision)
            .is_some_and(|f| unsafe { f(self.module, person.as_ptr(), suppress as c_int) } != 0)
    }

    /// Let a projectile provider trace the corpse instead of the native volumes.
    pub fn bullet_shape_external(&self, person: Actor) -> bool {
        if host_fn!(self, frame_meshes).is_none() { return false; }
        unsafe {
            f!(self, bullet_shape)(self.module, person.as_ptr(), ptr::null(), sys::MML_BULLET_EXTERNAL_SHAPE) != 0
        }
    }
    /// Told (the closure, with the frame) when LS3D is about to free a frame or mesh the mod keeps; the watch ends
    /// there
    pub fn frame_watch<F: Fn(Frame) + 'static>(&self, frame: Frame, f: F) -> bool {
        let user = keep(f);
        let ok = unsafe { f!(self, frame_watch)(self.module, frame.as_ptr(), as_c!(on_gone::<F>, *mut c_void, *mut c_void), user) != 0 };
        let id = frame.as_ptr() as usize as c_int;
        if ok {
            untrack(K_FRAME, id);   // (the closure of a watch it replaces)
            track(K_FRAME, user, id);
        } else {
            release(user)
        }
        ok
    }
    /// The mod's watch on a frame taken away
    pub fn frame_unwatch(&self, frame: Frame) -> bool {
        let ok = unsafe { f!(self, frame_watch)(self.module, frame.as_ptr(), None, ptr::null_mut()) != 0 };
        untrack(K_FRAME, frame.as_ptr() as usize as c_int);
        ok
    }
    /// A shape in the world's space drawn as lines over the 3D world (ms 0: the next frame only)
    pub fn draw_world(&self, shape: &DrawShape) -> bool {
        let mut s = *shape;
        s.size = core::mem::size_of::<DrawShape>() as u32;
        unsafe { f!(self, draw_world)(self.module, &s) != 0 }
    }
    /// Every visual of the box (world) is among scene_pieces now (a body put there finds its ground)
    pub fn scene_ready(&self, lo: [f32; 3], hi: [f32; 3]) -> bool {
        unsafe { f!(self, scene_ready)(self.module, lo.as_ptr(), hi.as_ptr()) != 0 }
    }
    /// An actor (or a pedestrian's element) drawn at another size, pulsing when `bpm` is set; its physics and
    /// collision keep its own (None: its own size back)
    pub fn actor_scale(&self, actor: Actor, scale: Option<&ActorScale>) -> bool {
        match scale {
            Some(s) => {
                let mut s = *s;
                s.size = core::mem::size_of::<ActorScale>() as u32;
                unsafe { f!(self, actor_scale)(self.module, actor.as_ptr(), &s) != 0 }
            }
            None => unsafe { f!(self, actor_scale)(self.module, actor.as_ptr(), ptr::null()) != 0 },
        }
    }
    /// The pulses' shared beat starts now (every pulsing actor's): a hotkey tapped on the music's beat
    pub fn scale_beat(&self) -> bool {
        unsafe { f!(self, scale_beat)(self.module) != 0 }
    }
    /// The mod's shapes in the world taken away
    pub fn draw_world_clear(&self) -> bool {
        unsafe { f!(self, draw_world)(self.module, ptr::null()) != 0 }
    }
    /// The traffic's walkers (not actors: humans_list does not hold them)
    pub fn pedestrians_list(&self) -> Vec<Pedestrian> {
        let n = unsafe { f!(self, pedestrians_list)(self.module, ptr::null_mut(), 0) };
        let mut v: Vec<Pedestrian> = (0..n.max(0)).map(|_| unsafe { core::mem::zeroed() }).collect();
        let got = unsafe { f!(self, pedestrians_list)(self.module, v.as_mut_ptr(), v.len() as c_int) };
        v.truncate(got.max(0).min(v.len() as c_int) as usize);
        v
    }

    // ---- the inventory
    /// the rounds of the item in a slot (-1 leaves one as it is)
    pub fn item_ammo_set(&self, human: Actor, slot: i32, loaded: i32, reserve: i32) -> bool {
        unsafe { f!(self, item_ammo_set)(self.module, human.as_ptr(), slot, loaded, reserve) != 0 }
    }
    /// The magazine capacity and ordinary reserve declared for an item.
    pub fn item_ammo_capacity(&self, item: i32) -> Option<(i32, i32)> {
        let f = host_fn!(self, item_ammo_capacity)?;
        let (mut magazine, mut reserve) = (0, 0);
        (unsafe { f(item, &mut magazine, &mut reserve) } != 0).then_some((magazine, reserve))
    }
    /// an item taken from a person (every slot with it)
    pub fn human_take_item(&self, human: Actor, item: i32) -> bool {
        unsafe { f!(self, human_take_item)(self.module, human.as_ptr(), item) != 0 }
    }
    /// A mod's own item in the game's items' table; its id (kept for its name across runs)
    pub fn item_define(&self, def: &ItemDef) -> Option<i32> {
        let s = |o: Option<&str>| o.map(cstring);
        let (name, label, model, collected) = (cstring(def.name), s(def.label), s(def.model), s(def.collected));
        let p = |c: &Option<std::ffi::CString>| c.as_ref().map_or(ptr::null(), |c| c.as_ptr());
        let d = sys::MmlItemDef {
            size: core::mem::size_of::<sys::MmlItemDef>() as u32,
            name: name.as_ptr(),
            label: p(&label),
            model: p(&model),
            like: def.like,
            flags: def.flags,
            collected: p(&collected),
        };
        let id = unsafe { f!(self, item_define)(self.module, &d) };
        if id > 0 { Some(id) } else { None }
    }
    /// the id of "mod/name" (any mod's; "name": this mod's)
    pub fn item_find(&self, name: &str) -> Option<i32> {
        let n = cstring(name);
        let id = unsafe { f!(self, item_find)(self.module, n.as_ptr()) };
        if id > 0 { Some(id) } else { None }
    }

    // ---- skinning
    /// A model's single mesh ("Tommy", "base") skinned with these LODs (LOD i the mesh's LOD i), every person of the
    /// model alike, from its next skinning; an empty list takes the mod's skin of it away. Err: why it was refused.
    pub fn skin_set(&self, model: &str, mesh: &str, lods: &[SkinLod]) -> Result<(), String> {
        let (m, me) = (cstring(model), cstring(mesh));
        let names: Vec<Vec<std::ffi::CString>> = lods.iter().map(|l| l.bones.iter().map(|b| cstring(&b.joint)).collect()).collect();
        let bones: Vec<Vec<sys::MmlSkinBone>> = lods
            .iter()
            .zip(&names)
            .map(|(l, n)| l.bones.iter().zip(n).map(|(b, c)| sys::MmlSkinBone { joint: c.as_ptr(), bind: b.bind }).collect())
            .collect();
        let raw: Vec<sys::MmlSkinLod> = lods
            .iter()
            .zip(&bones)
            .map(|(l, b)| sys::MmlSkinLod {
                vertices: l.count.len() as u32,
                bones: b.len() as u32,
                bone: b.as_ptr(),
                count: l.count.as_ptr(),
                index: l.index.as_ptr(),
                weight: l.weight.as_ptr(),
            })
            .collect();
        for l in lods {
            let v = l.count.len() * sys::MML_SKIN_INFLUENCES as usize;
            if l.index.len() < v || l.weight.len() < v {
                return Err("index and weight: 8 a vertex".into());
            }
        }
        let mut err = [0 as core::ffi::c_char; 512];
        let r = unsafe {
            f!(self, skin_set)(self.module, m.as_ptr(), me.as_ptr(), raw.as_ptr(), raw.len() as c_int, err.as_mut_ptr(), err.len() as c_int)
        };
        if r != 0 { Ok(()) } else { Err(unsafe { text(err.as_ptr()) }) }
    }
    /// Every person skinned on the GPU from the next frame while any mod wants it (false: no more); false when the
    /// device cannot (skin.state's gpu tells why)
    pub fn skin_gpu(&self, on: bool) -> bool {
        unsafe { f!(self, skin_gpu)(self.module, on as c_int) != 0 }
    }
    /// LS3D's own skin of a model's mesh (None: its first single mesh) and LOD, from its .4ds, with its rest mesh
    pub fn skin_get(&self, model: &str, mesh: Option<&str>, lod: i32) -> Option<SkinMesh> {
        let m = cstring(model);
        let me = mesh.map(cstring);
        let mut o: sys::MmlSkinMesh = unsafe { core::mem::zeroed() };
        if unsafe { f!(self, skin_get)(self.module, m.as_ptr(), me.as_ref().map_or(ptr::null(), |c| c.as_ptr()), lod, &mut o) } == 0 {
            return None;
        }
        let v = o.skin.vertices as usize;
        let k = sys::MML_SKIN_INFLUENCES as usize;
        unsafe {
            let sl = |p: *const f32, n: usize| if p.is_null() { Vec::new() } else { core::slice::from_raw_parts(p, n).to_vec() };
            let bones = core::slice::from_raw_parts(o.skin.bone, o.skin.bones as usize)
                .iter()
                .map(|b| SkinBone { joint: text(b.joint), bind: b.bind })
                .collect();
            Some(SkinMesh {
                mesh: text(o.mesh.as_ptr()),
                lods: o.lods,
                skin: SkinLod {
                    bones,
                    count: core::slice::from_raw_parts(o.skin.count, v).to_vec(),
                    index: core::slice::from_raw_parts(o.skin.index, v * k).to_vec(),
                    weight: core::slice::from_raw_parts(o.skin.weight, v * k).to_vec(),
                },
                rigid: o.rigid,
                pos: sl(o.pos, v * 3),
                normal: sl(o.normal, v * 3),
                uv: sl(o.uv, v * 2),
                index: if o.index.is_null() { Vec::new() } else { core::slice::from_raw_parts(o.index, o.triangles as usize * 3).to_vec() },
            })
        }
    }
}
