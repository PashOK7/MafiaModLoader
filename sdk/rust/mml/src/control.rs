//! Control handed to the mod: keys and actions kept from the game, the player locked, a vehicle's physics (a car's,
//! the game's airplane's) replaced, read and written (docs/MODDING.md "Control").
use super::{guard, keep, release, slot};
use crate::{sys, Actor, Frame, Host, Vec3};
use core::ffi::{c_int, c_uint, c_void};
use core::ptr;

pub use sys::MmlVehicleBody as VehicleBody;
pub use sys::MmlCarInteraction as CarInteraction;
pub use sys::MmlRoadSeat as RoadSeat;
pub use sys::MmlCarDynamics as CarDynamics;
pub use sys::MmlCarDriveState as CarDriveState;
pub use sys::MmlGearboxState as GearboxState;

/// A direct shift holds manual mode. A mode alone keeps native up/down buttons.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GearboxSelector {
    Gear(i32),
    Manual,
    Automatic,
}

/// Use a selector, a clutch pedal (0 released to 1 fully down), or both.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct GearboxControl {
    pub selector: Option<GearboxSelector>,
    pub pedal: Option<f32>,
}

impl GearboxControl {
    fn native(self) -> sys::MmlGearboxControl {
        let (mode, gear) = match self.selector {
            Some(GearboxSelector::Gear(g)) => (sys::MML_GEARBOX_GEAR, g),
            Some(GearboxSelector::Manual) => (sys::MML_GEARBOX_MANUAL, 0),
            Some(GearboxSelector::Automatic) => (sys::MML_GEARBOX_AUTOMATIC, 0),
            None => (0, 0),
        };
        sys::MmlGearboxControl {
            size: core::mem::size_of::<sys::MmlGearboxControl>() as u32,
            flags: mode | if self.pedal.is_some() { sys::MML_GEARBOX_CLUTCH } else { 0 },
            gear,
            pedal: self.pedal.unwrap_or(0.0),
        }
    }
}

pub use sys::MmlWheelContact as WheelContact;
pub use sys::{MmlVehicleTelemetry as VehicleTelemetry, MmlWheelTelemetry as WheelTelemetry,
              MmlFfbState as FfbState, MmlFfbDevice as FfbDevice};
pub use sys::MmlRailwayMotionState as RailwayMotionState;
pub use sys::MmlTransportOccupant as TransportOccupant;
pub use sys::MmlTransportShot as TransportShot;

/// A vehicle's step as vehicle_hook gets it: its body before the step, written by the mod when it takes the step.
pub struct VehicleStep<'a>(&'a mut sys::MmlVehicleStep);
impl<'a> VehicleStep<'a> {
    pub fn raw(&mut self) -> &mut sys::MmlVehicleStep {
        self.0
    }
    pub fn car(&self) -> Option<Actor> {
        Actor::from_ptr(self.0.car)
    }
    /// this step's time (s)
    pub fn dt(&self) -> f32 {
        self.0.dt
    }
    /// the player's car
    pub fn player(&self) -> bool {
        self.0.player != 0
    }
    /// sys::MML_VEHICLE_CAR or MML_VEHICLE_AIRPLANE
    pub fn kind(&self) -> i32 {
        let has = self.0.size as usize >= core::mem::offset_of!(sys::MmlVehicleStep, kind) + 4;
        if has { self.0.kind } else { sys::MML_VEHICLE_CAR as i32 }
    }
    pub fn body(&mut self) -> &mut VehicleBody {
        &mut self.0.body
    }
}

unsafe extern "C-unwind" fn on_vehicle<F: Fn(&mut VehicleStep) -> bool>(s: *mut sys::MmlVehicleStep, user: *mut c_void) -> c_int {
    guard("a vehicle hook", || (*(user as *const F))(&mut VehicleStep(&mut *s)) as c_int)
}

