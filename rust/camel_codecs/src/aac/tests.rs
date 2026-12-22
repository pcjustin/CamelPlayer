// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use super::*;
use crate::mp4::tests::Bytes;

const MOVIE: &[u8] = include_bytes!("../../../../tests/fixtures/aac.m4a");
const ADTS: &[u8] = include_bytes!("../../../../tests/fixtures/aac.aac");
const PACKETS: usize = 131;

fn open(file: &[u8]) -> Result<AacPackets> {
    AacPackets::open(Box::new(Bytes(file.to_vec())))
}

fn all(packets: &mut AacPackets) -> Vec<Vec<u8>> {
    (0..)
        .map(|packet| {
            let mut out = vec![0; 8192];
            let size = packets.read(packet, &mut out).unwrap();
            out.truncate(size);
            out
        })
        .take_while(|packet| !packet.is_empty())
        .collect()
}

fn starts() -> Vec<usize> {
    let mut at = 0;
    let mut found = Vec::new();
    while let Some(head) = ADTS.get(at..at + 7) {
        found.push(at);
        at +=
            usize::from(head[3] & 3) << 11 | usize::from(head[4]) << 3 | usize::from(head[5] >> 5);
    }
    found
}

#[test]
fn both_containers_give_the_packets_and_their_length() {
    for file in [MOVIE, ADTS] {
        let mut packets = open(file).unwrap();
        assert_eq!((packets.sample_rate(), packets.channels()), (44_100, 2));
        assert_eq!(packets.config()[..2], [0x12, 0x10]);
        let estimate = packets.estimated_frames();
        assert!(estimate.abs_diff(134_144) < 13_000, "{estimate}");
        assert_eq!(all(&mut packets).len(), PACKETS);
        assert!(packets.frames().is_some_and(|frames| frames <= 134_144));
        assert!(packets.frames().is_some_and(|frames| frames > 133_120));
    }
}

#[test]
fn a_packet_is_the_same_out_of_order() {
    let wanted = all(&mut open(ADTS).unwrap());
    let mut packets = open(ADTS).unwrap();
    let mut out = [0; 8192];
    for packet in [100, 3, 130, 0, 99] {
        let size = packets.read(packet, &mut out).unwrap();
        assert_eq!(out[..size], wanted[packet as usize]);
    }
    assert_eq!(packets.read(131, &mut out), Ok(0));
    assert_eq!(packets.read(u32::MAX, &mut out), Ok(0));
}

#[test]
fn tags_and_damage_between_adts_frames_are_passed_over() {
    let wanted = all(&mut open(ADTS).unwrap());
    let tag = [b"ID3\x04\0\0\0\0\0\x05".as_slice(), &[0; 5]].concat();
    assert_eq!(all(&mut open(&[&tag, ADTS].concat()).unwrap()), wanted);
    let end = [ADTS, b"TAG", &[0; 125]].concat();
    assert_eq!(all(&mut open(&end).unwrap()), wanted);
    let at = starts()[40];
    let noise = [&ADTS[..at], &[0xFF; 100], &ADTS[at..]].concat();
    assert_eq!(all(&mut open(&noise).unwrap()), wanted);
    let mut broken = ADTS.to_vec();
    broken[at] = 0;
    let mut without = wanted.clone();
    without.remove(40);
    assert_eq!(all(&mut open(&broken).unwrap()), without);
}

#[test]
fn a_file_cut_short_ends_or_fails_without_a_panic() {
    let mut packets = open(&ADTS[..starts()[50] + 20]).unwrap();
    assert_eq!(all(&mut packets).len(), 50);
    for length in 0..64 {
        let _ = open(&ADTS[..length]);
        let _ = open(&MOVIE[..length]);
    }
}

#[test]
fn a_configuration_tells_rate_and_channels() {
    assert_eq!(read_config(&[0x12, 0x10]), Ok((44_100, 2)));
    assert_eq!(read_config(&[0x11, 0xB0]), Ok((48_000, 6)));
    assert_eq!(
        read_config(&[0x17, 0x80, 0x5D, 0xC0, 0x10]),
        Ok((48_000, 2))
    );
    assert!(read_config(&[0x12, 0x00]).is_err());
    assert!(read_config(&[0x12, 0x14]).is_err());
    assert!(read_config(&[0x16, 0x90]).is_err());
    assert!(read_config(&[]).is_err());
}
