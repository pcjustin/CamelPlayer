// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

//! The sound track of an MP4 or QuickTime file, from Apple's "QuickTime File Format". Only the boxes a track needs are
//! read, wherever they stand in the file.

use crate::{Error, Input, Result};

const NO_SOUND: Error = Error::Corrupt(c"no whole sound track");

/// A box's payload.
#[derive(Debug, Clone, Copy)]
pub struct Span {
    pub start: u64,
    pub end: u64,
}

fn part<const N: usize>(bytes: &[u8], at: usize) -> [u8; N] {
    std::array::from_fn(|byte| bytes[at + byte])
}

/// The bytes at `offset`, `None` when the file ends before them.
pub fn at<const N: usize>(input: &mut Input, offset: u64) -> Result<Option<[u8; N]>> {
    let mut out = [0; N];
    input.seek(offset);
    Ok((input.read(&mut out)? == N).then_some(out))
}

/// The first box of `kind` in `within`.
pub fn find_box(input: &mut Input, within: Span, kind: &[u8; 4]) -> Result<Option<Span>> {
    let mut start = within.start;
    while within.end.saturating_sub(start) >= 8 {
        let Some(header) = at::<8>(input, start)? else {
            break;
        };
        let (size, header_size) = match u32::from_be_bytes(part(&header, 0)) {
            0 => (within.end - start, 8),
            1 => match at(input, start + 8)? {
                Some(size) => (u64::from_be_bytes(size), 16),
                None => break,
            },
            size => (u64::from(size), 8),
        };
        if size < header_size || size > within.end - start {
            break;
        }
        if header.ends_with(kind) {
            return Ok(Some(Span {
                start: start + header_size,
                end: start + size,
            }));
        }
        start += size;
    }
    Ok(None)
}

/// The box that `path` leads to, the first of each kind on the way.
pub fn find_path(input: &mut Input, mut within: Span, path: &[&[u8; 4]]) -> Result<Option<Span>> {
    for kind in path {
        match find_box(input, within, kind)? {
            Some(found) => within = found,
            None => return Ok(None),
        }
    }
    Ok(Some(within))
}

pub fn movie(input: &mut Input) -> Result<Option<Span>> {
    let whole = Span {
        start: 0,
        end: input.size(),
    };
    find_box(input, whole, b"moov")
}

/// The first sound track of a movie and the media in it.
pub fn sound_track(input: &mut Input, mut movie: Span) -> Result<Option<(Span, Span)>> {
    while let Some(track) = find_box(input, movie, b"trak")? {
        movie.start = track.end;
        let Some(media) = find_box(input, track, b"mdia")? else {
            continue;
        };
        let handler = match find_box(input, media, b"hdlr")? {
            Some(hdlr) => at::<12>(input, hdlr.start)?,
            None => None,
        };
        if handler.is_some_and(|handler| handler.ends_with(b"soun")) {
            return Ok(Some((track, media)));
        }
    }
    Ok(None)
}

/// The codec of a media's first sample description and the boxes in it; `None` for a damaged one.
pub fn sound_entry(input: &mut Input, media: Span) -> Result<Option<([u8; 4], Span)>> {
    let Some(descriptions) = find_path(input, media, &[b"minf", b"stbl", b"stsd"])? else {
        return Ok(None);
    };
    let start = descriptions.start + 8;
    let Some(entry) = at::<18>(input, start)? else {
        return Ok(None);
    };
    let size = u64::from(u32::from_be_bytes(part(&entry, 0)));
    // QuickTime's sound description versions 1 and 2 have more fixed fields before the child boxes.
    let fields = match u16::from_be_bytes(part(&entry, 16)) {
        1 => 52,
        2 => 72,
        _ => 36,
    };
    let end = start + size;
    if size < fields || end > descriptions.end {
        return Ok(None);
    }
    let children = Span {
        start: start + fields,
        end,
    };
    Ok(Some((part(&entry, 4), children)))
}

