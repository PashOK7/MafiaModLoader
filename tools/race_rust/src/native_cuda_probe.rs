//! Loopback link for the opt-in lab probe. Socket I/O belongs to the worker thread.
use super::{PreviewAction, PreviewModel, PreviewProposal, PreviewRequest, PreviewSearch};
use serde::Deserialize;
use serde_json::{Value, json};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::time::Duration;

#[derive(Deserialize)]
pub(super) struct Config {
    port: u16,
    scene: u64,
    pub(super) gate: usize,
}

#[derive(Default)]
pub(super) struct Status {
    in_flight: AtomicBool,
    applied: AtomicBool,
    dropped: AtomicBool,
    broken: AtomicBool,
}

impl Status {
    pub(super) fn reserve(&self) -> bool {
        !self.applied.load(Ordering::Acquire) && !self.broken.load(Ordering::Acquire)
            && !self.in_flight.swap(true, Ordering::AcqRel)
    }

    pub(super) fn finish(&self) {
        self.in_flight.store(false, Ordering::Release);
    }

    pub(super) fn applied(&self) {
        self.applied.store(true, Ordering::Release);
    }

    pub(super) fn flags(&self) -> u32 {
        (u32::from(self.dropped.load(Ordering::Relaxed)) << 5)
            | (u32::from(self.broken.load(Ordering::Relaxed)) << 7)
    }
}

fn request(
    socket: &mut BufReader<TcpStream>, model: &PreviewModel, config: &Config, source: &PreviewRequest,
) -> io::Result<Option<PreviewProposal>> {
    let driver = source.snapshot.driver.ok_or_else(|| io::Error::other("missing native driver state"))?;
    let previous_speed = source.snapshot.state.as_ref().and_then(|state| state.previous_speed)
        .ok_or_else(|| io::Error::other("missing native previous speed"))?;
    let stamp = json!({"scene":config.scene,"tick":source.tick});
    let payload = json!({"stamp":stamp,"gate":config.gate,"words":source.native.0.as_slice(),"rng":source.snapshot.rng,
        "spin_ramps":source.native.1,"previous_speed":previous_speed,"driver":driver,
        "guard":{"base": model.route.plans[source.policy], "actions":model.actions,
            "transition":model.steering_transitions[source.policy],"probe_correction":true}});
    serde_json::to_writer(socket.get_mut(), &payload)?;
    socket.get_mut().write_all(b"\n")?;
    let mut line = Vec::new();
    socket.by_ref().take(32769).read_until(b'\n', &mut line)?;
    if line.len() > 32768 || !line.ends_with(b"\n") {
        return Err(io::Error::other("invalid CUDA reply length"));
    }
    let reply: Value = serde_json::from_slice(&line)?;
    if reply["stamp"] != stamp || reply["status"] != "guard_scored" {
        return Err(io::Error::other(format!("unexpected CUDA reply: {reply}")));
    }
    if reply["previous_speed"].as_f64().map(|speed| (speed as f32).to_bits()) != Some(previous_speed.to_bits()) {
        return Err(io::Error::other("CUDA observation did not retain the previous native speed"));
    }
    if reply["selected"].is_null() { return Ok(None); }
    let action: PreviewAction = serde_json::from_value(reply["action"].clone())?;
    let id = reply["selected"].as_u64().and_then(|id| usize::try_from(id).ok())
        .filter(|&id| id > 0 && model.actions.get(id) == Some(&action))
        .ok_or_else(|| io::Error::other("unknown CUDA action"))?;
    Ok(Some(PreviewProposal { driver, captured: source.captured, tick: source.tick,
        action: model.actions[id], policy: source.policy }))
}

pub(super) fn start(model: Arc<PreviewModel>, config: Config) -> io::Result<PreviewSearch> {
    let addr = SocketAddr::from((Ipv4Addr::LOCALHOST, config.port));
    let stream = TcpStream::connect_timeout(&addr, Duration::from_millis(100))?;
    stream.set_nodelay(true)?;
    stream.set_read_timeout(Some(Duration::from_millis(250)))?;
    stream.set_write_timeout(Some(Duration::from_millis(100)))?;
    let (sender, receiver) = mpsc::sync_channel::<PreviewRequest>(1);
    let proposals = Arc::new(Mutex::new(std::array::from_fn(|_| None)));
    let ready = Arc::clone(&proposals);
    let cuda = Arc::new(Status::default());
    let status = Arc::clone(&cuda);
    let worker = std::thread::Builder::new().name("race-cuda-link".into()).spawn(move || {
        let mut socket = BufReader::new(stream);
        let mut observations = 0;
        while let Ok(source) = receiver.recv() {
            observations += 1;
            if observations == 1 {
                status.dropped.store(true, Ordering::Relaxed);
                status.finish();
                continue;
            }
            match request(&mut socket, &model, &config, &source) {
                Ok(Some(reply)) => {
                    if observations == 2 {
                        // Deliberately deliver a genuine GPU result after its admission deadline.
                        std::thread::sleep(Duration::from_millis(275));
                    }
                    if let Ok(mut slots) = ready.lock() { slots[source.lane] = Some(reply); }
                }
                Ok(None) => {}
                Err(_) => {
                    status.broken.store(true, Ordering::Release);
                    status.finish();
                    break;
                }
            }
            status.finish();
        }
    })?;
    Ok(PreviewSearch { requests: Some(sender), proposals, worker: Some(worker), cuda: Some(cuda) })
}