unsafe extern "C-unwind" fn on_gearbox<F: Fn(Actor, u32, &GearboxState) -> Option<GearboxControl>>(
    car: *mut c_void, ms: u32, state: *const GearboxState, control: *mut sys::MmlGearboxControl, user: *mut c_void,
) -> c_int {
    guard("a gearbox provider", || {
        let Some(car) = Actor::from_ptr(car) else { return 0; };
        let Some(command) = (*(user as *const F))(car, ms, &*state) else { return 0; };
        *control = command.native();
        1
    })
}

unsafe extern "C-unwind" fn on_support<F: Fn(Actor) -> u32>(car: *mut c_void, user: *mut c_void) -> u32 {
    guard("a vehicle support query", || Actor::from_ptr(car).map(|car| (*(user as *const F))(car)).unwrap_or(0))
}

unsafe extern "C-unwind" fn on_car_interaction<F: Fn(&CarInteraction) -> bool>(
    event: *const CarInteraction, user: *mut c_void,
) -> c_int {
    guard("a car interaction filter", || (*(user as *const F))(&*event) as c_int)
}

impl Host {
    /// Per-client minimum impulse / mass in m/s for VEHICLE_CONTACT.
    pub fn vehicle_contact_threshold(&self, minimum: f32) -> bool {
        host_fn!(self, vehicle_contact_threshold).is_some_and(|f| unsafe { f(self.module, minimum) != 0 })
    }
    /// Claim or release the stock vehicle effect mute on the game thread.
    pub fn ffb_mute(&self, enabled: bool) -> bool {
        host_fn!(self, ffb_mute).is_some_and(|f| unsafe { f(self.module, enabled as i32) != 0 })
    }
    pub fn ffb_state(&self) -> Option<FfbState> {
        let f = host_fn!(self, ffb_state)?;
        let mut state: FfbState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<FfbState>() as u32;
        (unsafe { f(self.module, &mut state) } != 0).then_some(state)
    }
    pub fn ffb_device(&self, index: i32) -> Option<FfbDevice> {
        let f = host_fn!(self, ffb_device)?;
        let mut device: FfbDevice = unsafe { core::mem::zeroed() };
        device.size = core::mem::size_of::<FfbDevice>() as u32;
        (unsafe { f(self.module, index, &mut device) } != 0).then_some(device)
    }
    /// Filter native player car interactions. True consumes the action, except for exit notification.
    pub fn car_interaction_hook<F: Fn(&CarInteraction) -> bool + 'static>(&self, f: F) -> bool {
        let Some(hook) = host_fn!(self, car_interaction_hook) else { return false; };
        let user = keep(f);
        let ok = unsafe {
            hook(self.module, as_c!(on_car_interaction::<F>, *const CarInteraction, *mut c_void; c_int), user) != 0
        };
        if ok { slot("car_interaction", user) } else { release(user) }
        ok
    }
    pub fn car_interaction_unhook(&self) -> bool {
        let Some(hook) = host_fn!(self, car_interaction_hook) else { return false; };
        let ok = unsafe { hook(self.module, None, ptr::null_mut()) != 0 };
        if ok { slot("car_interaction", ptr::null_mut()); }
        ok
    }
    pub fn car_entry_can(&self, human: Actor, car: Actor, seat: i32) -> bool {
        host_fn!(self, car_entry_can).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr(), seat) != 0 })
    }
    pub fn car_entry_resume(&self, human: Actor, car: Actor, seat: i32, alternate: i32) -> bool {
        host_fn!(self, car_entry_resume).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr(), seat, alternate) != 0 })
    }
    pub fn car_pull_occupant(&self, human: Actor, car: Actor, seat: i32) -> bool {
        host_fn!(self, car_pull_occupant).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr(), seat) != 0 })
    }
    pub fn car_entry_reserved(&self, human: Actor, car: Actor, seat: i32) -> bool {
        host_fn!(self, car_entry_reserved).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr(), seat) != 0 })
    }
    pub fn car_entry_cancel(&self, human: Actor, car: Actor, seat: i32) -> bool {
        host_fn!(self, car_entry_cancel).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr(), seat) != 0 })
    }
    pub fn road_car_flags(&self, car: Actor) -> u32 {
        host_fn!(self, road_car_flags).map_or(0, |f| unsafe { f(self.module, car.as_ptr()) })
    }
    /// Current car or the last one shown by the speedometer.
    pub fn player_car(&self) -> Option<Actor> {
        let f = host_fn!(self, player_car)?;
        Actor::from_ptr(unsafe { f(self.module) })
    }

    /// Snapshot of the native engine, gearbox, steering and fuel.
    pub fn car_drive_state(&self, car: Actor) -> Option<CarDriveState> {
        let f = host_fn!(self, car_drive_state)?;
        let mut state: CarDriveState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<CarDriveState>() as u32;
        (unsafe { f(self.module, car.as_ptr(), &mut state) } != 0).then_some(state)
    }
    /// Only available while the local player occupies the driver's seat.
    pub fn car_gearbox_state(&self, car: Actor) -> Option<GearboxState> {
        let f = host_fn!(self, car_gearbox_state)?;
        let mut state: GearboxState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<GearboxState>() as u32;
        (unsafe { f(self.module, car.as_ptr(), &mut state) } != 0).then_some(state)
    }
    /// Replace this owner's request for this drive. Check state for acceptance and engagement.
    pub fn car_gearbox_set(&self, car: Actor, priority: i32, command: GearboxControl) -> bool {
        let Some(f) = host_fn!(self, car_gearbox_set) else { return false; };
        let ok = unsafe { f(self.module, car.as_ptr(), priority, &command.native()) != 0 };
        if ok { slot("gearbox", ptr::null_mut()); }
        ok
    }
    /// Choose a command before each native driver input. Return None to pass this update.
    /// The callback receives the driver's car, elapsed game milliseconds and the previous state.
    pub fn car_gearbox_provider<F>(&self, priority: i32, provider: F) -> bool
    where F: Fn(Actor, u32, &GearboxState) -> Option<GearboxControl> + 'static {
        let Some(f) = host_fn!(self, car_gearbox_provider) else { return false; };
        let user = keep(provider);
        let ok = unsafe {
            f(self.module, priority, as_c!(on_gearbox::<F>, *mut c_void, u32, *const GearboxState,
                *mut sys::MmlGearboxControl, *mut c_void; c_int), user) != 0
        };
        if ok { slot("gearbox", user); } else { release(user); }
        ok
    }
    /// Release this owner's held request or provider, including while on foot.
    pub fn car_gearbox_release(&self) -> bool {
        let Some(f) = host_fn!(self, car_gearbox_set) else { return false; };
        let ok = unsafe { f(self.module, ptr::null_mut(), 0, ptr::null()) != 0 };
        if ok { slot("gearbox", ptr::null_mut()); }
        ok
    }
    /// Request a physics step for a resting car without changing its velocity.
    pub fn vehicle_wake(&self, car: Actor) -> bool {
        host_fn!(self, vehicle_wake).map_or(false, |f| unsafe { f(self.module, car.as_ptr()) != 0 })
    }
    pub fn car_dynamics(&self, car: Actor) -> Option<CarDynamics> {
        let f = host_fn!(self, car_dynamics)?;
        let mut state: CarDynamics = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<CarDynamics>() as u32;
        (unsafe { f(self.module, car.as_ptr(), &mut state) } != 0).then_some(state)
    }
    /// Contact state from the last native wheel solve. Sample from the game thread after the mission tick.
    pub fn car_wheel_contact(&self, car: Actor, wheel: i32) -> Option<WheelContact> {
        let f = host_fn!(self, car_wheel_contact)?;
        let mut sample: WheelContact = unsafe { core::mem::zeroed() };
        sample.size = core::mem::size_of::<WheelContact>() as u32;
        (unsafe { f(self.module, car.as_ptr(), wheel, &mut sample) } != 0).then_some(sample)
    }
    pub fn car_add_velocity(&self, car: Actor, linear: Option<Vec3>, angular: Option<Vec3>) -> bool {
        let Some(f) = host_fn!(self, car_add_velocity) else { return false; };
        let linear = linear.as_ref().map_or(ptr::null(), |v| v);
        let angular = angular.as_ref().map_or(ptr::null(), |v| v);
        unsafe { f(self.module, car.as_ptr(), linear, angular) != 0 }
    }
    pub fn car_wheel_index(&self, car: Actor, visual: Frame) -> Option<i32> {
        let f = host_fn!(self, car_wheel_index)?;
        let index = unsafe { f(self.module, car.as_ptr(), visual.as_ptr()) };
        (index >= 0).then_some(index)
    }
    pub fn road_seats(&self, car: Actor) -> Vec<RoadSeat> {
        let Some(f) = host_fn!(self, road_seats) else { return Vec::new(); };
        let mut seats: [RoadSeat; sys::MML_ROAD_MAX_SEATS as usize] = unsafe { core::mem::zeroed() };
        let count = unsafe { f(self.module, car.as_ptr(), seats.as_mut_ptr(), seats.len() as i32) };
        seats[..seats.len().min(count.max(0) as usize)].to_vec()
    }
    pub fn road_seat_of(&self, human: Actor) -> Option<(Actor, i32)> {
        let f = host_fn!(self, road_seat_of)?;
        let mut seat = -1;
        let car = Actor::from_ptr(unsafe { f(self.module, human.as_ptr(), &mut seat) })?;
        Some((car, seat))
    }
    pub fn road_seat_attach(&self, human: Actor, car: Actor, seat: i32) -> bool {
        host_fn!(self, road_seat_attach).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr(), seat) != 0 })
    }
    pub fn road_seat_move(&self, human: Actor, car: Actor, source: i32, destination: i32) -> bool {
        host_fn!(self, road_seat_move).is_some_and(|f| unsafe {
            f(self.module, human.as_ptr(), car.as_ptr(), source, destination) != 0
        })
    }
    pub fn road_seat_detach(&self, human: Actor, car: Actor) -> bool {
        host_fn!(self, road_seat_detach).is_some_and(|f| unsafe { f(self.module, human.as_ptr(), car.as_ptr()) != 0 })
    }
    pub fn actor_sync_frame_position(&self, actor: Actor, world: Vec3) -> bool {
        host_fn!(self, actor_sync_frame_position).is_some_and(|f| unsafe { f(self.module, actor.as_ptr(), &world) != 0 })
    }
    /// Revalidate an occupant from a transport event in the same mission. Zero means it is gone.
    pub fn transport_occupant_flags(&self, occupant: &TransportOccupant) -> u32 {
        host_fn!(self, transport_occupant_flags).map_or(0, |f| unsafe { f(self.module, occupant) })
    }
    /// Native carriage nearest this world-space point.
    pub fn railway_carriage_at(&self, railway: Actor, world: Vec3) -> Option<i32> {
        let f = host_fn!(self, railway_carriage_at)?;
        let index = unsafe { f(self.module, railway.as_ptr(), &world) };
        (index >= 0).then_some(index)
    }
    pub fn railway_motion_state(&self, railway: Actor) -> Option<RailwayMotionState> {
        let f = host_fn!(self, railway_motion_state)?;
        let mut state: RailwayMotionState = unsafe { core::mem::zeroed() };
        state.size = core::mem::size_of::<RailwayMotionState>() as u32;
        (unsafe { f(self.module, railway.as_ptr(), &mut state) } != 0).then_some(state)
    }
    /// Frame and signed speed in metres per second. Carriage zero is the leading model.
    pub fn railway_carriage_frame(&self, railway: Actor, carriage: i32) -> Option<(Frame, f32)> {
        let f = host_fn!(self, railway_carriage_frame)?;
        let mut speed = 0.0;
        let frame = Frame::from_ptr(unsafe { f(self.module, railway.as_ptr(), carriage, &mut speed) })?;
        Some((frame, speed))
    }
    /// Hit point and surface normal from a segment in the carriage's local coordinates.
    pub fn railway_cabin_ray(&self, railway: Actor, carriage: i32, from: Vec3, to: Vec3) -> Option<(Vec3, Vec3)> {
        let f = host_fn!(self, railway_cabin_ray)?;
        let mut point = Vec3 { x: 0.0, y: 0.0, z: 0.0 };
        let mut normal = point;
        let hit = unsafe { f(self.module, railway.as_ptr(), carriage, &from, &to, &mut point, &mut normal) };
        (hit != 0).then_some((point, normal))
    }
    pub fn railway_passenger(&self, human: Actor) -> Option<(Actor, i32)> {
        let f = host_fn!(self, railway_passenger)?;
        let mut carriage = -1;
        let railway = Actor::from_ptr(unsafe { f(self.module, human.as_ptr(), &mut carriage) })?;
        Some((railway, carriage))
    }
    /// Board from the carriage's deck. None leaves the current railway through the native exit.
    pub fn railway_set_passenger(&self, human: Actor, rail: Option<(Actor, i32)>) -> bool {
        let Some(f) = host_fn!(self, railway_set_passenger) else { return false; };
        let (railway, carriage) = rail.map_or((ptr::null_mut(), 0), |(actor, index)| (actor.as_ptr(), index));
        unsafe { f(self.module, human.as_ptr(), railway, carriage) != 0 }
    }
    /// Additional measured wheel support for native car usability. Bit i is native wheel i.
    pub fn vehicle_support_hook<F: Fn(Actor) -> u32 + 'static>(&self, f: F) -> bool {
        let user = keep(f);
        let ok = unsafe { f!(self, vehicle_support_hook)(self.module, as_c!(on_support::<F>, *mut c_void, *mut c_void; u32), user) != 0 };
        if ok { slot("vehicle_support", user) } else { release(user) }
        ok
    }
    pub fn vehicle_support_unhook(&self) -> bool {
        let ok = unsafe { f!(self, vehicle_support_hook)(self.module, None, ptr::null_mut()) != 0 };
        slot("vehicle_support", ptr::null_mut());
        ok
    }
    /// The key kept from the game while on (the mod still sees it); let go at the unload
    pub fn key_capture(&self, key: i32, on: bool) -> bool {
        unsafe { f!(self, key_capture)(self.module, key, on as c_int) != 0 }
    }
    /// The action (action_slot's), both its bindings, kept from the game: it reads 0
    pub fn action_capture(&self, slot: i32, on: bool) -> bool {
        unsafe { f!(self, action_capture)(self.module, slot, on as c_int) != 0 }
    }
    /// The player's own control locked (the scripts' PLAYER_LOCKCONTROLS): the mod moves him
    pub fn player_lock(&self, on: bool) -> bool {
        unsafe { f!(self, player_lock)(self.module, on as c_int) != 0 }
    }
    /// f told of every vehicle's step (cars; airplanes too after vehicle_kinds): true, the game's physics skipped
    /// and the body is where it is after the step. One mod at a time; vehicle_unhook.
    pub fn vehicle_hook<F: Fn(&mut VehicleStep) -> bool + 'static>(&self, f: F) -> bool {
        let user = keep(f);
        let ok = unsafe { f!(self, vehicle_hook)(self.module, as_c!(on_vehicle::<F>, *mut sys::MmlVehicleStep, *mut c_void; c_int), user) != 0 };
        if ok { slot("vehicle", user) } else { release(user) }
        ok
    }
    pub fn vehicle_unhook(&self) -> bool {
        let ok = unsafe { f!(self, vehicle_hook)(self.module, None, ptr::null_mut()) != 0 };
        slot("vehicle", ptr::null_mut());
        ok
    }
    /// sys::MML_VEHICLES_CARS | _AIRPLANES
    pub fn vehicle_kinds(&self, kinds: u32) -> bool {
        unsafe { f!(self, vehicle_kinds)(self.module, kinds as c_uint) != 0 }
    }
    /// a vehicle's body now (a car or an airplane)
    pub fn vehicle_body(&self, car: Actor) -> Option<VehicleBody> {
        let mut b = VehicleBody::default();
        if unsafe { f!(self, vehicle_body)(self.module, car.as_ptr(), &mut b, ptr::null()) } != 0 { Some(b) } else { None }
    }
    pub fn vehicle_body_set(&self, car: Actor, body: &VehicleBody) -> bool {
        unsafe { f!(self, vehicle_body)(self.module, car.as_ptr(), ptr::null_mut(), body) != 0 }
    }
}