/// The one edit that plays, in frames of the sound.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Edit {
    pub start: u64,
    pub frames: u64,
    /// What `frames` may be off by, as it is told in the movie's time.
    pub step: u64,
}

/// A track's packets: where they are in the file and the frames each is to give.
#[derive(Debug, Default)]
pub struct Packets {
    sizes: Vec<u32>,
    /// The size of every packet when they are all alike.
    size: u32,
    count: u32,
    chunks: Vec<u64>,
    /// From a chunk, counted from 1, on: the packets in each.
    per_chunk: Vec<(u32, u32)>,
    /// Packets and the frames of each.
    frames: Vec<(u32, u32)>,
    next: Place,
}

/// A packet, its offset, and the packets that follow it in its chunk.
#[derive(Debug, Default, Clone, Copy)]
struct Place {
    packet: u32,
    offset: u64,
    behind: u32,
}

impl Packets {
    fn read(input: &mut Input, media: Span) -> Result<Self> {
        let table = find_path(input, media, &[b"minf", b"stbl"])?.ok_or(NO_SOUND)?;
        let frames = entries(input, table, b"stts", |&[a, b]| (a, b))?.ok_or(NO_SOUND)?;
        let per_chunk = entries(input, table, b"stsc", |&[first, packets, _]| {
            (first, packets)
        })?
        .ok_or(NO_SOUND)?;
        let chunks = match entries(input, table, b"stco", |&[offset]| u64::from(offset))? {
            Some(chunks) => chunks,
            None => entries(input, table, b"co64", |&[high, low]| {
                u64::from(high) << 32 | u64::from(low)
            })?
            .ok_or(NO_SOUND)?,
        };
        let sizes = find_box(input, table, b"stsz")?.ok_or(NO_SOUND)?;
        let head = at::<12>(input, sizes.start)?.ok_or(NO_SOUND)?;
        if head[8..] == [0; 4] {
            return Ok(Self::default());
        }
        let size = u32::from_be_bytes(part(&head, 4));
        let mut packets = Self {
            size,
            count: u32::from_be_bytes(part(&head, 8)),
            chunks,
            per_chunk,
            frames,
            ..Self::default()
        };
        if size == 0 {
            let room = sizes.end.saturating_sub(sizes.start + 12) / 4;
            if u64::from(packets.count) > room {
                return Err(NO_SOUND);
            }
            packets.sizes = words(input, packets.count, |&[size]| size)?;
        }

        let ordered = packets.per_chunk.windows(2).all(|two| two[0].0 < two[1].0);
        if !ordered || packets.per_chunk.first().is_none_or(|first| first.0 != 1) {
            return Err(NO_SOUND);
        }
        // Packets one of the tables does not know are not played.
        let timed: u64 = packets.frames.iter().map(|run| u64::from(run.0)).sum();
        let placed = packets.chunk_runs().fold(0u64, |sum, (_, chunks, each)| {
            sum.saturating_add(u64::from(chunks) * u64::from(each))
        });
        packets.count = u64::from(packets.count).min(timed).min(placed) as u32;
        Ok(packets)
    }

    fn read_fragments(input: &mut Input, movie: Span, track: Span) -> Result<Self> {
        let track_id = track_id(input, track)?.ok_or(NO_SOUND)?;
        let usual = usual_packet(input, movie, track_id)?.ok_or(NO_SOUND)?;
        let mut packets = Self::default();
        let mut sound = 0;
        let mut rest = Span {
            start: 0,
            end: input.size(),
        };
        while let Some(fragment) = find_box(input, rest, b"moof")? {
            rest.start = fragment.end;
            let mut data = fragment.start - 8;
            let mut inside = fragment;
            while let Some(part) = find_box(input, inside, b"traf")? {
                inside.start = part.end;
                let Some(header) = FragmentHeader::read(input, part, fragment, data, usual)? else {
                    return Err(NO_SOUND);
                };
                let wanted = header.track_id == track_id;
                let mut runs = part;
                data = header.base;
                while let Some(run) = find_box(input, runs, b"trun")? {
                    runs.start = run.end;
                    let left = input.size() - sound;
                    let run = Run::read(input, run, header.base, data, header.usual, left)?;
                    let bytes: u64 = run
                        .packets
                        .iter()
                        .map(|packet| u64::from(packet.size))
                        .sum();
                    data = run.start.saturating_add(bytes);
                    sound += bytes;
                    if sound > input.size() {
                        return Err(NO_SOUND);
                    }
                    if wanted {
                        packets.append(&run);
                    }
                }
            }
        }
        Ok(packets)
    }

