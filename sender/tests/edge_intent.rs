//! Integration test for the target -> ESP host-switch intent.
//!
//! No ESP hardware is needed: a local UDP socket plays the controller and the
//! target sends the same signed datagram it would send to the ESP's LAN address.
//! The HMAC is recomputed independently to ensure the wire format stays in
//! sync with the firmware (`esp/src/core/wh_switch.c`).

use std::net::UdpSocket;
use std::time::Duration;

use hmac::{Hmac, Mac};
use sha2::Sha256;
use wifihid_sender::target::{self, switch_intent};

type HmacSha256 = Hmac<Sha256>;

fn hmac_sha256(key: &[u8], data: &[u8]) -> [u8; 32] {
    let mut mac = <HmacSha256 as Mac>::new_from_slice(key).expect("HMAC accepts any key length");
    mac.update(data);
    let out = mac.finalize().into_bytes();
    let mut result = [0u8; 32];
    result.copy_from_slice(&out);
    result
}

#[test]
fn target_sends_a_signed_switch_intent_to_the_client_peer() {
    // If a real ESP/test listener already owns 37653, skip instead of failing
    // the build machine's network state.
    let listener = match UdpSocket::bind(("127.0.0.1", switch_intent::PORT)) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("[test] SKIP: UDP {} unavailable: {e}", switch_intent::PORT);
            return;
        }
    };
    listener
        .set_read_timeout(Some(Duration::from_secs(2)))
        .expect("set read timeout");

    let mut psk = [0u8; 32];
    for (i, b) in psk.iter_mut().enumerate() {
        *b = i as u8;
    }
    let shared = target::TargetShared::new(target::initial_status(
        "TEST-PC",
        37650,
        &psk,
        Some("127.0.0.1".into()),
        false,
    ));
    // The PC target learns the controller address from the accepted session.
    shared.session_begin("127.0.0.1:4444");

    assert!(
        shared.request_host_switch(1, true),
        "switch intent should be sent to the connected peer"
    );

    let mut buf = [0u8; 128];
    let (n, _from) = listener
        .recv_from(&mut buf)
        .expect("target did not send the UDP switch intent");
    assert_eq!(n, switch_intent::DGRAM_LEN, "intent datagram length");
    assert_eq!(&buf[..3], &[0x57, 0x53, switch_intent::VERSION]);
    assert_eq!(buf[3], 1, "next delta");

    let ts = u64::from_le_bytes(buf[4..12].try_into().unwrap());
    let expected = hmac_sha256(&psk, &buf[..switch_intent::HEADER_LEN]);
    assert_eq!(
        &buf[switch_intent::HEADER_LEN..n],
        &expected,
        "HMAC over magic/version/delta/timestamp"
    );

    // Rebuild with the observed timestamp and compare the whole datagram with
    // the public builder (guards future format edits).
    let rebuilt = switch_intent::build(&psk, ts, 1).expect("valid delta");
    assert_eq!(&rebuilt[..], &buf[..switch_intent::DGRAM_LEN]);
}
