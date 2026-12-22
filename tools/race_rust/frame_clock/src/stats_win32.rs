//! Win32 builds the architecture-neutral frame statistics without the Hf1 clock.
#![no_std]
mod stats;
#[allow(dead_code, non_camel_case_types, non_snake_case, non_upper_case_globals)]
#[path = "../../../../sdk/rust/mml/src/sys.rs"]
mod sys;

#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe { core::arch::asm!("ud2", options(noreturn, nostack)) }
}