    fn append(&mut self, run: &Run) {
        if run.packets.is_empty() {
            return;
        }
        let count = run.packets.len() as u32;
        self.chunks.push(run.start);
        if self.per_chunk.last().is_none_or(|last| last.1 != count) {
            self.per_chunk.push((self.chunks.len() as u32, count));
        }
        self.count += count;
        for packet in &run.packets {
            self.sizes.push(packet.size);
            match self.frames.last_mut() {
                Some((alike, frames)) if *frames == packet.frames => *alike += 1,
                _ => self.frames.push((1, packet.frames)),
            }
        }
    }

    pub fn count(&self) -> u32 {
        self.count
    }

    /// The first chunk of each run, counted from 0, its chunks, and the packets in each.
    fn chunk_runs(&self) -> impl Iterator<Item = (u32, u32, u32)> + '_ {
        let all = u32::try_from(self.chunks.len()).unwrap_or(u32::MAX);
        let ends = self.per_chunk.iter().skip(1).map(|next| next.0 - 1);
        self.per_chunk
            .iter()
            .zip(ends.chain([all]))
            .map(move |(&(first, each), end)| {
                let first = first - 1;
                (first, end.min(all).saturating_sub(first), each)
            })
    }

    /// The first packet, first frame, packets and frames of each of the runs alike in length.
    fn frame_runs(&self) -> impl Iterator<Item = (u32, u64, u32, u32)> + '_ {
        let (mut packet, mut frame) = (0, 0);
        self.frames.iter().map_while(move |&(packets, frames)| {
            let packets = packets.min(self.count - packet);
            let run = (packet, frame, packets, frames);
            packet += packets;
            frame += u64::from(packets) * u64::from(frames);
            (packets > 0 || packet < self.count).then_some(run)
        })
    }

    pub fn frames(&self) -> u64 {
        self.frame_runs()
            .map(|(_, _, packets, frames)| u64::from(packets) * u64::from(frames))
            .sum()
    }

    pub fn longest(&self) -> u32 {
        self.frame_runs().map(|run| run.3).max().unwrap_or(0)
    }

    pub fn frames_of(&self, packet: u32) -> u32 {
        self.frame_runs()
            .find(|run| packet - run.0 < run.2)
            .map_or(0, |run| run.3)
    }

    pub fn first_of(&self, packet: u32) -> u64 {
        self.frame_runs()
            .find(|run| packet - run.0 < run.2)
            .map_or(0, |run| {
                run.1 + u64::from(packet - run.0) * u64::from(run.3)
            })
    }

    /// The packet with a frame that the track has, and its first frame.
    pub fn packet_of(&self, frame: u64) -> (u32, u64) {
        self.frame_runs()
            .find(|run| frame - run.1 < u64::from(run.2) * u64::from(run.3))
            .map_or((self.count, frame), |(packet, first, _, frames)| {
                let into = (frame - first) / u64::from(frames);
                (packet + into as u32, first + into * u64::from(frames))
            })
    }

    fn size_of(&self, packet: u32) -> u32 {
        self.sizes
            .get(packet as usize)
            .copied()
            .unwrap_or(self.size)
    }

    /// The offset and the bytes of a packet that the track has.
    pub fn find(&mut self, packet: u32) -> (u64, u32) {
        let place = if packet == self.next.packet && self.next.offset > 0 {
            self.next
        } else {
            self.locate(packet)
        };
        let size = self.size_of(packet);
        self.next = match place.behind {
            0 => Place::default(),
            behind => Place {
                packet: packet + 1,
                offset: place.offset.saturating_add(size.into()),
                behind: behind - 1,
            },
        };
        (place.offset, size)
    }

    fn locate(&self, packet: u32) -> Place {
        let mut before = 0u64;
        for (first, chunks, each) in self.chunk_runs() {
            let into = u64::from(packet) - before;
            let packets = u64::from(chunks) * u64::from(each);
            if into >= packets {
                before += packets;
                continue;
            }
            let chunk = first + (into / u64::from(each)) as u32;
            let in_chunk = (into % u64::from(each)) as u32;
            let passed: u64 = (packet - in_chunk..packet)
                .map(|passed| u64::from(self.size_of(passed)))
                .sum();
            return Place {
                packet,
                offset: self.chunks[chunk as usize].saturating_add(passed),
                behind: each - 1 - in_chunk,
            };
        }
        Place::default()
    }
}

