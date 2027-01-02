//! The frame's drawing: the render events' device and camera, the graphics bridge's passes (Direct3D 11), the scene
//! drawn from other cameras, the frame's camera replaced, the game's geometry hidden and captured, shaders on the
//! game's own drawing (Direct3D 9), the game's camera logic, the frame's measures (docs/MODDING.md "Drawing in the 3D
//! world" to "The game's camera"). With the feature `windows` the COM objects come typed (the `windows` crate's
//! ID3D11Device, IDirect3DDevice9...), borrowed: the host keeps them.
use super::{guard, keep, release, slot, take, track, untrack, K_PASS, K_VIEW};
use crate::{cstring, sys, text, Actor, Host};
use core::ffi::{c_char, c_int, c_void};
use core::ptr;

pub use sys::{
    MmlAtmosphereSettings as AtmosphereSettings, MmlAtmosphereState as AtmosphereState,
    MmlFrameStats as FrameStats, MmlGameCamera as GameCamera, MmlGfxConstants as GfxConstants, MmlGfxShowStats as GfxShowStats,
    MmlGfxView as GfxView,
    MmlRenderCamera as RenderCamera, MmlShadowSettings as ShadowSettings, MmlSharedFence as SharedFence, MmlSharedTexture as SharedTexture,
    MmlViewCamera as ViewCamera, MmlScopeLensSettings as ScopeLensSettings, MmlScopeLensState as ScopeLensState,
};

/// The graphics bridge's frame as a pass gets it (mml.h MmlGfxFrame; its shaders' side: mml/gfx/frame.hlsli).
#[derive(Clone, Copy)]
pub struct GfxFrame<'a>(&'a sys::MmlGfxFrame);

macro_rules! gfx_has {
    ($self:ident, $member:ident) => {
        ($self.0.size as usize >= core::mem::offset_of!(sys::MmlGfxFrame, $member) + core::mem::size_of_val(&$self.0.$member))
    };
}

impl<'a> GfxFrame<'a> {
    pub fn raw(&self) -> &'a sys::MmlGfxFrame {
        self.0
    }
    /// ID3D11Device* (the bridge's, shared by every mod)
    pub fn device(&self) -> *mut c_void {
        self.0.device
    }
    /// ID3D11DeviceContext*: its immediate context
    pub fn context(&self) -> *mut c_void {
        self.0.context
    }
    /// changes when the device is made anew: what the mod made on the old one is gone
    pub fn generation(&self) -> u32 {
        self.0.generation
    }
    /// PCI vendor and device IDs of the game's adapter, if known.
    pub fn adapter_ids(&self) -> Option<(u32, u32)> {
        if gfx_has!(self, adapter_device) && self.0.adapter_vendor != 0 {
            Some((self.0.adapter_vendor, self.0.adapter_device))
        } else {
            None
        }
    }
    /// the frame's constants (cbuffer MmlFrame, b0)
    pub fn constants(&self) -> &'a GfxConstants {
        unsafe { &*self.0.k }
    }
    /// ID3D11Buffer* holding them
    pub fn constants_buffer(&self) -> *mut c_void {
        self.0.constants
    }
    /// ID3D11ShaderResourceView*: linear view depth, metres (t0)
    pub fn depth(&self) -> *mut c_void {
        self.0.depth
    }
    /// ID3D11ShaderResourceView*: the frame so far (t1)
    pub fn color(&self) -> *mut c_void {
        self.0.color
    }
    /// ID3D11SamplerState*: point (s0), linear (s1)
    pub fn samplers(&self) -> (*mut c_void, *mut c_void) {
        (self.0.point, self.0.linear)
    }
    /// Optional MRT for a replacement surface's depth and motion, before temporal upscaling.
    pub fn temporal_target(&self) -> *mut c_void {
        if gfx_has!(self, temporal_target) { self.0.temporal_target } else { ptr::null_mut() }
    }
    /// ID3D11RenderTargetView*: the effects target (premultiplied RGBA16F), bound
    pub fn target(&self) -> *mut c_void {
        self.0.target
    }
    /// ID3D11VertexShader*: the full-screen triangle (bound): Draw(3, 0) covers the frame
    pub fn full_screen(&self) -> *mut c_void {
        self.0.full_screen
    }
    pub fn size(&self) -> (u32, u32) {
        (self.0.width, self.0.height)
    }
    /// the camera's matrices (row vectors)
    pub fn view(&self) -> &'a [f32; 16] {
        &self.0.view
    }
    pub fn proj(&self) -> &'a [f32; 16] {
        &self.0.proj
    }
    /// ID3D11ShaderResourceView*: the last frame's 2D pass (gfx_ui asked for), and how many there were
    pub fn ui(&self) -> Option<(*mut c_void, u32)> {
        if gfx_has!(self, ui_frames) && !self.0.ui.is_null() { Some((self.0.ui, self.0.ui_frames)) } else { None }
    }
    /// every mod's scene views drawn so far
    pub fn views(&self) -> &'a [GfxView] {
        if !gfx_has!(self, view_count) || self.0.views.is_null() {
            return &[];
        }
        unsafe { core::slice::from_raw_parts(self.0.views, self.0.view_count as usize) }
    }
    /// 0: the frame; a scene view's handle: the pass runs over that view (gfx_pass_views)
    pub fn in_view(&self) -> i32 {
        if gfx_has!(self, in_view) { self.0.in_view } else { 0 }
    }
    /// ID3D11ShaderResourceView*: the sun's shadow map (t2), while a mod wants it (shader_shadows)
    pub fn sun_shadow(&self) -> Option<*mut c_void> {
        if gfx_has!(self, sun_shadow) && !self.0.sun_shadow.is_null() { Some(self.0.sun_shadow) } else { None }
    }
    /// ID3D11ShaderResourceView*: each pixel's motion in pixels (R16G16_FLOAT, t3: this pixel plus it is where the
    /// surface was the frame before), while a mod wants them (Host::gfx_motion)
    pub fn motion(&self) -> Option<*mut c_void> {
        if gfx_has!(self, motion) && !self.0.motion.is_null() { Some(self.0.motion) } else { None }
    }
    /// the sub-pixel offset the world was drawn with (Host::gfx_jitter), in the pixels of the picture as drawn
    pub fn jitter(&self) -> [f32; 2] {
        if gfx_has!(self, jitter) { self.0.jitter } else { [0.0; 2] }
    }
    /// the size the world was drawn at: the frame's, except in the upscaler's call (Host::gfx_upscale), where depth,
    /// color and motion hold it at their top-left
    pub fn render_size(&self) -> (u32, u32) {
        if gfx_has!(self, render_height) && self.0.render_width != 0 { (self.0.render_width, self.0.render_height) } else { self.size() }
    }
}

