//! User-mode runtime for the RDNA 3 DriverKit driver.
//!
//! * `proto`    — ABI shared with the dext (mirrors `common/RDNA3Shared.h`)
//! * `pm4`      — PM4 type-3 packet encoding (pure, testable on any host)
//! * `cmdbuf`   — command-buffer builder on top of `pm4`
//! * `device`   — IOKit client (macOS only)
//! * `shader`   — AIR -> SPIR-V translation (Metal acceleration path)
//! * `metal`    — Metal-to-Vulkan bridge for the plugin bundle

pub mod cmdbuf;
pub mod pm4;
pub mod proto;

#[cfg(feature = "accel")]
pub mod shader;

#[cfg(all(target_os = "macos", feature = "accel"))]
pub mod metal;

#[cfg(target_os = "macos")]
mod sys;
#[cfg(target_os = "macos")]
pub mod device;
#[cfg(target_os = "macos")]
pub use device::{DmaBuffer, Device, Error};