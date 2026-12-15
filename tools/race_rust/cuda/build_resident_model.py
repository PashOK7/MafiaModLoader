"""Extract the allocation-free operations for the experimental NVPTX build."""

import re
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def part(source, begin, end):
    start = source.index(begin)
    return source[start:source.index(end, start + len(begin))]


def read(name):
    return (ROOT / 'src' / f'{name}.rs').read_text(encoding='utf-8')


def portable(source):
    source = source.replace('crate::', 'super::').replace('std::', 'core::')
    source = source.replace('\nstruct RouteEdit(', '\npub(crate) struct RouteEdit(')
    source = source.replace('#[unsafe(no_mangle)]', '#[cfg_attr(target_arch = "nvptx64", unsafe(no_mangle))]')
    source = re.sub(r'#\[serde([^\]\n]*)\]', r'#[cfg_attr(not(target_arch = "nvptx64"), serde\1)]', source)
    def derive(match):
        names = match[1].split(', ')
        flags = [name for name in names if name.split('::')[-1] not in ('Deserialize', 'Serialize')]
        serde = [name for name in names if name not in flags]
        attributes = [f'#[derive({", ".join(flags)})]'] if flags else []
        if serde:
            attributes.append(f'#[cfg_attr(not(target_arch = "nvptx64"), derive({", ".join(serde)}))]')
        return '\n'.join(attributes)
    return re.sub(r'#\[derive\(([^\n]*)\)\]', derive, source)


def main(output):
    rollout = read('rollout')
    # This receipt owns a variable-length native word stream. The device
    # consumes the decoded release instead of the host receipt.
    observation = part(rollout, '#[derive(Deserialize)]\npub struct NativeRouteObservation',
                       '#[derive(Clone, Deserialize)]\nstruct Track')
    rollout = rollout.replace(observation, '', 1)
    bounds = read('route_bound')
    fleet = read('fleet')
    # The cold line planner allocates its drivetrain tables on the host.
    seed = part(fleet, '    pub(crate) fn seed_drive', '    pub(crate) fn compatible')
    fleet = fleet.replace(seed, '', 1)
    contacts = read('contacts')
    modules = {
        'pose': read('pose'),
        'body_contact': read('body_contact'),
        'power': read('power'),
        'impulse': read('impulse'),
        'suspension': read('suspension').replace('Option<&RoadIndex>', "Option<&RoadIndex<'_>>"),
        'contacts': (
            part(contacts, 'use crate::pose::V3;', 'use std::collections::HashMap;')
            + part(contacts, 'fn length(', '#[cfg(test)]')
            + part(contacts, 'pub fn road_hit(', 'pub struct RoadIndex')
            + part(contacts, 'fn road_hit_candidates', '#[test]\nfn indexed_ray')
            .removesuffix('#[cfg(test)]\n')
            + (ROOT / 'cuda' / 'device_index.rs').read_text()
        ),
        'fleet': (
            'use crate::power::{Power, finish as finish_power, prepare as prepare_power};\n'
            + part(fleet, '#[repr(C)]\npub struct Vehicle', '#[cfg(test)]\n#[test]\nfn steering_transition')
            + part(fleet, 'fn right(', '\n/// # Safety\n/// Array pointers')
        ),
        'route_bound': (
            'type Point = [f64; 2];\n'
            + part(bounds, 'pub(crate) struct Gate', '#[derive(Serialize)]').replace(
                'pub(crate) struct Gate', '#[derive(Clone, Deserialize, Serialize)]\npub(crate) struct Gate', 1)
            + part(bounds, 'fn minus(', 'fn unit(')
            + 'impl Gate {\n'
            + part(bounds, '    pub(crate) fn valid(&self)', 'pub(crate) fn ordered_gate_stations(')
        ),
        'rollout': (
            'use crate::contacts::{RoadIndex, Triangle, tyre_with_brakes};\n'
            'use crate::impulse::{Setup, Wheels, apply};\n'
            'use crate::pose::{Axes, V3, ZERO, add, advance, scale, sub};\n'
            'use crate::power::{Power, finish, prepare_with_pedal};\n'
            'use crate::suspension::{Airborne, Previous, Wheel};\n'
            'use crate::fleet::ShiftModel;\n'
            'use crate::route_bound::Gate;\n'
            + part(rollout, 'const STEP:', '#[derive(Clone, Deserialize)]\nstruct Track')
            + '#[derive(Clone, Copy)]\nstruct Command { ticks: usize, gas: f32, brake: f32, steer: f32, '
              'clutch: f32, handbrake: bool, gear: i32, line_bias: f32 }\n'
            + part(rollout, '#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]\npub struct RouteEdit',
                   '#[derive(Deserialize)]\nstruct ShiftWindow')
            + part(rollout, '#[derive(Clone, Copy, Deserialize, Serialize)]\nstruct Launch',
                   '#[cfg(test)]\n#[test]\nfn timed_launch')
            + part(rollout, '#[repr(C)]\n#[derive(Clone, Copy, Default, Deserialize, PartialEq, Serialize)]\npub struct PreviewAction',
                   '#[derive(Deserialize)]\npub struct RoutePreview')
            + part(rollout, '#[repr(C)]\n#[derive(Clone, Copy, Deserialize, Serialize)]\npub struct PreviewMemory',
                   '#[repr(C)]\npub struct PreviewDecision')
            + part(rollout, 'fn transition_value(', 'fn blend_route_window(')
            + 'impl Track<\'_> {\n' + part(rollout, '    fn wheel_clearance(&self,', '\n#[cfg(test)]\n#[test]\nfn wheel_clearance')
            + part(rollout, 'fn length(squared:', '    pub fn evaluate_route(').replace('impl Scene {', "impl Scene<'_> {")
            + part(rollout, '    fn has_asphalt_under(', '    pub fn audit_wheel_clearance(')
            + part(rollout, '    fn spatial_brake_pressure(', '    pub(crate) fn evaluate_actions(')
            + '}\n'
            + (ROOT / 'cuda' / 'device_rollout.rs').read_text()
        ),
    }
    with output.open('x', encoding='utf-8', newline='\n') as destination:
        for name, module in modules.items():
            module = portable(module)
            destination.write(f'pub mod {name} {{\n')
            destination.write('#[cfg(target_arch = "nvptx64")]\n#[allow(unused_imports)]\nuse super::device_float::*;\n')
            destination.write('#[cfg(not(target_arch = "nvptx64"))]\n#[allow(unused_imports)]\nuse serde::{Deserialize, Serialize};\n')
            destination.write(module)
            destination.write('\n}\n')


