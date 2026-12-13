//! User-mode runtime for the RDNA 3 DriverKit driver.
//!
//! * `proto`  — ABI shared with the dext (mirrors `common/RDNA3Shared.h`)
//! * `pm4`    — PM4 type-3 packet encoding (pure, testable on any host)
//! * `cmdbuf` — command-buffer builder on top of `pm4`
//! * `device` — IOKit client (macOS only)

pub mod cmdbuf;
pub mod pm4;
pub mod proto;

#[cfg(target_os = "macos")]
mod sys;
#[cfg(target_os = "macos")]
pub mod device;
#[cfg(target_os = "macos")]
pub use device::{DmaBuffer, Device, Error};
