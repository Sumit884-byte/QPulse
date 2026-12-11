// SPDX-License-Identifier: MIT
//! Feature C: Rust / Tokio compatibility layer for QNX Neutrino 8.0.
//!
//! Target: `aarch64-unknown-nto-qnx800`. Two things Tokio and other async
//! runtimes need are missing or different on Neutrino, so this crate wraps
//! them behind one API that also builds on a Linux host:
//!
//! * [`peer_cred`] - peer credentials of a connected socket. QNX (and the
//!   BSDs) expose `getpeereid()`; Linux has only `SO_PEERCRED`, so the shim
//!   translates. Unix-domain peer identity is what a Tokio `UnixStream`
//!   listener needs to authenticate a client.
//! * [`hardware_info`] - CPU count / name / MHz / clock frequency. On QNX this
//!   comes from `_SYSPAGE_ENTRY`, via the small C shim in `nto_syspage.c`
//!   (the entry offsets are resolved by the QNX headers, not guessed here).
//!   On a host it comes from `/proc/cpuinfo`.
//! * [`runtime_config`] / [`build_runtime`] - sizes an async runtime from the
//!   detected hardware, keeping one core free for the `SCHED_FIFO` sensor
//!   subscriber so async work cannot preempt it on its own core.
//!
//! `build_runtime` needs the optional `tokio-runtime` feature.
//!
//! Build/test on a Linux host:  cargo test
//! With the Tokio glue:        cargo test --features tokio-runtime
//! Cross-build for the target:  qcc -Vgcc_ntoaarch64le -c nto_syspage.c
//!                              cargo build --target aarch64-unknown-nto-qnx800

use std::io;

/// The QNX target this shim is written for.
pub const QNX_TARGET: &str = "aarch64-unknown-nto-qnx800";

/// Upper bound on async worker threads: beyond this the scheduling cost on a
/// small automotive SoC outweighs the parallelism.
pub const MAX_WORKER_THREADS: usize = 8;

/* ------------------------------------------------------------------------- */
/* Peer credentials                                                          */
/* ------------------------------------------------------------------------- */

/// Effective credentials of the process on the other end of a socket.
///
/// `getpeereid()` does not expose a pid, so neither does this type; that keeps
/// the value identical in meaning on QNX, the BSDs and Linux.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PeerCred {
    /// Effective user id of the peer.
    pub uid: u32,
    /// Effective group id of the peer.
    pub gid: u32,
}

/// Peer credentials of a connected socket.
///
/// # Errors
/// [`io::ErrorKind::Unsupported`] on platforms without peer credentials,
/// [`io::ErrorKind::InvalidInput`] if the socket is not connected, or the OS
/// error from `getpeereid()`/`getsockopt()`.
#[cfg(unix)]
pub fn peer_cred<F>(sock: &F) -> io::Result<PeerCred>
where
    F: std::os::fd::AsRawFd,
{
    peer_cred_raw(sock.as_raw_fd())
}

/// [`peer_cred`] for a raw file descriptor.
#[cfg(unix)]
pub fn peer_cred_raw(fd: std::os::fd::RawFd) -> io::Result<PeerCred> {
    let (uid, gid) = sys::peer_cred(fd)?;
    Ok(PeerCred { uid, gid })
}

/// Always [`io::ErrorKind::Unsupported`]: no peer credentials off unix.
#[cfg(not(unix))]
pub fn peer_cred_raw(_fd: i32) -> io::Result<PeerCred> {
    Err(unsupported())
}

#[allow(dead_code)] // used by the non-unix and unlisted-unix fallbacks only
fn unsupported() -> io::Error {
    io::Error::new(
        io::ErrorKind::Unsupported,
        "peer credentials are not available on this platform",
    )
}

#[cfg(target_os = "nto")]
mod sys {
    use core::ffi::c_int;

    extern "C" {
        // <unistd.h>: int getpeereid(int s, uid_t *euid, gid_t *egid);
        fn getpeereid(s: c_int, euid: *mut u32, egid: *mut u32) -> c_int;
    }

    pub fn peer_cred(fd: c_int) -> std::io::Result<(u32, u32)> {
        let mut uid = 0u32;
        let mut gid = 0u32;
        // SAFETY: both out-parameters point at live, correctly typed locals.
        let rc = unsafe { getpeereid(fd, &mut uid, &mut gid) };
        if rc == -1 {
            return Err(std::io::Error::last_os_error());
        }
        Ok((uid, gid))
    }
}

#[cfg(any(
    target_os = "macos",
    target_os = "ios",
    target_os = "freebsd",
    target_os = "netbsd",
    target_os = "openbsd",
    target_os = "dragonfly"
))]
mod sys {
    use core::ffi::c_int;

    pub fn peer_cred(fd: c_int) -> std::io::Result<(u32, u32)> {
        let mut uid: libc::uid_t = 0;
        let mut gid: libc::gid_t = 0;
        // SAFETY: both out-parameters point at live, correctly typed locals.
        let rc = unsafe { libc::getpeereid(fd, &mut uid, &mut gid) };
        if rc == -1 {
            return Err(std::io::Error::last_os_error());
        }
        Ok((uid as u32, gid as u32))
    }
}