def pack_ptx(source, math, output):
    text = source.read_text(encoding='utf-8')
    device_math = math.read_text(encoding='utf-8')
    targets = lambda ptx: re.findall(r'^\.target (.*)$', ptx, re.M)
    if targets(text) != targets(device_math):
        raise ValueError('Rust and CUDA math target different GPUs')
    # No host formatting or panic runtime is available on device. The ordinary
    # bounds checks remain, and reaching one aborts the kernel at its trap.
    def substitute(match):
        declaration = match[1]
        if re.search(r'\brr_\w+\s*\(', declaration):
            return ''  # The CUDA math definitions precede the Rust calls.
        if '_ZN4core' not in declaration:
            return match[0]
        if not any(name in declaration for name in ('panicking', '3fmt', 'index_fail', 'expect_failed', 'unwrap_failed')):
            raise RuntimeError(f'unsupported device dependency: {declaration[:120]}')
        return '.visible .func' + declaration + '\n{\n\ttrap;\n}\n'
    text = re.sub(r'^\.extern \.func(.*?);', substitute, text, flags=re.M | re.S)
    text = re.sub(r'^\.(version|target|address_size)\s+.*$', '', text, flags=re.M)
    with output.open('x', encoding='utf-8', newline='\n') as destination:
        destination.write(device_math + '\n' + text)


if __name__ == '__main__':
    if sys.argv[1] == '--pack-ptx':
        pack_ptx(Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]))
    else:
        main(Path(sys.argv[1]))