#[cfg(feature = "windows")]
mod typed {
    use super::GfxFrame;
    use windows::core::Interface;
    use windows::Win32::Graphics::Direct3D11::{
        ID3D11Buffer, ID3D11Device, ID3D11DeviceContext, ID3D11RenderTargetView, ID3D11SamplerState, ID3D11ShaderResourceView,
        ID3D11VertexShader,
    };
    impl<'a> GfxFrame<'a> {
        pub fn d3d_device(&self) -> Option<&'a ID3D11Device> {
            unsafe { ID3D11Device::from_raw_borrowed(&self.0.device) }
        }
        pub fn d3d_context(&self) -> Option<&'a ID3D11DeviceContext> {
            unsafe { ID3D11DeviceContext::from_raw_borrowed(&self.0.context) }
        }
        pub fn d3d_constants(&self) -> Option<&'a ID3D11Buffer> {
            unsafe { ID3D11Buffer::from_raw_borrowed(&self.0.constants) }
        }
        pub fn d3d_depth(&self) -> Option<&'a ID3D11ShaderResourceView> {
            unsafe { ID3D11ShaderResourceView::from_raw_borrowed(&self.0.depth) }
        }
        pub fn d3d_color(&self) -> Option<&'a ID3D11ShaderResourceView> {
            unsafe { ID3D11ShaderResourceView::from_raw_borrowed(&self.0.color) }
        }
        pub fn d3d_point(&self) -> Option<&'a ID3D11SamplerState> {
            unsafe { ID3D11SamplerState::from_raw_borrowed(&self.0.point) }
        }
        pub fn d3d_linear(&self) -> Option<&'a ID3D11SamplerState> {
            unsafe { ID3D11SamplerState::from_raw_borrowed(&self.0.linear) }
        }
        pub fn d3d_target(&self) -> Option<&'a ID3D11RenderTargetView> {
            unsafe { ID3D11RenderTargetView::from_raw_borrowed(&self.0.target) }
        }
        pub fn d3d_full_screen(&self) -> Option<&'a ID3D11VertexShader> {
            unsafe { ID3D11VertexShader::from_raw_borrowed(&self.0.full_screen) }
        }
        /// a view's colour (RGBA8) and depth (R32F, metres)
        pub fn d3d_view(&self, i: usize) -> Option<(&'a ID3D11ShaderResourceView, &'a ID3D11ShaderResourceView)> {
            let v = self.views().get(i)?;
            unsafe { Some((ID3D11ShaderResourceView::from_raw_borrowed(&v.color)?, ID3D11ShaderResourceView::from_raw_borrowed(&v.depth)?)) }
        }
    }
    impl super::Host {
        /// gfx_shared_texture typed: the texture and its view, references of their own
        pub fn d3d_shared_texture(
            &self,
            name: &str,
        ) -> Option<(windows::Win32::Graphics::Direct3D11::ID3D11Texture2D, Option<ID3D11ShaderResourceView>, super::SharedTexture)> {
            let t = self.gfx_shared_texture(name)?;
            unsafe {
                let tex = windows::Win32::Graphics::Direct3D11::ID3D11Texture2D::from_raw_borrowed(&t.texture)?.clone();
                Some((tex, ID3D11ShaderResourceView::from_raw_borrowed(&t.srv).cloned(), t))
            }
        }
        /// The game's device as Direct3D 9 (the game on a Direct3D 9 wrapper, as in the labs), during the frame's
        /// drawing (RENDER_* events). A reference of its own (released when dropped).
        pub fn d3d9_device(&self) -> Option<windows::Win32::Graphics::Direct3D9::IDirect3DDevice9> {
            let p = self.render_device(9);
            unsafe { windows::Win32::Graphics::Direct3D9::IDirect3DDevice9::from_raw_borrowed(&p).cloned() }
        }
    }
}

/// The game's geometry LS3D drew (geom_capture): world-space triangles, by face group.
pub struct GeomCapture<'a>(&'a sys::MmlGeomCapture);
/// A face group of a capture
pub struct GeomGroup {
    pub visual: *const c_void,
    pub group: *const c_void,
    pub texture: String,
    pub first: u32,
    pub count: u32,
}
impl<'a> GeomCapture<'a> {
    pub fn raw(&self) -> &'a sys::MmlGeomCapture {
        self.0
    }
    /// every triangle: three corners (metres, the world)
    pub fn triangles(&self) -> &'a [[[f32; 3]; 3]] {
        if self.0.tris.is_null() {
            return &[];
        }
        unsafe { core::slice::from_raw_parts(self.0.tris as *const [[f32; 3]; 3], self.0.count as usize) }
    }
    pub fn groups(&self) -> Vec<GeomGroup> {
        if self.0.groups.is_null() {
            return Vec::new();
        }
        let g = unsafe { core::slice::from_raw_parts(self.0.groups, self.0.group_count as usize) };
        g.iter()
            .map(|g| GeomGroup { visual: g.visual, group: g.group, texture: unsafe { text(g.texture) }, first: g.first, count: g.count })
            .collect()
    }
    /// face groups whose buffers could not be read
    pub fn unreadable(&self) -> u32 {
        self.0.unreadable
    }
}

/// A rule of shader_add: which of the game's draws take a mod's Direct3D 9 shaders, and the shaders (mml.h
/// MmlShaderRule; sdk/include/mml/shaders/game.hlsli the constants, reference.hlsl the game's own picture).
#[derive(Clone, Default)]
pub struct ShaderRule<'a> {
    /// the draws' textures' names ("2kolo*.bmp"); None every one
    pub pattern: Option<&'a str>,
    /// sys::MML_SHADE_OBJECT | _LIGHTMAPPED | _BILLBOARD; 0 every kind
    pub kinds: u32,
    /// sys::MML_SHADE_OPAQUE | _ALPHATEST | _TRANSLUCENT | _ADDITIVE; 0 every class
    pub classes: u32,
    /// sys::MML_GEOM_FRAME | MML_GEOM_VIEWS; 0 both
    pub where_: u32,
    /// sys::MML_SHADE_ALL_PASSES, sys::MML_SHADE_SKINNED, sys::MML_SHADE_VERTEX_DATA
    pub flags: u32,
    /// HLSL the host compiles (with its entry points), or None
    pub source: Option<&'a str>,
    pub vs_entry: Option<&'a str>,
    pub ps_entry: Option<&'a str>,
    /// None: "vs_3_0", "ps_3_0"
    pub vs_target: Option<&'a str>,
    pub ps_target: Option<&'a str>,
    /// or compiled shaders (fxc's bytecode: mml-build's hlsl())
    pub vs_code: Option<&'a [u8]>,
    pub ps_code: Option<&'a [u8]>,
}

unsafe extern "C-unwind" fn on_pass<F: Fn(&GfxFrame)>(frame: *const sys::MmlGfxFrame, user: *mut c_void) {
    guard("a graphics pass", || (*(user as *const F))(&GfxFrame(&*frame)))
}