#[derive(Debug, Clone, Copy)]
struct UsualPacket {
    frames: u32,
    size: u32,
}

struct FragmentHeader {
    track_id: u32,
    base: u64,
    usual: UsualPacket,
}

impl FragmentHeader {
    fn read(
        input: &mut Input,
        within: Span,
        fragment: Span,
        behind: u64,
        usual: UsualPacket,
    ) -> Result<Option<Self>> {
        const BASE: u32 = 0x1;
        const DESCRIPTION: u32 = 0x2;
        const FRAMES: u32 = 0x8;
        const SIZE: u32 = 0x10;
        const FROM_FRAGMENT: u32 = 0x2_0000;
        let Some(header) = find_box(input, within, b"tfhd")? else {
            return Ok(None);
        };
        let mut fields = Fields::of(input, header);
        let (Some(flags), Some(track_id)) = (fields.next()?, fields.next()?) else {
            return Ok(None);
        };
        let mut base = if flags & FROM_FRAGMENT != 0 {
            fragment.start - 8
        } else {
            behind
        };
        let mut usual = usual;
        if flags & BASE != 0 {
            let (Some(high), Some(low)) = (fields.next()?, fields.next()?) else {
                return Ok(None);
            };
            base = u64::from(high) << 32 | u64::from(low);
        }
        if flags & DESCRIPTION != 0 {
            fields.next()?;
        }
        if flags & FRAMES != 0 {
            usual.frames = fields.next()?.unwrap_or(usual.frames);
        }
        if flags & SIZE != 0 {
            usual.size = fields.next()?.unwrap_or(usual.size);
        }
        Ok(Some(Self {
            track_id,
            base,
            usual,
        }))
    }
}

struct Run {
    start: u64,
    packets: Vec<UsualPacket>,
}

impl Run {
    fn read(
        input: &mut Input,
        within: Span,
        base: u64,
        behind: u64,
        usual: UsualPacket,
        most_bytes: u64,
    ) -> Result<Self> {
        const OFFSET: u32 = 0x1;
        const FIRST_FLAGS: u32 = 0x4;
        const FRAMES: u32 = 0x100;
        const SIZE: u32 = 0x200;
        const FLAGS: u32 = 0x400;
        const SHOWN: u32 = 0x800;
        let mut fields = Fields::of(input, within);
        let flags = fields.next()?.ok_or(NO_SOUND)?;
        let count = fields.next()?.ok_or(NO_SOUND)?;
        let start = if flags & OFFSET != 0 {
            let offset = fields.next()?.ok_or(NO_SOUND)?.cast_signed();
            base.checked_add_signed(offset.into()).ok_or(NO_SOUND)?
        } else {
            behind
        };
        if flags & FIRST_FLAGS != 0 {
            fields.next()?;
        }
        if flags & SIZE == 0
            && (usual.size == 0 || u64::from(count) > most_bytes / u64::from(usual.size))
        {
            return Err(NO_SOUND);
        }
        let mut packets = Vec::new();
        for _ in 0..count {
            let mut packet = usual;
            if flags & FRAMES != 0 {
                packet.frames = fields.next()?.ok_or(NO_SOUND)?;
            }
            if flags & SIZE != 0 {
                packet.size = fields.next()?.ok_or(NO_SOUND)?;
            }
            for unused in [FLAGS, SHOWN] {
                if flags & unused != 0 {
                    fields.next()?;
                }
            }
            packets.push(packet);
        }
        Ok(Self { start, packets })
    }
}

