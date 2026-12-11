// SPDX-License-Identifier: MIT
//! Integration tests for the nto_compat shim, run on the host.
//!
//! The peer-credential tests use a real connected socket pair, so they exercise
//! the actual `SO_PEERCRED` / `getpeereid()` call rather than a stub.

use nto_compat::*;

#[cfg(unix)]
#[test]
fn peer_cred_of_a_socket_pair_matches_this_process() {
    use std::os::unix::net::UnixStream;

    let (a, b) = UnixStream::pair().expect("socketpair");
    let cred_a = peer_cred(&a).expect("credentials for end a");
    let cred_b = peer_cred(&b).expect("credentials for end b");

    assert_eq!(cred_a, cred_b, "both ends belong to this process");
    // SAFETY: geteuid has no preconditions.
    let euid = unsafe { libc::geteuid() } as u32;
    assert_eq!(cred_a.uid, euid);
    assert_eq!(cred_b.uid, euid);
}

#[cfg(unix)]
#[test]
fn peer_cred_raw_matches_the_typed_call() {
    use std::os::fd::AsRawFd;
    use std::os::unix::net::UnixStream;

    let (a, _b) = UnixStream::pair().expect("socketpair");
    assert_eq!(peer_cred(&a).unwrap(), peer_cred_raw(a.as_raw_fd()).unwrap());
}

#[cfg(unix)]
#[test]
fn peer_cred_on_a_closed_socket_is_an_error() {
    use std::os::fd::AsRawFd;
    use std::os::unix::net::UnixStream;

    let (a, _b) = UnixStream::pair().expect("socketpair");
    let fd = a.as_raw_fd();
    drop(a);
    assert!(peer_cred_raw(fd).is_err());
}

#[test]
fn runtime_config_follows_the_detected_hardware() {
    let info = hardware_info();
    let cfg = runtime_config(&info);
    assert_eq!(cfg.cpu_ids.len(), info.cpu_count);
    assert!(cfg.worker_threads >= 1);
    assert!(cfg.worker_threads <= MAX_WORKER_THREADS);
    assert_eq!(cfg.max_blocking_threads, cfg.worker_threads * 4);
}

#[cfg(feature = "tokio-runtime")]
#[test]
fn builds_a_tokio_runtime_with_the_configured_worker_count() {
    let info = hardware_info();
    let expected = runtime_config(&info).worker_threads;

    let rt = build_runtime().expect("tokio runtime");
    assert_eq!(rt.metrics().num_workers(), expected);

    let value = rt.block_on(async { tokio::spawn(async { 21 * 2 }).await.unwrap() });
    assert_eq!(value, 42);
}