/// The frame at its showing (mml.h MmlGfxShow, gfx_show): the back buffer whole and the targets of the pictures to
/// show before it.
#[derive(Clone, Copy)]
pub struct GfxShow<'a>(&'a sys::MmlGfxShow);
impl<'a> GfxShow<'a> {
    /// the frame: its color the back buffer (the HUD on it), its depth, motion and camera as the passes had them
    pub fn frame(&self) -> GfxFrame<'a> {
        GfxFrame(unsafe { &*self.0.frame })
    }
    /// the pictures' targets (ID3D11RenderTargetView, B8G8R8A8_UNORM at the frame's size): as many as fit between two
    /// of the game's frames at the display's refresh
    pub fn extra(&self) -> &'a [*mut c_void] {
        &self.0.extra[..(self.0.max_extra as usize).min(self.0.extra.len())]
    }
    /// the time between the game's last frames (ms, smoothed: its own rate)
    pub fn interval_ms(&self) -> f64 {
        self.0.interval_ms
    }
    /// of it, the time the game spent outside Present (ms)
    pub fn work_ms(&self) -> f64 {
        self.0.work_ms
    }
    pub fn shows(&self) -> u64 {
        self.0.shows
    }
}
unsafe extern "C-unwind" fn on_show<F: Fn(&GfxShow) -> i32>(show: *const sys::MmlGfxShow, user: *mut c_void) -> c_int {
    guard("its showing", || (*(user as *const F))(&GfxShow(&*show)) as c_int)
}
unsafe extern "C-unwind" fn on_upscale<F: Fn(&GfxFrame) -> bool>(frame: *const sys::MmlGfxFrame, user: *mut c_void) -> c_int {
    guard("its upscaler", || (*(user as *const F))(&GfxFrame(&*frame)) as c_int)
}
unsafe extern "C-unwind" fn on_view<F: Fn(&mut ViewCamera) -> bool>(cam: *mut sys::MmlViewCamera, user: *mut c_void) -> c_int {
    guard("a camera", || (*(user as *const F))(&mut *cam) as c_int)
}

/// One actual native face-group draw, borrowed only for its observer callback. This is source geometry/material
/// data, not a claim that the entire world was captured or that unsupported deformation has been evaluated.
pub struct SceneDraw<'a> { host: Host, draw: &'a sys::MmlSceneDraw }
pub struct SceneGeometry { pub vertices: Vec<sys::MmlSceneVertex>, pub triangles: Vec<[u32; 3]>, pub source_fvf: u32 }
/// Owned result of bounded native mesh preparation. Missing boxes must be included as unknown ray coverage.
pub struct SceneCollection { pub frame:u64, pub visited:u32, pub selected:u32, pub draws:u32, pub missing:Vec<sys::MmlSceneMissing> }
impl<'a> SceneDraw<'a> {
    pub fn raw(&self) -> &'a sys::MmlSceneDraw { self.draw }
    /// Original procedural source transform/rotation parameters, copied during the current draw callback.
    pub fn billboard(&self) -> Option<sys::MmlSceneBillboard> {
        let host=self.host;let query=host_fn!(host,scene_draw_billboard)?;
        let mut value=sys::MmlSceneBillboard { size:core::mem::size_of::<sys::MmlSceneBillboard>() as u32,..Default::default() };
        if unsafe { query(host.module,self.draw,&mut value) }==0 { None } else { Some(value) }
    }
    /// Copy geometry now. Unreadable/GPU-posed/custom-shader sources remain unavailable, never rest-pose geometry.
    pub fn geometry(&self) -> Option<SceneGeometry> {
        let host=self.host;
        let query=host_fn!(host, scene_draw_geometry)?;
        let mut geometry=sys::MmlSceneGeometry { size: core::mem::size_of::<sys::MmlSceneGeometry>() as u32, ..Default::default() };
        if unsafe { query(self.host.module,self.draw,&mut geometry) }==0 { return None; }
        if geometry.vertex_stride < core::mem::size_of::<sys::MmlSceneVertex>() as u32 || geometry.vertices>1_000_000 || geometry.triangles>1_000_000 ||
            (geometry.vertices>0&&geometry.vertex.is_null()) || (geometry.triangles>0&&geometry.index.is_null()) { return None; }
        let vertices=(0..geometry.vertices as usize).map(|i| unsafe {
            core::ptr::read_unaligned(geometry.vertex.cast::<u8>().add(i*geometry.vertex_stride as usize).cast::<sys::MmlSceneVertex>())
        }).collect();
        let triangles=if geometry.triangles==0 { Vec::new() } else { unsafe { core::slice::from_raw_parts(geometry.index.cast::<[u32;3]>(),geometry.triangles as usize) }.to_vec() };
        Some(SceneGeometry { vertices,triangles,source_fvf:geometry.source_fvf })
    }
}
unsafe extern "C-unwind" fn on_scene_draw<F: for<'a> Fn(SceneDraw<'a>)>(draw:*const sys::MmlSceneDraw,user:*mut c_void) {
    guard("a native scene-draw observer", || { let (host,callback)=unsafe { &*(user as *const (Host,F)) };callback(SceneDraw { host:*host,draw:unsafe { &*draw } }); });
}
unsafe extern "C-unwind" fn on_geom<F: FnOnce(&GeomCapture) + 'static>(cap: *const sys::MmlGeomCapture, user: *mut c_void) {
    guard("a geometry capture", || {
        if let Some(Ok(f)) = take(user).map(|b| b.downcast::<F>()) {
            f(&GeomCapture(&*cap))
        }
    })
}

impl AtmosphereSettings {
    /// Fully initialized, neutral atmosphere request. Color is display-space RGB; extinction is per metre.
    pub fn neutral() -> Self {
        Self { size: core::mem::size_of::<Self>() as u32, scale_height: 60.0, color: [0.5; 3],
            sky_distance: 8000.0, max_opacity: 0.995, sky_blend: 1.0, anisotropy: 0.55,
            sky_falloff: 8.0, ..Self::default() }
    }
}

impl Host {
    /// One copied atmosphere request per mod. Higher priority wins; updates retain acquisition order.
    /// None releases; unload/fault releases automatically. Submit before the world's frame boundary.
    pub fn scene_atmosphere(&self, settings: Option<AtmosphereSettings>) -> bool {
        let p = settings.as_ref().map_or(ptr::null(), |s| s as *const AtmosphereSettings);
        unsafe { f!(self, scene_atmosphere)(self.module, p) != 0 }
    }
    /// This owner's request/selection and the shared selected parameters; readiness is from the last frame.
    pub fn scene_atmosphere_state(&self) -> Option<AtmosphereState> {
        let mut out = AtmosphereState { size: core::mem::size_of::<AtmosphereState>() as u32, ..Default::default() };
        (unsafe { f!(self, scene_atmosphere_state)(self.module, &mut out) } != 0).then_some(out)
    }
    // ---- the render events' device and camera
    /// The game's device: version 8 its IDirect3DDevice8, 9 its IDirect3DDevice9 (on a wrapper); null none. Valid
    /// while the game keeps it: ask each frame.
    pub fn render_device(&self, version: i32) -> *mut c_void {
        unsafe { f!(self, render_device)(version) }
    }
    /// The frame scene's camera as the device has it now (in RENDER_WORLD: the world's)
    pub fn render_camera(&self) -> Option<RenderCamera> {
        let mut c = RenderCamera { size: core::mem::size_of::<RenderCamera>() as u32, ..Default::default() };
        if unsafe { f!(self, render_camera)(&mut c) } != 0 { Some(c) } else { None }
    }