#[cfg(test)]
mod gearbox_tests {
    use super::*;
    use core::mem::{offset_of, size_of, zeroed};

    #[test]
    fn optional_driver_and_direct_selection() {
        unsafe extern "C" fn state(_: *mut sys::MmlMod, _: *mut c_void, s: *mut GearboxState) -> i32 {
            (*s).drive.gear = 4;
            (*s).drive.gear_effective = 3;
            ((*s).size as usize == size_of::<GearboxState>()) as i32
        }
        unsafe extern "C" fn request(_: *mut sys::MmlMod, car: *mut c_void, priority: i32,
                                    cmd: *const sys::MmlGearboxControl) -> i32 {
            if cmd.is_null() { return car.is_null() as i32; }
            (priority == -3 && (*cmd).size as usize == size_of::<sys::MmlGearboxControl>() &&
                (*cmd).flags == sys::MML_GEARBOX_GEAR | sys::MML_GEARBOX_CLUTCH &&
                (*cmd).gear == 0 && (*cmd).pedal == 0.75) as i32
        }
        let mut table: sys::MmlHost = unsafe { zeroed() };
        table.car_gearbox_set = Some(request);
        table.car_gearbox_state = Some(state);
        table.size = offset_of!(sys::MmlHost, car_gearbox_state) as u32;
        let old = Host { raw: &table, module: ptr::null_mut() };
        let car = Actor::from_ptr(core::ptr::NonNull::<u8>::dangling().as_ptr().cast()).unwrap();
        let cmd = GearboxControl { selector: Some(GearboxSelector::Gear(0)), pedal: Some(0.75) };
        assert!(old.car_gearbox_state(car).is_none());
        assert!(!old.car_gearbox_set(car, -3, cmd) && !old.car_gearbox_release());
        assert!(!old.car_gearbox_provider(1, |_, _, _| None));
        table.size = size_of::<sys::MmlHost>() as u32;
        let host = Host { raw: &table, module: ptr::null_mut() };
        let d = host.car_gearbox_state(car).unwrap().drive;
        assert_eq!((d.gear, d.gear_effective), (4, 3));
        assert!(host.car_gearbox_set(car, -3, cmd) && host.car_gearbox_release());
    }

    #[test]
    fn provider_handoff() {
        fn invoke<F: Fn(Actor, u32, &GearboxState) -> Option<GearboxControl>>(f: F) -> (i32, sys::MmlGearboxControl) {
            let mut s: GearboxState = unsafe { zeroed() };
            s.drive.gear_max = 4;
            let mut c = sys::MmlGearboxControl::default();
            let car = core::ptr::NonNull::<u8>::dangling().as_ptr().cast();
            let rc = unsafe { on_gearbox::<F>(car, 7, &s, &mut c, core::ptr::from_ref(&f).cast_mut().cast()) };
            (rc, c)
        }
        let (rc, cmd) = invoke(|_, ms, s| (ms == 7 && s.drive.gear_max == 4).then_some(
            GearboxControl { selector: Some(GearboxSelector::Gear(-1)), pedal: None }));
        assert_eq!((rc, cmd.flags, cmd.gear), (1, sys::MML_GEARBOX_GEAR, -1));
        assert_eq!(invoke(|_, _, _| None).0, 0);
    }
}
