use serde_json::{Value, json};
use std::collections::HashMap;
use std::ffi::{CStr, CString, c_char, c_void};
use std::{mem, ptr, slice};

type Buffer = *mut c_void;
type U32Out = unsafe extern "system" fn(Buffer, *mut u32) -> i32;
type Caps = unsafe extern "system" fn(Buffer, *mut [u32; 5]) -> i32;
type Format = unsafe extern "system" fn(Buffer, *mut u8, u32, *mut u32) -> i32;
type Cursor = unsafe extern "system" fn(Buffer, *mut u32, *mut u32) -> i32;
type Lock = unsafe extern "system" fn(
    Buffer,
    u32,
    u32,
    *mut *const u8,
    *mut u32,
    *mut *const u8,
    *mut u32,
    u32,
) -> i32;
type Unlock = unsafe extern "system" fn(Buffer, *const u8, u32, *const u8, u32) -> i32;

unsafe fn member<T: Copy>(buffer: Buffer, index: usize) -> T {
    let table = unsafe { *(buffer as *const *const *const c_void) };
    unsafe { mem::transmute_copy(&*table.add(index)) }
}

// IDirectSoundBuffer is a COM interface. The vtable indices below follow dsound.h.
// DSBLOCK_ENTIREBUFFER = 2; DSBSTATUS_PLAYING = 1 and DSBSTATUS_LOOPING = 4.
unsafe fn pcm(buffer: Buffer) -> Option<(Vec<f32>, u32)> {
    let mut caps = [20, 0, 0, 0, 0];
    let mut format = [0u8; 40];
    unsafe {
        if member::<Caps>(buffer, 3)(buffer, &mut caps) < 0
            || member::<Format>(buffer, 5)(
                buffer,
                format.as_mut_ptr(),
                format.len() as u32,
                ptr::null_mut(),
            ) < 0
            || !(1..=4_194_304).contains(&caps[2])
        {
            return None;
        }
    }
    let value = |i: usize| u16::from_le_bytes([format[i], format[i + 1]]);
    let (channels, block, bits) = (value(2) as usize, value(12) as usize, value(14));
    if value(0) != 1
        || !(1..=2).contains(&channels)
        || ![8, 16].contains(&bits)
        || block != channels * bits as usize / 8
    {
        return None;
    }
    let (mut a, mut b) = (ptr::null(), ptr::null());
    let (mut first, mut second) = (0, 0);
    let mut data = Vec::with_capacity(caps[2] as usize);
    unsafe {
        if member::<Lock>(buffer, 11)(buffer, 0, 0, &mut a, &mut first, &mut b, &mut second, 2) < 0
        {
            return None;
        }
        if first != 0 {
            data.extend_from_slice(slice::from_raw_parts(a, first as usize));
        }
        if second != 0 {
            data.extend_from_slice(slice::from_raw_parts(b, second as usize));
        }
        member::<Unlock>(buffer, 19)(buffer, a, first, b, second);
    }
    let samples: Vec<_> = data
        .chunks_exact(block)
        .map(|sample| {
            if bits == 8 {
                sample
                    .iter()
                    .map(|v| (*v as f32 - 128.) / 128.)
                    .sum::<f32>()
                    / channels as f32
            } else {
                sample
                    .chunks_exact(2)
                    .map(|v| i16::from_le_bytes([v[0], v[1]]) as f32 / 32768.)
                    .sum::<f32>()
                    / channels as f32
            }
        })
        .collect();
    (!samples.is_empty()).then_some((samples, block as u32))
}

struct Voice {
    source: usize,
    frequency: u32,
    volume: i32,
    restart: Option<u32>,
    looping: bool,
}

#[derive(Default)]
pub struct Capture {
    clips: Vec<(Vec<f32>, u32)>,
    ids: HashMap<usize, Option<usize>>,
    last: HashMap<usize, u32>,
    frames: Vec<Vec<Voice>>,
    wav: Vec<u8>,
}

impl Capture {
    unsafe fn tick(&mut self, vehicle: usize) {
        let mut frame = Vec::new();
        let mut active = HashMap::new();
        for (first, last) in [(0x64c, 0x6e8), (0x92c, 0x9cc)] {
            for offset in (first..=last).step_by(4) {
                let read = |address: usize| unsafe { ptr::read(address as *const usize) };
                let sound = read(vehicle + offset);
                if sound == 0 {
                    continue;
                }
                let voice = read(sound + 0x15c);
                if voice == 0 {
                    continue;
                }
                let buffer = read(voice + 8) as Buffer;
                if buffer.is_null() {
                    continue;
                }
                let (mut status, mut frequency, mut cursor, mut volume) = (0u32, 0u32, 0u32, 0u32);
                unsafe {
                    if member::<U32Out>(buffer, 9)(buffer, &mut status) < 0
                        || status & 1 == 0
                        || member::<U32Out>(buffer, 8)(buffer, &mut frequency) < 0
                        || frequency == 0
                        || member::<Cursor>(buffer, 4)(buffer, &mut cursor, ptr::null_mut()) < 0
                    {
                        continue;
                    }
                    member::<U32Out>(buffer, 6)(buffer, &mut volume);
                }
                let id = self.ids.entry(sound).or_insert_with(|| {
                    unsafe { pcm(buffer) }.map(|clip| {
                        let id = self.clips.len();
                        self.clips.push(clip);
                        id
                    })
                });
                let Some(source) = *id else {
                    continue;
                };
                let current = cursor / self.clips[source].1;
                if active.insert(source, current).is_some() {
                    continue;
                }
                let looping = status & 4 != 0;
                let start = self
                    .last
                    .get(&source)
                    .is_none_or(|last| !looping && current + 32 < *last);
                frame.push(Voice {
                    source,
                    frequency,
                    volume: volume as i32,
                    restart: start.then_some(current),
                    looping,
                });
            }
        }
        self.last = active;
        self.frames.push(frame);
    }