    /// Request or update the native D3D8 sniper lens. One owner at a time. None releases it.
    pub fn scope_lens_set(&self, mut settings: Option<ScopeLensSettings>) -> bool {
        let Some(set) = host_fn!(self, scope_lens_set) else { return false };
        if let Some(settings) = settings.as_mut() {
            settings.size = core::mem::size_of::<ScopeLensSettings>() as u32;
        }
        let settings = settings.as_ref().map_or(ptr::null(), |value| value as *const ScopeLensSettings);
        unsafe { set(self.module, settings) != 0 }
    }

    /// Last frame and counters for this mod's native sniper lens.
    pub fn scope_lens_state(&self) -> Option<ScopeLensState> {
        let state = host_fn!(self, scope_lens_state)?;
        let mut out = ScopeLensState { size: core::mem::size_of::<ScopeLensState>() as u32, ..Default::default() };
        (unsafe { state(self.module, &mut out) } != 0).then_some(out)
    }

    /// Request or release wireframe on the main world's triangle draws.
    pub fn scene_wireframe(&self, enabled: bool) -> bool {
        host_fn!(self, scene_wireframe).is_some_and(|set| unsafe { set(self.module, enabled as i32) != 0 })
    }

    // ---- the graphics bridge (the mod says "gfx": true in its mod.json and is on when the game starts)
    /// A pass over the frame (lower `order` first); its handle. f runs each frame of the mission's world.
    pub fn gfx_pass<F: Fn(&GfxFrame) + 'static>(&self, order: i32, f: F) -> Option<i32> {
        let user = keep(f);
        let h = unsafe { f!(self, gfx_pass)(self.module, order, as_c!(on_pass::<F>, *const sys::MmlGfxFrame, *mut c_void), user) };
        track(K_PASS, user, h)
    }
    /// f at each frame's showing: it draws pictures into `show.extra()` and returns how many, shown in turn before
    /// the frame, spaced over the frames' interval (frame generation); false: another mod has the showing. The
    /// closure is kept for the mod's life (gfx_show_off stops its calls).
    pub fn gfx_show<F: Fn(&GfxShow) -> i32 + 'static>(&self, f: F) -> bool {
        let user = keep(f);
        unsafe { f!(self, gfx_show)(self.module, as_c!(on_show::<F>, *const sys::MmlGfxShow, *mut c_void; c_int), user) != 0 }
    }
    /// Like gfx_show, with the presenter buffers sized for max_extra pictures.
    pub fn gfx_show_limited<F: Fn(&GfxShow) -> i32 + 'static>(&self, max_extra: i32, f: F) -> bool {
        let Some(show) = host_fn!(self, gfx_show_limited) else { return false };
        let user = keep(f);
        unsafe { show(self.module, max_extra, as_c!(on_show::<F>, *const sys::MmlGfxShow, *mut c_void; c_int), user) != 0 }
    }
    pub fn gfx_show_off(&self) {
        unsafe { f!(self, gfx_show)(self.module, None, ptr::null_mut()) };
    }
    /// The frame's world drawn from the next frame on with the game's projection offset by (x, y) of the pixels it
    /// is drawn at (the render size's under gfx_upscale; a temporal upscaler's sub-pixel samples); GfxFrame's jitter says what a frame was drawn with. False:
    /// another mod holds it
    pub fn gfx_jitter(&self, x: f32, y: f32) -> bool {
        unsafe { f!(self, gfx_jitter)(self.module, 1, x, y) != 0 }
    }
    pub fn gfx_jitter_off(&self) {
        unsafe { f!(self, gfx_jitter)(self.module, 0, 0.0, 0.0) };
    }
    /// The frame's world drawn at w x h from the next frame on (a temporal upscaler's render size; 0 0: the frame's
    /// own) and f called first among the passes to draw the whole frame from it into the target (true), or not (false:
    /// the bridge stretches it). The jitter is then in the render size's pixels. Called again when the size changes
    /// (each call keeps its closure for the mod's life). False: another mod is the upscaler
    pub fn gfx_upscale<F: Fn(&GfxFrame) -> bool + 'static>(&self, w: u32, h: u32, f: F) -> bool {
        let user = keep(f);
        unsafe {
            f!(self, gfx_upscale)(self.module, w, h, as_c!(on_upscale::<F>, *const sys::MmlGfxFrame, *mut c_void; c_int), user) != 0
        }
    }
    pub fn gfx_upscale_off(&self) {
        unsafe { f!(self, gfx_upscale)(self.module, 0, 0, None, ptr::null_mut()) };
    }
    pub fn gfx_pass_remove(&self, handle: i32) {
        unsafe { f!(self, gfx_pass_remove)(self.module, handle) };
        untrack(K_PASS, handle);
    }
    /// The frame's 2D pass for the passes: sys::MML_GFX_UI_OFF, _TAKE, _HIDE
    pub fn gfx_ui(&self, mode: i32) {
        unsafe { f!(self, gfx_ui)(self.module, mode) }
    }
    /// A pass also run over every scene view's picture (its effect in mirrors and reflections)
    pub fn gfx_pass_views(&self, pass: i32, on: bool) -> bool {
        unsafe { f!(self, gfx_pass_views)(self.module, pass, on as c_int) != 0 }
    }
    /// Each frame's motion vectors wanted (GfxFrame::motion, t3) or no more; false when the game's drawing cannot be
    /// followed (no wrapper's Direct3D 9)
    pub fn gfx_motion(&self, on: bool) -> bool {
        unsafe { f!(self, gfx_motion)(self.module, on as c_int) != 0 }
    }
    /// The graphics bridge's state: Some(Ok(())) on (the passes run), Some(Err(why)) off and why (the log's reason),
    /// None not yet (no pass, or no frame of the mission's world drawn since)
    pub fn gfx_state(&self) -> Option<Result<(), String>> {
        let mut why = [0 as c_char; 512];
        match unsafe { f!(self, gfx_state)(self.module, why.as_mut_ptr(), why.len() as c_int) } {
            1 => Some(Ok(())),
            0 => Some(Err(unsafe { core::ffi::CStr::from_ptr(why.as_ptr()) }.to_string_lossy().into_owned())),
            _ => None,
        }
    }
    /// What reached the display (mml.h gfx_show_stats): the game's frames, the things shown and the pictures among
    /// them (frame generation's), counted since the start; the pictures that fit now and the display's rate. None: a
    /// loader without it
    pub fn gfx_show_stats(&self) -> Option<GfxShowStats> {
        let f = host_fn!(self, gfx_show_stats)?;
        let mut s: GfxShowStats = unsafe { core::mem::zeroed() };
        s.size = core::mem::size_of::<GfxShowStats>() as u32;
        (unsafe { f(self.module, &mut s) } != 0).then_some(s)
    }
    /// The mod's 64-bit half's texture of that name (side.h texture_create) on the bridge's device, inside a pass:
    /// its ID3D11Texture2D and view (the loader's: valid in this pass), size, format and the half's generation;
    /// None: not there (yet)
    pub fn gfx_shared_texture(&self, name: &str) -> Option<SharedTexture> {
        let n = cstring(name);
        let mut t = SharedTexture {
            size: core::mem::size_of::<SharedTexture>() as u32,
            texture: ptr::null_mut(),
            srv: ptr::null_mut(),
            width: 0,
            height: 0,
            format: 0,
            generation: 0,
        };
        if unsafe { f!(self, gfx_shared_texture)(self.module, n.as_ptr(), &mut t) } != 0 { Some(t) } else { None }
    }
    /// The mod's 64-bit half's fence of that name (side.h fence_create) on the bridge's device, inside a pass: its
    /// ID3D11Fence (the loader's: valid in this pass; ID3D11DeviceContext4's Signal and Wait take it) and the half's
    /// generation; None: not there (yet), or a device without Direct3D 11.4
    pub fn gfx_shared_fence(&self, name: &str) -> Option<SharedFence> {
        let n = cstring(name);
        let mut t = SharedFence { size: core::mem::size_of::<SharedFence>() as u32, fence: ptr::null_mut(), generation: 0 };
        if unsafe { f!(self, gfx_shared_fence)(self.module, n.as_ptr(), &mut t) } != 0 { Some(t) } else { None }
    }

    // ---- the scene from another camera
    /// Supported scene-view flags; None on hosts predating the feature query.
    pub fn scene_view_features(&self) -> Option<u32> {
        let query = host_fn!(self, scene_view_features)?;
        Some(unsafe { query(self.module) })
    }
    /// Observe actual buffered scene draws. One callback per owner; native batching is bypassed while active.
    /// Do not draw recursively or mutate the game inside the callback. None on an older host is reported as false.
    pub fn scene_draw_observe<F: for<'a> Fn(SceneDraw<'a>) + 'static>(&self, callback:F) -> bool {
        let Some(register)=host_fn!(self,scene_draw_observe) else { return false; };
        let user=keep((*self,callback));
        let ok=unsafe { register(self.module,as_c!(on_scene_draw::<F>, *const sys::MmlSceneDraw, *mut c_void),user) }!=0;
        if ok { slot("scene_draw",user); } else { release(user); }ok
    }
    pub fn scene_draw_unobserve(&self) -> bool {
        let Some(register)=host_fn!(self,scene_draw_observe) else { return false; };
        let ok=unsafe { register(self.module,None,ptr::null_mut()) }!=0;
        if ok { slot("scene_draw",ptr::null_mut()); }ok
    }
    /// Explicit unculled mesh preparation without rasterization. Only in main RENDER_WORLD with this owner's
    /// observer registered. Source callbacks are emitted synchronously; returned missing boxes are copied now.
    pub fn scene_draw_collect(&self,lo:[f32;3],hi:[f32;3]) -> Option<SceneCollection> {
        self.scene_draw_collect_flags(lo,hi,0)
    }
    /// Keep native city blocks for a bounded source region; None releases this owner's request.
    pub fn scene_residency(&self,bounds:Option<([f32;3],[f32;3])>) -> bool {
        let Some(set)=host_fn!(self,scene_residency) else { return false; };
        match bounds {
            Some((lo,hi))=>unsafe { set(self.module,lo.as_ptr(),hi.as_ptr())!=0 },
            None=>unsafe { set(self.module,ptr::null(),ptr::null())!=0 },
        }
    }
    /// Follow the current resolved main camera with a native source-region cube; None releases the request.
    pub fn scene_residency_camera(&self,radius:Option<f32>) -> bool {
        let Some(set)=host_fn!(self,scene_residency_camera) else { return false; };
        unsafe { set(self.module,radius.unwrap_or(0.0))!=0 }
    }
    pub fn scene_residency_state(&self) -> Option<sys::MmlSceneResidencyState> {
        let get=host_fn!(self,scene_residency_state)?;
        let mut state=sys::MmlSceneResidencyState { size:core::mem::size_of::<sys::MmlSceneResidencyState>() as u32,..Default::default() };
        if unsafe { get(self.module,&mut state) }==0 { None } else { Some(state) }
    }
    /// Index active city blocks and request bounded uploads. Pass None to release the service.
    /// The optional center selects a world position. Otherwise the service follows the main camera.
    pub fn scene_texture_prefetch(&self, region: Option<(f32, u32, Option<[f32; 3]>)>) -> bool {
        let Some(set) = host_fn!(self, scene_texture_prefetch) else { return false };
        let settings = region.map(|(radius, bytes_per_frame, center)| sys::MmlTexturePrefetchSettings {
            size: core::mem::size_of::<sys::MmlTexturePrefetchSettings>() as u32,
            flags: if center.is_some() { sys::MML_TEXTURE_PREFETCH_CENTER } else { 0 },
            bytes_per_frame,
            radius,
            center: center.unwrap_or_default(),
        });
        unsafe { set(self.module, settings.as_ref().map_or(ptr::null(), |value| value)) != 0 }
    }
    /// Early upload requests and completions for this owner.
    pub fn scene_texture_prefetch_state(&self) -> Option<sys::MmlTexturePrefetchState> {
        let get = host_fn!(self, scene_texture_prefetch_state)?;
        let mut state = sys::MmlTexturePrefetchState {
            size: core::mem::size_of::<sys::MmlTexturePrefetchState>() as u32,
            ..Default::default()
        };
        (unsafe { get(self.module, &mut state) } != 0).then_some(state)
    }
    /// Simulate regional retirement and bounded uploads without accessing the GPU.
    /// None ends the audit. The regular prefetch service and the audit are exclusive.
    pub fn scene_texture_audit(&self, options: Option<(f32, u32, u32, u32)>) -> bool {
        self.scene_texture_audit_with_flags(options, 0)
    }
    /// Simulate retirement with optional native visibility limits. Check the available feature flags.
    pub fn scene_texture_audit_with_flags(&self, options: Option<(f32, u32, u32, u32)>, flags: u32) -> bool {
        if options.is_some() && self.scene_texture_audit_features() & flags != flags { return false; }
        let Some(set) = host_fn!(self, scene_texture_audit) else { return false };
        let request = options.map(|(radius, bytes_per_batch, retention_ms, upload_ms)| sys::MmlTextureAuditSettings {
            size: core::mem::size_of::<sys::MmlTextureAuditSettings>() as u32,
            bytes_per_batch, retention_ms, upload_ms, radius, flags,
        });
        unsafe { set(self.module, request.as_ref().map_or(ptr::null(), |value| value)) != 0 }
    }
    pub fn scene_texture_audit_features(&self) -> u32 {
        host_fn!(self, scene_texture_audit_features).map_or(0, |get| unsafe { get(self.module) })
    }
    /// Drain audit transitions in QPC order and return the number of records and cumulative overflow.
    pub fn scene_texture_audit_read(&self, out: &mut [sys::MmlTextureAuditEvent]) -> Option<(usize, u64)> {
        let read = host_fn!(self, scene_texture_audit_read)?;
        let mut dropped = 0;
        let count = unsafe { read(self.module, out.as_mut_ptr(), out.len().try_into().ok()?, &mut dropped) };
        Some((count as usize, dropped))
    }
    /// Supported collection flags. Older hosts with the extended collector support billboards.
    pub fn scene_draw_collect_features(&self) -> u32 {
        if let Some(features)=host_fn!(self,scene_draw_collect_features) {
            unsafe { features(self.module) }
        } else if host_fn!(self,scene_draw_collect_ex).is_some() { sys::MML_SCENE_COLLECT_BILLBOARDS } else { 0 }
    }
    /// Submit CPU-only scene preparation.
    /// # Safety
    /// The callback cannot panic or call game/host/D3D APIs. `user` must be safe on a worker
    /// thread and remain valid until this ticket is joined or the mod is unloaded.
    pub unsafe fn scene_owned_submit(&self,callback:unsafe extern "C" fn(*mut c_void),user:*mut c_void) -> Option<u64> {
        let submit=host_fn!(self,scene_owned_submit)?;
        let ticket=unsafe { submit(self.module,Some(callback),user) };
        (ticket!=0).then_some(ticket)
    }
    /// Drain a submitted scene job on the game thread. Cancelling never publishes its result.
    pub fn scene_owned_join(&self,ticket:u64,cancel:bool) -> bool {
        let Some(join)=host_fn!(self,scene_owned_join) else { return false; };
        unsafe { join(self.module,ticket,cancel as i32)!=0 }
    }
    /// Opt into supported procedural sources or a bounded query domain.
    /// Queries and filter support must stay inside any requested clipped domain.
    pub fn scene_draw_collect_flags(&self,lo:[f32;3],hi:[f32;3],flags:u32) -> Option<SceneCollection> {
        if (0..3).any(|a| !lo[a].is_finite() || !hi[a].is_finite() || lo[a]>hi[a]) { return None; }
        let mut result=sys::MmlSceneCollection { size:core::mem::size_of::<sys::MmlSceneCollection>() as u32,..Default::default() };
        let accepted=if flags==0 { unsafe { host_fn!(self,scene_draw_collect)?(self.module,lo.as_ptr(),hi.as_ptr(),&mut result) } }
            else { unsafe { host_fn!(self,scene_draw_collect_ex)?(self.module,lo.as_ptr(),hi.as_ptr(),flags,&mut result) } };
        if accepted==0 { return None; }
        if result.missing_count>1_000_000 || (result.missing_count>0&&result.missing.is_null()) { return None; }
        let missing=if result.missing_count==0 { Vec::new() } else { unsafe { core::slice::from_raw_parts(result.missing,result.missing_count as usize) }.to_vec() };
        Some(SceneCollection { frame:result.frame,visited:result.visited,selected:result.selected,draws:result.draws,missing })
    }
    /// A view of the mission's scene (0, 0: the frame's size): f places its camera each frame (false: left out
    /// this frame); its picture reaches the passes (GfxFrame::views). Its handle.
    pub fn scene_view<F: Fn(&mut ViewCamera) -> bool + 'static>(&self, width: i32, height: i32, f: F) -> Option<i32> {
        let user = keep(f);
        let h = unsafe { f!(self, scene_view)(self.module, width, height, as_c!(on_view::<F>, *mut sys::MmlViewCamera, *mut c_void; c_int), user) };
        track(K_VIEW, user, h)
    }
    pub fn scene_view_remove(&self, handle: i32) {
        unsafe { f!(self, scene_view_remove)(self.module, handle) };
        untrack(K_VIEW, handle);
    }

    // ---- the frame's camera
    /// The frame drawn from the mod's camera: f changes the game's (filled in) and returns true to draw from it.
    /// One override at a time (the last mod's); camera_release gives it back.
    pub fn camera_override<F: Fn(&mut ViewCamera) -> bool + 'static>(&self, f: F) -> bool {
        let user = keep(f);
        let ok = unsafe { f!(self, camera_override)(self.module, as_c!(on_view::<F>, *mut sys::MmlViewCamera, *mut c_void; c_int), user) != 0 };
        if ok { slot("camera", user) } else { release(user) }
        ok
    }
    pub fn camera_release(&self) -> bool {
        let ok = unsafe { f!(self, camera_override)(self.module, None, ptr::null_mut()) != 0 };
        slot("camera", ptr::null_mut());
        ok
    }
    /// Register this owner's prioritized main-camera provider. False in the callback tries the next owner.
    /// Registration returns false on an older loader. Use `camera_provider_release` to remove it.
    pub fn camera_provider<F: Fn(&mut ViewCamera) -> bool + 'static>(&self, priority: i32, f: F) -> bool {
        let Some(register) = host_fn!(self, camera_provider) else { return false; };
        let user = keep(f);
        let ok = unsafe {
            register(self.module, priority, as_c!(on_view::<F>, *mut sys::MmlViewCamera, *mut c_void; c_int), user) != 0
        };
        if ok { slot("camera_provider", user) } else { release(user) }
        ok
    }
    pub fn camera_provider_release(&self) -> bool {
        let Some(register) = host_fn!(self, camera_provider) else { return false; };
        let ok = unsafe { register(self.module, 0, None, ptr::null_mut()) != 0 };
        if ok { slot("camera_provider", ptr::null_mut()); }
        ok
    }
    /// Capture both bindings only while this owner provides the main-world camera.
    pub fn camera_action_capture(&self, action: i32, on: bool) -> bool {
        let Some(capture) = host_fn!(self, camera_action_capture) else { return false; };
        unsafe { capture(self.module, action, on as c_int) != 0 }
    }
    /// Supply the selected camera provider's analog sample and edge for the next native update only.
    pub fn camera_action_send(&self, action: i32, held: f32, pressed: f32) -> bool {
        host_fn!(self, camera_action_send).is_some_and(|send| unsafe { send(self.module, action, held, pressed) != 0 })
    }
    /// The ray through a screen point (800x600 units): its origin and unit direction
    pub fn camera_ray(&self, x: f32, y: f32) -> Option<([f32; 3], [f32; 3])> {
        let (mut o, mut d) = ([0f32; 3], [0f32; 3]);
        if unsafe { f!(self, camera_ray)(self.module, x, y, o.as_mut_ptr(), d.as_mut_ptr()) } != 0 { Some((o, d)) } else { None }
    }

    // ---- the game's own camera logic
    pub fn game_camera(&self) -> Option<GameCamera> {
        let mut c = GameCamera { size: core::mem::size_of::<GameCamera>() as u32, ..Default::default() };
        if unsafe { f!(self, game_camera)(self.module, &mut c) } != 0 { Some(c) } else { None }
    }
    /// the camera's mode name ("P Behind")
    pub fn game_camera_mode_name(c: &GameCamera) -> String {
        crate::c_text(&c.mode_name)
    }
    /// sys::MML_GAMECAM_*: only a mode the player's state allows
    pub fn game_camera_mode(&self, mode: i32) -> bool {
        unsafe { f!(self, game_camera_mode)(self.module, mode) != 0 }
    }
    /// radians across, held (0: the game's back)
    pub fn game_camera_fov(&self, fov: f32) -> bool {
        unsafe { f!(self, game_camera_fov)(self.module, fov) != 0 }
    }
    /// Projection ownership flags (sys::MML_CAMERA_PROJECTION_*). Null selects the game's camera.
    /// Native projection hooks must preserve an EXACT frustum and not multiply an absolute FOV.
    pub fn camera_projection_state(&self, camera: *const c_void) -> i32 {
        unsafe { f!(self, camera_projection_state)(self.module, camera) }
    }

    // ---- the frame's measures
    pub fn frame_stats(&self) -> Option<FrameStats> {
        let mut s = FrameStats { size: core::mem::size_of::<FrameStats>() as u32, ..Default::default() };
        if unsafe { f!(self, frame_stats)(self.module, &mut s) } != 0 { Some(s) } else { None }
    }

    // ---- the game's own geometry
    /// The face groups whose texture matches ("00test*.bmp") not drawn where `where_` says (sys::MML_GEOM_*; 0 all)
    pub fn geom_hide(&self, pattern: &str, where_: i32) -> Option<i32> {
        let p = cstring(pattern);
        let h = unsafe { f!(self, geom_hide)(self.module, p.as_ptr(), where_) };
        if h > 0 { Some(h) } else { None }
    }
    /// one taken back (0: all the mod's)
    pub fn geom_show(&self, handle: i32) {
        unsafe { f!(self, geom_show)(self.module, handle) }
    }
    /// The matching face groups of the next frame of the mission's world, read from LS3D's buffers; f once
    pub fn geom_capture<F: FnOnce(&GeomCapture) + 'static>(&self, pattern: &str, f: F) -> bool {
        let p = cstring(pattern);
        let user = keep(f);
        let ok = unsafe { f!(self, geom_capture)(self.module, p.as_ptr(), as_c!(on_geom::<F>, *const sys::MmlGeomCapture, *mut c_void), user) != 0 };
        if !ok {
            release(user);
        }
        ok
    }

    // ---- shaders on the game's own drawing
    /// A rule's shaders on the draws it picks; its handle, or the host's (and the compiler's) message
    pub fn shader_add(&self, rule: &ShaderRule) -> Result<i32, String> {
        let s = |o: Option<&str>| o.map(cstring);
        let (pattern, source, vse, pse, vst, pst) =
            (s(rule.pattern), s(rule.source), s(rule.vs_entry), s(rule.ps_entry), s(rule.vs_target), s(rule.ps_target));
        let p = |c: &Option<std::ffi::CString>| c.as_ref().map_or(ptr::null(), |c| c.as_ptr());
        let r = sys::MmlShaderRule {
            size: core::mem::size_of::<sys::MmlShaderRule>() as u32,
            pattern: p(&pattern),
            kinds: rule.kinds,
            classes: rule.classes,
            where_: rule.where_,
            flags: rule.flags,
            source: p(&source),
            vs_entry: p(&vse),
            ps_entry: p(&pse),
            vs_target: p(&vst),
            ps_target: p(&pst),
            vs_code: rule.vs_code.map_or(ptr::null(), |c| c.as_ptr() as *const c_void),
            vs_size: rule.vs_code.map_or(0, |c| c.len()),
            ps_code: rule.ps_code.map_or(ptr::null(), |c| c.as_ptr() as *const c_void),
            ps_size: rule.ps_code.map_or(0, |c| c.len()),
        };
        let mut err = vec![0 as c_char; 2048];
        let h = unsafe { f!(self, shader_add)(self.module, &r, err.as_mut_ptr(), err.len() as c_int) };
        if h != 0 { Ok(h) } else { Err(crate::c_text(&err)) }
    }
    /// one taken back (0: every one of the mod's)
    pub fn shader_remove(&self, handle: i32) -> bool {
        unsafe { f!(self, shader_remove)(self.module, handle) != 0 }
    }
    /// The rule's own registers c160..c223 (handle 0: every rule of the mod's), 4 floats a register from `reg`;
    /// Ok(the rules set)
    pub fn shader_constants(&self, handle: i32, reg: i32, values: &[[f32; 4]]) -> Result<i32, String> {
        let mut err = [0 as c_char; 256];
        let n = unsafe {
            f!(self, shader_constants)(self.module, handle, reg, values.as_ptr() as *const f32, values.len() as c_int, err.as_mut_ptr(),
                                       err.len() as c_int)
        };
        if n > 0 { Ok(n) } else { Err(unsafe { core::ffi::CStr::from_ptr(err.as_ptr()) }.to_string_lossy().into_owned()) }
    }
    /// A float4 a vertex of the mod's for a visual's LOD (the rules with MML_SHADE_VERTEX_DATA: TEXCOORD7); empty takes
    /// it away
    pub fn shader_vertex_data(&self, visual: &str, lod: i32, attr: &[[f32; 4]]) -> bool {
        let v = cstring(visual);
        let p = if attr.is_empty() { ptr::null() } else { attr.as_ptr() as *const f32 };
        unsafe { f!(self, shader_vertex_data)(self.module, v.as_ptr(), lod, p, attr.len() as c_int) != 0 }
    }
    /// The sun's shadow map for the rules' shaders (None: no longer wanted)
    pub fn shader_shadows(&self, settings: Option<ShadowSettings>) -> bool {
        let p = settings.as_ref().map_or(ptr::null(), |s| s as *const ShadowSettings);
        unsafe { f!(self, shader_shadows)(self.module, p) != 0 }
    }
    /// Explicit direction for the shared shadow map: visible sky sun (true), scene light (false).
    /// The most recent active explicit request wins; None releases this mod's request.
    pub fn shader_shadows_from(&self, settings: Option<ShadowSettings>, visible_sun: bool) -> bool {
        let p = settings.as_ref().map_or(ptr::null(), |s| s as *const ShadowSettings);
        unsafe { f!(self, shader_shadows_from)(self.module, p, if visible_sun { sys::MML_SHADOW_SUN as c_int } else { sys::MML_SHADOW_SCENE as c_int }) != 0 }
    }

    /// Fit shadows to visible receivers in a world-space height range; settings retain the desired texel density.
    pub fn shader_shadows_fit(&self, settings: Option<ShadowSettings>, visible_sun: bool, min_y: f32, max_y: f32) -> bool {
        let p = settings.as_ref().map_or(ptr::null(), |s| s as *const ShadowSettings);
        unsafe { f!(self, shader_shadows_fit)(self.module, p,
            if visible_sun { sys::MML_SHADOW_SUN as c_int } else { sys::MML_SHADOW_SCENE as c_int }, min_y, max_y) != 0 }
    }

    /// Finite shadow receivers, copied by the host; displacement bounds the absolute offset on each world axis.
    pub fn shader_shadows_surface(&self, settings: Option<ShadowSettings>, visible_sun: bool, triangles: &[[f32; 9]], displacement: f32) -> bool {
        if triangles.len() > 1_000_000 { return false; }
        let p = settings.as_ref().map_or(ptr::null(), |s| s as *const ShadowSettings);
        unsafe { f!(self, shader_shadows_surface)(self.module, p,
            if visible_sun { sys::MML_SHADOW_SUN as c_int } else { sys::MML_SHADOW_SCENE as c_int },
            triangles.as_ptr().cast(), triangles.len() as u32, displacement) != 0 }
    }

    // ---- the meshes the game draws
    /// The box (the world) whose scenery the mod wants scanned; None: none
    pub fn scene_focus(&self, bounds: Option<([f32; 3], [f32; 3])>) -> bool {
        let (lo, hi) = bounds.map_or((ptr::null(), ptr::null()), |(l, h)| (l.as_ptr(), h.as_ptr()));
        // (the arrays live through the call: `bounds` is this frame's)
        let r = unsafe { f!(self, scene_focus)(self.module, lo, hi) != 0 };
        let _ = &bounds;
        r
    }
    /// The last scan's pieces touching the mod's box, to f (their arrays are the host's until the next frame)
    pub fn scene_pieces<R>(&self, f: impl FnOnce(&[MeshPiece]) -> R) -> R {
        let get = f!(self, scene_pieces);
        let n = unsafe { get(self.module, ptr::null_mut(), 0) }.max(0) as usize;
        let mut v = vec![sys::MmlMeshPiece::default(); n];
        let n = (unsafe { get(self.module, v.as_mut_ptr(), v.len() as c_int) }.max(0) as usize).min(v.len());
        let pieces: Vec<MeshPiece> = v[..n].iter().map(MeshPiece).collect();
        f(&pieces)
    }
    /// An actor's visuals now (a car's body, doors, wheels, posed), to f; None: no model
    pub fn actor_meshes<R>(&self, actor: Actor, f: impl FnOnce(&[MeshPiece]) -> R) -> Option<R> {
        let get = f!(self, actor_meshes);
        let n = unsafe { get(self.module, actor.as_ptr(), ptr::null_mut(), 0) };
        if n < 0 {
            return None;
        }
        let mut v = vec![sys::MmlMeshPiece::default(); n as usize];
        let n = (unsafe { get(self.module, actor.as_ptr(), v.as_mut_ptr(), v.len() as c_int) }.max(0) as usize).min(v.len());
        let pieces: Vec<MeshPiece> = v[..n].iter().map(MeshPiece).collect();
        Some(f(&pieces))
    }
}

