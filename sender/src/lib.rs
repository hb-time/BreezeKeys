//! wifihid-sender library: shared modules for the CLI (`wifihid-sender`) and
//! the tray-first Windows/Linux desktop target (`wifihid-target`).
//!
//! Modules:
//!   * Wire Protocol v1 client/sender (`client`, `protocol`, `crypto`, `hid`,
//!     `coalescer`, `keymap`, `uri`, `capture`) used by the CLI subcommands.
//!   * Desktop target server (`receiver`) with system tray + pairing QR
//!     (`target`, and `uinput` on Linux).

pub mod capture;
pub mod client;
pub mod coalescer;
pub mod crypto;
pub mod hid;
pub mod keymap;
pub mod protocol;
pub mod receiver;
pub mod target;
#[cfg(target_os = "linux")]
pub mod uinput;
pub mod uri;