    fn render(&mut self) -> Value {
        const RATE: u32 = 48000;
        const STEP: usize = RATE as usize * 16 / 1000;
        let mut samples = vec![0.0_f32; STEP * (self.frames.len() + 1)];
        let mut position = vec![0.0_f64; self.clips.len()];
        let mut gains = vec![0.0_f32; self.clips.len()];
        for (frame, output) in self
            .frames
            .iter()
            .zip(samples[STEP..].chunks_exact_mut(STEP))
        {
            for v in frame {
                let data = &self.clips[v.source].0;
                let pos = &mut position[v.source];
                let gain = 10.0_f32.powf(v.volume as f32 / 2000.);
                if let Some(start) = v.restart {
                    *pos = start as f64;
                    gains[v.source] = 0.;
                }
                let before = gains[v.source];
                let step = v.frequency as f64 / RATE as f64;
                for (i, sample) in output.iter_mut().enumerate() {
                    let base = *pos as usize;
                    if base >= data.len() && !v.looping {
                        break;
                    }
                    let j = base % data.len();
                    let k = if v.looping {
                        (j + 1) % data.len()
                    } else {
                        (j + 1).min(data.len() - 1)
                    };
                    let f = pos.fract() as f32;
                    *sample += (data[j] + (data[k] - data[j]) * f)
                        * (before + (gain - before) * (i as f32 / 64.).min(1.));
                    *pos += step;
                }
                gains[v.source] = gain;
                if v.looping {
                    *pos %= data.len() as f64;
                }
            }
        }
        let peak = samples.iter().map(|v| v.abs()).fold(0.0_f32, f32::max);
        if peak < 1e-6 {
            return json!({"bytes":0,"sources":self.clips.len(),"ticks":self.frames.len(),"peak":peak});
        }
        let n = (samples.len() * 2) as u32;
        let mut wav = Vec::with_capacity(n as usize + 44);
        wav.extend(b"RIFF");
        wav.extend((n + 36).to_le_bytes());
        wav.extend(b"WAVEfmt ");
        wav.extend(16u32.to_le_bytes());
        wav.extend(1u16.to_le_bytes());
        wav.extend(1u16.to_le_bytes());
        wav.extend(RATE.to_le_bytes());
        wav.extend((2 * RATE).to_le_bytes());
        wav.extend(2u16.to_le_bytes());
        wav.extend(16u16.to_le_bytes());
        wav.extend(b"data");
        wav.extend(n.to_le_bytes());
        for value in samples {
            wav.extend((((value * (0.76 / peak)) * 32767.).round() as i16).to_le_bytes());
        }
        self.wav = wav;
        json!({"bytes":self.wav.len(),"sources":self.clips.len(),"ticks":self.frames.len(),"peak":peak})
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_fleet_audio_new() -> *mut Capture {
    Box::into_raw(Box::new(Capture::default()))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_audio_drop(value: *mut Capture) {
    if !value.is_null() {
        unsafe {
            drop(Box::from_raw(value));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_audio_tick(value: *mut Capture, vehicle: usize) {
    unsafe {
        (*value).tick(vehicle);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_audio_read(
    value: *mut Capture,
    request: *const c_char,
) -> *mut c_char {
    let capture = unsafe { &mut *value };
    let request: Value = serde_json::from_slice(unsafe { CStr::from_ptr(request).to_bytes() })
        .unwrap_or(Value::Null);
    let answer = if let Some(offset) = request.get("offset").and_then(Value::as_u64) {
        let first = (offset as usize).min(capture.wav.len());
        let last = (first + 65536).min(capture.wav.len());
        const HEX: &[u8; 16] = b"0123456789abcdef";
        let mut text = String::with_capacity(2 * (last - first));
        for &byte in &capture.wav[first..last] {
            text.push(HEX[(byte >> 4) as usize] as char);
            text.push(HEX[(byte & 15) as usize] as char);
        }
        json!({"hex": text})
    } else {
        capture.render()
    };
    CString::new(answer.to_string()).unwrap().into_raw()
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_audio_free(value: *mut c_char) {
    unsafe {
        drop(CString::from_raw(value));
    }
}