impl Host {
    /// Rigid visual meshes under a live frame, with optional hidden-root traversal.
    pub fn frame_meshes<R>(&self, root: crate::Frame, flags: u32, f: impl FnOnce(&[MeshPiece]) -> R) -> Option<R> {
        let get = host_fn!(self, frame_meshes)?;
        let n = unsafe { get(self.module, root.as_ptr(), ptr::null_mut(), 0, flags) };
        if n < 0 { return None; }
        let mut v = vec![sys::MmlMeshPiece::default(); n as usize];
        let n = unsafe { get(self.module, root.as_ptr(), v.as_mut_ptr(), v.len() as c_int, flags) };
        if n < 0 { return None; }
        let pieces: Vec<_> = v[..(n as usize).min(v.len())].iter().map(MeshPiece).collect();
        Some(f(&pieces))
    }

    /// Actor meshes with optional hidden-root traversal for physical geometry. Child visibility is respected.
    pub fn actor_meshes_ex<R>(&self, actor: Actor, flags: u32, f: impl FnOnce(&[MeshPiece]) -> R) -> Option<R> {
        let get = f!(self, actor_meshes_ex);
        let n = unsafe { get(self.module, actor.as_ptr(), flags, ptr::null_mut(), 0) };
        if n < 0 { return None; }
        let mut v = vec![sys::MmlMeshPiece::default(); n as usize];
        let n = (unsafe { get(self.module, actor.as_ptr(), flags, v.as_mut_ptr(), v.len() as c_int) }.max(0) as usize).min(v.len());
        let pieces: Vec<MeshPiece> = v[..n].iter().map(MeshPiece).collect();
        Some(f(&pieces))
    }
}