struct Fields<'a> {
    input: &'a mut Input,
    rest: Span,
}

impl<'a> Fields<'a> {
    fn of(input: &'a mut Input, rest: Span) -> Self {
        Self { input, rest }
    }

    fn next(&mut self) -> Result<Option<u32>> {
        if self.rest.end - self.rest.start < 4 {
            return Ok(None);
        }
        let field = at(self.input, self.rest.start)?.map(u32::from_be_bytes);
        self.rest.start += 4;
        Ok(field)
    }
}

fn track_id(input: &mut Input, track: Span) -> Result<Option<u32>> {
    let Some(header) = find_box(input, track, b"tkhd")? else {
        return Ok(None);
    };
    Ok(at::<24>(input, header.start)?
        .map(|head| u32::from_be_bytes(part(&head, if head[0] == 1 { 20 } else { 12 }))))
}

fn usual_packet(input: &mut Input, movie: Span, track_id: u32) -> Result<Option<UsualPacket>> {
    let Some(mut extends) = find_box(input, movie, b"mvex")? else {
        return Ok(None);
    };
    while let Some(track) = find_box(input, extends, b"trex")? {
        extends.start = track.end;
        let head = at::<20>(input, track.start)?;
        if let Some(head) = head.filter(|head| u32::from_be_bytes(part(head, 4)) == track_id) {
            return Ok(Some(UsualPacket {
                frames: u32::from_be_bytes(part(&head, 12)),
                size: u32::from_be_bytes(part(&head, 16)),
            }));
        }
    }
    Ok(None)
}

/// `count` entries of `N` numbers from the input's position on.
fn words<const N: usize, T>(
    input: &mut Input,
    count: u32,
    entry: impl Fn(&[u32; N]) -> T,
) -> Result<Vec<T>> {
    (0..count)
        .map(|_| {
            let mut numbers = [0; N];
            for number in &mut numbers {
                let mut bytes = [0; 4];
                input.read_exact(&mut bytes)?;
                *number = u32::from_be_bytes(bytes);
            }
            Ok(entry(&numbers))
        })
        .collect()
}

/// The entries of a table box, which its own length bounds.
fn entries<const N: usize, T>(
    input: &mut Input,
    within: Span,
    kind: &[u8; 4],
    entry: impl Fn(&[u32; N]) -> T,
) -> Result<Option<Vec<T>>> {
    let Some(table) = find_box(input, within, kind)? else {
        return Ok(None);
    };
    let head = at::<8>(input, table.start)?.ok_or(NO_SOUND)?;
    let count = u32::from_be_bytes(part(&head, 4));
    let room = table.end.saturating_sub(table.start + 8) / (4 * N as u64);
    if u64::from(count) > room {
        return Err(NO_SOUND);
    }
    words(input, count, entry).map(Some)
}

pub struct Track {
    /// The boxes in the sample description.
    pub description: Span,
    /// Packets' lengths are told in this part of a second.
    pub time_scale: u32,
    pub packets: Packets,
    pub edit: Option<Edit>,
}