#[cfg(target_os = "linux")]
mod sys {
    use core::ffi::{c_int, c_void};

    /// `struct ucred` from <sys/socket.h>.
    #[repr(C)]
    struct UCred {
        pid: i32,
        uid: u32,
        gid: u32,
    }

    pub fn peer_cred(fd: c_int) -> std::io::Result<(u32, u32)> {
        let mut cred = UCred {
            pid: 0,
            uid: 0,
            gid: 0,
        };
        let mut len = std::mem::size_of::<UCred>() as libc::socklen_t;
        // SAFETY: getsockopt writes at most `len` bytes into `cred`, which is
        // exactly the size we pass, and `len` is a live local.
        let rc = unsafe {
            libc::getsockopt(
                fd,
                libc::SOL_SOCKET,
                libc::SO_PEERCRED,
                &mut cred as *mut UCred as *mut c_void,
                &mut len,
            )
        };
        if rc == -1 {
            return Err(std::io::Error::last_os_error());
        }
        if len as usize != std::mem::size_of::<UCred>() {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidData,
                "SO_PEERCRED returned an unexpected struct size",
            ));
        }
        Ok((cred.uid, cred.gid))
    }
}

#[cfg(all(
    unix,
    not(target_os = "nto"),
    not(target_os = "linux"),
    not(target_os = "macos"),
    not(target_os = "ios"),
    not(target_os = "freebsd"),
    not(target_os = "netbsd"),
    not(target_os = "openbsd"),
    not(target_os = "dragonfly")
))]
mod sys {
    use core::ffi::c_int;

    pub fn peer_cred(_fd: c_int) -> std::io::Result<(u32, u32)> {
        Err(super::unsupported())
    }
}

/* ------------------------------------------------------------------------- */
/* Hardware detection                                                        */
/* ------------------------------------------------------------------------- */

/// What the async layer needs to know about the machine.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HardwareInfo {
    /// Usable CPUs; always at least 1.
    pub cpu_count: usize,
    /// Human-readable CPU/machine name, `"unknown"` when undetectable.
    pub cpu_name: String,
    /// Target architecture, e.g. `"aarch64"`.
    pub arch: &'static str,
    /// Nominal CPU clock in MHz, 0 when unknown.
    pub cpu_mhz: u32,
    /// `ClockCycles()` frequency on QNX; 0 when unknown.
    pub tick_hz: u64,
}

/// Detects the hardware this process is running on.
#[cfg(target_os = "nto")]
pub fn hardware_info() -> HardwareInfo {
    nto_sys::info()
}

/// Detects the hardware this process is running on.
#[cfg(not(target_os = "nto"))]
pub fn hardware_info() -> HardwareInfo {
    let mut cpu_count = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(1);
    let mut cpu_name = String::from("unknown");
    let mut cpu_mhz = 0u32;

    if let Ok(text) = std::fs::read_to_string("/proc/cpuinfo") {
        let mut seen_count = 0usize;
        for line in text.lines() {
            let Some((key, value)) = line.split_once(':') else {
                continue;
            };
            let (key, value) = (key.trim(), value.trim());
            match key {
                "processor" => seen_count += 1,
                "model name" | "Processor" | "cpu model" | "Hardware" => {
                    if cpu_name == "unknown" {
                        cpu_name = value.to_string();
                    }
                }
                "cpu MHz" => {
                    if cpu_mhz == 0 {
                        if let Ok(mhz) = value.parse::<f64>() {
                            cpu_mhz = mhz.round() as u32;
                        }
                    }
                }
                _ => {}
            }
        }
        if seen_count > 0 {
            cpu_count = seen_count;
        }
    }

    HardwareInfo {
        cpu_count: cpu_count.max(1),
        cpu_name,
        arch: std::env::consts::ARCH,
        cpu_mhz,
        tick_hz: host_tick_hz(),
    }
}

#[cfg(all(unix, not(target_os = "nto")))]
fn host_tick_hz() -> u64 {
    // SAFETY: sysconf has no memory safety preconditions.
    let ticks = unsafe { libc::sysconf(libc::_SC_CLK_TCK) };
    if ticks > 0 {
        ticks as u64
    } else {
        0
    }
}

#[cfg(not(unix))]
fn host_tick_hz() -> u64 {
    0
}

#[cfg(target_os = "nto")]
mod nto_sys {
    use super::HardwareInfo;
    use core::ffi::c_char;

    extern "C" {
        // Provided by nto_syspage.c, which uses SYSPAGE_ENTRY().
        fn qp_nto_syspage_cpu_count() -> u32;
        fn qp_nto_syspage_cpu_name(buf: *mut c_char, cap: usize) -> isize;
        fn qp_nto_syspage_cpu_mhz() -> u32;
        fn qp_nto_syspage_cycles_per_sec() -> u64;
    }