/// A mesh the game draws (scene_pieces, actor_meshes): one visual's triangles at its finest LOD.
#[derive(Clone, Copy)]
pub struct MeshPiece<'a>(&'a sys::MmlMeshPiece);
impl<'a> MeshPiece<'a> {
    pub fn raw(&self) -> &'a sys::MmlMeshPiece {
        self.0
    }
    pub fn visual(&self) -> *mut c_void {
        self.0.visual
    }
    /// its vertices' space to the world now
    pub fn world(&self) -> &'a [f32; 16] {
        &self.0.world
    }
    pub fn positions(&self) -> &'a [[f32; 3]] {
        slice(self.0.pos as *const [f32; 3], self.0.vertices)
    }
    pub fn normals(&self) -> &'a [[f32; 3]] {
        slice(self.0.normal as *const [f32; 3], self.0.vertices)
    }
    pub fn triangles(&self) -> &'a [[u32; 3]] {
        slice(self.0.index as *const [u32; 3], self.0.triangles)
    }
    /// each triangle's material flags (the .4ds bits)
    pub fn materials(&self) -> &'a [u32] {
        slice(self.0.material, self.0.triangles)
    }
    pub fn version(&self) -> u32 {
        self.0.version
    }
    pub fn moving(&self) -> bool {
        self.0.moving != 0
    }
}