impl Track {
    /// The first sound track, which must be of `codec`.
    pub fn open(input: &mut Input, codec: &[u8; 4]) -> Result<Self> {
        let movie = movie(input)?.ok_or(NO_SOUND)?;
        let (track, media) = sound_track(input, movie)?.ok_or(NO_SOUND)?;
        let (found, description) = sound_entry(input, media)?.ok_or(NO_SOUND)?;
        if found != *codec {
            return Err(Error::Unsupported(c"a sound track of another codec"));
        }
        let time_scale = time_scale(input, media, b"mdhd")?.ok_or(NO_SOUND)?;
        let mut packets = Packets::read(input, media)?;
        if packets.count == 0 {
            packets = Packets::read_fragments(input, movie, track)?;
        }
        Ok(Self {
            description,
            time_scale,
            edit: edit(input, movie, track, time_scale)?,
            packets,
        })
    }

    /// Counts in frames of `rate`, which a file may tell its times finer than.
    pub fn count_at(&mut self, rate: u32) -> Result<()> {
        let scale = u64::from(std::mem::replace(&mut self.time_scale, rate));
        if scale == u64::from(rate) {
            return Ok(());
        }
        for (_, frames) in &mut self.packets.frames {
            let ticks = u64::from(*frames) * u64::from(rate);
            *frames = u32::try_from(ticks / scale)
                .ok()
                .filter(|_| ticks.is_multiple_of(scale))
                .ok_or(Error::Unsupported(c"a packet of no whole number of frames"))?;
        }
        if let Some(edit) = &mut self.edit {
            let frames = |ticks| u128::from(ticks) * u128::from(rate) / u128::from(scale);
            edit.start = frames(edit.start).try_into().unwrap_or(u64::MAX);
            edit.frames = frames(edit.frames).try_into().unwrap_or(u64::MAX);
            edit.step = frames(edit.step) as u64 + 1;
        }
        Ok(())
    }
}

/// The time scale of an mvhd or mdhd box; the 64-bit form has wider dates before it.
fn time_scale(input: &mut Input, within: Span, kind: &[u8; 4]) -> Result<Option<u32>> {
    let Some(header) = find_box(input, within, kind)? else {
        return Ok(None);
    };
    Ok(at::<24>(input, header.start)?
        .map(|head| u32::from_be_bytes(part(&head, if head[0] == 1 { 20 } else { 12 })))
        .filter(|&scale| scale > 0))
}

/// The track's edit if it has one alone; several, or one that cannot be, are passed over.
fn edit(input: &mut Input, movie: Span, track: Span, sound_scale: u32) -> Result<Option<Edit>> {
    let Some(list) = find_path(input, track, &[b"edts", b"elst"])? else {
        return Ok(None);
    };
    let (Some(head), Some(movie_scale)) = (
        at::<8>(input, list.start)?,
        time_scale(input, movie, b"mvhd")?,
    ) else {
        return Ok(None);
    };
    let wide = head[0] == 1;
    let room = list.end.saturating_sub(list.start + 8) / if wide { 20 } else { 12 };
    let count = u64::from(u32::from_be_bytes(part(&head, 4))).min(room) as u32;
    input.seek(list.start + 8);
    let edits = if wide {
        words(input, count, |&[a, b, c, d, _]| {
            let whole = |high, low| u64::from(high) << 32 | u64::from(low);
            (whole(a, b), whole(c, d) as i64)
        })?
    } else {
        words(input, count, |&[duration, start, _]| {
            (duration.into(), i64::from(start as i32))
        })?
    };
    let mut found = None;
    for (duration, start) in edits {
        if start == -1 {
            continue; // silence before the sound, which is not played
        }
        let frames = u128::from(duration) * u128::from(sound_scale) / u128::from(movie_scale);
        let (Ok(start), Ok(frames), None) = (u64::try_from(start), u64::try_from(frames), found)
        else {
            return Ok(None);
        };
        found = Some(Edit {
            start,
            frames,
            step: u64::from(sound_scale / movie_scale) + 1,
        });
    }
    Ok(found)
}

#[cfg(test)]
pub mod tests;