    fn read_name() -> String {
        let mut buf = [0 as c_char; 128];
        // SAFETY: the buffer is valid for `buf.len()` bytes and the shim
        // always NUL-terminates within that capacity.
        let n = unsafe { qp_nto_syspage_cpu_name(buf.as_mut_ptr(), buf.len()) };
        if n <= 0 {
            return String::from("unknown");
        }
        let bytes: Vec<u8> = buf
            .iter()
            .take_while(|c| **c != 0)
            .map(|c| *c as u8)
            .collect();
        String::from_utf8_lossy(&bytes).into_owned()
    }

    pub fn info() -> HardwareInfo {
        // SAFETY: all four shim functions only read the system page.
        let cpu_count = unsafe { qp_nto_syspage_cpu_count() } as usize;
        HardwareInfo {
            cpu_count: cpu_count.max(1),
            cpu_name: read_name(),
            arch: std::env::consts::ARCH,
            cpu_mhz: unsafe { qp_nto_syspage_cpu_mhz() },
            tick_hz: unsafe { qp_nto_syspage_cycles_per_sec() },
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Async runtime sizing                                                      */
/* ------------------------------------------------------------------------- */

/// Shape of the async runtime, derived from [`HardwareInfo`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RuntimeConfig {
    /// Tokio worker threads.
    pub worker_threads: usize,
    /// Tokio blocking-pool threads.
    pub max_blocking_threads: usize,
    /// Every CPU the process may run on.
    pub cpu_ids: Vec<usize>,
}

/// Sizes an async runtime, keeping one core free for the real-time pipeline.
///
/// The sensor subscriber runs `SCHED_FIFO` at `QP_PRIO_SENSOR_SUB` and is
/// pinned to one CPU; reserving a core means a busy async runtime cannot
/// preempt it there.
pub fn runtime_config(hw: &HardwareInfo) -> RuntimeConfig {
    let workers = hw.cpu_count.saturating_sub(1).clamp(1, MAX_WORKER_THREADS);
    RuntimeConfig {
        worker_threads: workers,
        max_blocking_threads: workers * 4,
        cpu_ids: (0..hw.cpu_count).collect(),
    }
}

/// Builds a multi-threaded Tokio runtime sized by [`runtime_config`].
///
/// # Errors
/// Propagates the error from `tokio::runtime::Builder::build()`.
#[cfg(feature = "tokio-runtime")]
pub fn build_runtime() -> io::Result<tokio::runtime::Runtime> {
    build_runtime_with(&hardware_info())
}

/// [`build_runtime`] for explicit hardware, e.g. a value decoded elsewhere.
#[cfg(feature = "tokio-runtime")]
pub fn build_runtime_with(hw: &HardwareInfo) -> io::Result<tokio::runtime::Runtime> {
    let cfg = runtime_config(hw);
    tokio::runtime::Builder::new_multi_thread()
        .worker_threads(cfg.worker_threads)
        .max_blocking_threads(cfg.max_blocking_threads)
        .thread_name("qpulse-async")
        .enable_all()
        .build()
}

/* ------------------------------------------------------------------------- */

#[cfg(test)]
mod tests {
    use super::*;

    fn hw(cpus: usize) -> HardwareInfo {
        HardwareInfo {
            cpu_count: cpus,
            cpu_name: String::from("test"),
            arch: "aarch64",
            cpu_mhz: 1500,
            tick_hz: 0,
        }
    }

    #[test]
    fn runtime_config_reserves_one_core() {
        let cfg = runtime_config(&hw(4));
        assert_eq!(cfg.worker_threads, 3);
        assert_eq!(cfg.max_blocking_threads, 12);
        assert_eq!(cfg.cpu_ids, vec![0, 1, 2, 3]);
    }

    #[test]
    fn runtime_config_never_reaches_zero_workers() {
        assert_eq!(runtime_config(&hw(1)).worker_threads, 1);
        assert_eq!(runtime_config(&hw(2)).worker_threads, 1);
    }

    #[test]
    fn runtime_config_caps_workers() {
        let cfg = runtime_config(&hw(64));
        assert_eq!(cfg.worker_threads, MAX_WORKER_THREADS);
        assert_eq!(cfg.cpu_ids.len(), 64);
    }

    #[test]
    fn hardware_info_is_plausible() {
        let info = hardware_info();
        assert!(info.cpu_count >= 1);
        assert!(!info.cpu_name.is_empty());
        assert!(!info.arch.is_empty());
        assert!(runtime_config(&info).worker_threads >= 1);
    }

    #[test]
    fn qnx_target_string_is_the_aarch64_abi() {
        assert_eq!(QNX_TARGET, "aarch64-unknown-nto-qnx800");
    }

    #[cfg(unix)]
    #[test]
    fn peer_cred_rejects_a_non_socket() {
        let file = std::fs::File::open(std::env::current_exe().unwrap()).unwrap();
        assert!(peer_cred(&file).is_err());
    }
}