#[cfg(test)]
mod tests {
    use super::{sys, GfxFrame};
    use core::mem::{offset_of, size_of};

    #[test]
    fn adapter_ids_require_the_complete_tail_and_a_vendor() {
        // This ABI record contains only integers, floats and raw pointers.
        let mut frame: sys::MmlGfxFrame = unsafe { core::mem::zeroed() };
        frame.size = size_of::<sys::MmlGfxFrame>() as u32;
        assert_eq!(GfxFrame(&frame).adapter_ids(), None);
        frame.adapter_vendor = 0x1002;
        frame.adapter_device = 0x73ff;
        frame.size = offset_of!(sys::MmlGfxFrame, adapter_vendor) as u32;
        assert_eq!(GfxFrame(&frame).adapter_ids(), None);
        frame.size = offset_of!(sys::MmlGfxFrame, adapter_device) as u32;
        assert_eq!(GfxFrame(&frame).adapter_ids(), None);
        frame.size += size_of::<u32>() as u32;
        assert_eq!(GfxFrame(&frame).adapter_ids(), Some((0x1002, 0x73ff)));
    }
}

pub(crate) fn slice<'a, T>(p: *const T, n: c_int) -> &'a [T] {
    if p.is_null() || n <= 0 { &[] } else { unsafe { core::slice::from_raw_parts(p, n as usize) } }
}
