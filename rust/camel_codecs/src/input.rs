// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use crate::{Error, Result};

/// A file or another seekable store of bytes.
pub trait Source: Send {
    fn size(&self) -> u64;

    /// Reads from `offset` into `out`; fewer bytes than asked only at the end. Returns `Error::Cancelled` once the
    /// reader is to give up, which every decoder passes on at once.
    fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize>;
}

// Each request to a NAS costs a round trip.
const REQUEST: usize = 32 * 1024;
const MOST_AHEAD: u64 = 16 * 1024 * 1024;

pub(crate) fn id3_length(tag: &[u8]) -> u64 {
    let size = tag[6..10]
        .iter()
        .fold(0, |size, byte| size << 7 | u64::from(byte & 0x7F));
    10 + size + if tag[5] & 0x10 != 0 { 10 } else { 0 }
}

/// A source read in order through a buffer.
pub struct Input {
    source: Box<dyn Source>,
    size: u64,
    position: u64,
    buffer: Vec<u8>,
    start: u64,
    filled: usize,
    /// The bytes the next read from the source asks for, once, where more than a request.
    ahead: usize,
    /// The buffer's length before a read ahead grew it.
    grown_from: Option<usize>,
    /// What a peek asks the source for at most, where not as much as the buffer holds.
    refill: Option<usize>,
}

impl Input {
    pub fn new(source: Box<dyn Source>) -> Self {
        let size = source.size();
        Self {
            source,
            size,
            position: 0,
            buffer: vec![0; REQUEST],
            start: 0,
            filled: 0,
            ahead: 0,
            grown_from: None,
            refill: None,
        }
    }

    pub fn size(&self) -> u64 {
        self.size
    }

    pub fn position(&self) -> u64 {
        self.position
    }

    /// Takes effect at the next read, so a seek that lands in the buffer costs nothing.
    pub fn seek(&mut self, position: u64) {
        self.position = position;
    }

    /// Makes the next read from the source one of at least `bytes`, so what plays first after an opening or a seek costs
    /// one round trip; later reads go back to a request.
    pub fn read_ahead(&mut self, bytes: usize) {
        self.ahead = bytes;
    }

    /// Makes a peek ask the source for `bytes` at a time, or what it wants where more, so that each read takes as long.
    pub fn refill_by(&mut self, bytes: usize) {
        self.refill = Some(bytes);
    }

    fn take_ahead(&mut self, buffered: u64) -> usize {
        let left = self.size.saturating_sub(self.position + buffered);
        std::mem::take(&mut self.ahead).min(left.min(MOST_AHEAD) as usize)
    }

    /// The bytes from the position on, at least one unless the file ended there. They stay unread until `consume`.
    pub fn fill(&mut self) -> Result<&[u8]> {
        if self.position >= self.size {
            return Ok(&[]);
        }
        let end = self.start + self.filled as u64;
        if self.position < self.start || self.position >= end {
            self.filled = 0;
            self.start = self.position;
            let length = REQUEST.max(self.take_ahead(0));
            if self.buffer.len() < length {
                self.buffer.resize(length, 0);
            }
            self.filled = self
                .source
                .read_at(self.position, &mut self.buffer[..length])?;
            if self.filled == 0 {
                return Err(Error::Io); // shorter than it said
            }
        }
        Ok(&self.buffer[(self.position - self.start) as usize..self.filled])
    }

    /// At least `wanted` bytes from the position on in one piece, fewer only where the file ends. They stay unread until
    /// `consume`.
    pub fn peek(&mut self, wanted: usize) -> Result<&[u8]> {
        let left = self.size.saturating_sub(self.position);
        let wanted = wanted.min(usize::try_from(left).unwrap_or(usize::MAX));
        if self.position < self.start || self.position > self.start + self.filled as u64 {
            self.filled = 0;
            self.start = self.position;
        }
        let at = (self.position - self.start) as usize;
        if self.filled - at >= wanted {
            return Ok(&self.buffer[at..self.filled]);
        }
        self.buffer.copy_within(at..self.filled, 0);
        self.start = self.position;
        self.filled -= at;
        if let Some(length) = self.grown_from.take() {
            self.buffer.truncate(length);
        }
        if self.buffer.len() < wanted.saturating_mul(2) {
            self.buffer.resize(wanted * 2, 0);
        }
        let ahead = self.take_ahead(self.filled as u64);
        if self.buffer.len() < self.filled + ahead {
            self.grown_from = Some(self.buffer.len());
            self.buffer.resize(self.filled + ahead, 0);
        }
        let end = match self.refill {
            Some(bytes) if ahead == 0 => (self.filled + bytes).max(wanted).min(self.buffer.len()),
            _ => self.buffer.len(),
        };
        while self.filled < wanted {
            let offset = self.start + self.filled as u64;
            let got = self
                .source
                .read_at(offset, &mut self.buffer[self.filled..end])?;
            if got == 0 {
                return Err(Error::Io); // shorter than it said
            }
            self.filled += got;
        }
        Ok(&self.buffer[..self.filled])
    }

    /// Moves behind the ID3v2 tags at the start: some taggers leave two in a row, and a tag may end in a 10-byte footer.
    pub fn skip_id3_tags(&mut self) -> Result<()> {
        self.position = 0;
        loop {
            let tag = self.peek(10)?;
            if tag.len() < 10 || !tag.starts_with(b"ID3") {
                return Ok(());
            }
            self.position += id3_length(tag);
        }
    }

    pub fn consume(&mut self, bytes: usize) {
        self.position += bytes as u64;
    }

    /// Reads until `out` is full or the file ends, and returns the bytes read.
    pub fn read(&mut self, out: &mut [u8]) -> Result<usize> {
        let mut done = 0;
        while done < out.len() {
            let available = self.fill()?;
            if available.is_empty() {
                break;
            }
            let count = available.len().min(out.len() - done);
            out[done..done + count].copy_from_slice(&available[..count]);
            self.consume(count);
            done += count;
        }
        Ok(done)
    }

    /// Fills `out`, or reports a file cut short.
    pub fn read_exact(&mut self, out: &mut [u8]) -> Result<()> {
        if self.read(out)? < out.len() {
            return Err(Error::Corrupt(c"the file ends early"));
        }
        Ok(())
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
    use std::sync::Arc;

    #[derive(Default)]
    pub(crate) struct Watch {
        pub reads: AtomicUsize,
        pub cancelled: AtomicBool,
    }

    struct Bytes(Vec<u8>, Arc<Watch>);

    impl Source for Bytes {
        fn size(&self) -> u64 {
            self.0.len() as u64
        }
        fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
            if self.1.cancelled.load(Ordering::Relaxed) {
                return Err(Error::Cancelled);
            }
            self.1.reads.fetch_add(1, Ordering::Relaxed);
            let rest = &self.0[self.0.len().min(offset as usize)..];
            let count = rest.len().min(out.len());
            out[..count].copy_from_slice(&rest[..count]);
            Ok(count)
        }
    }

    fn input(length: usize) -> (Input, Vec<u8>, Arc<Watch>) {
        let bytes: Vec<u8> = (0..length).map(|i| (i * 7 + i / 251) as u8).collect();
        let watch = Arc::new(Watch::default());
        let input = Input::new(Box::new(Bytes(bytes.clone(), watch.clone())));
        (input, bytes, watch)
    }

    #[test]
    fn reads_across_the_buffer_and_to_the_end() {
        let (mut input, bytes, watch) = input(REQUEST * 2 + 100);
        let mut out = vec![0; REQUEST + 50];
        assert_eq!(input.read(&mut out), Ok(out.len()));
        assert_eq!(out, bytes[..REQUEST + 50]);
        assert_eq!(watch.reads.load(Ordering::Relaxed), 2);
        assert_eq!(input.read(&mut out), Ok(REQUEST + 50));
        assert_eq!(out, bytes[REQUEST + 50..]);
        assert_eq!(input.read(&mut out), Ok(0));
        assert_eq!(
            input.read_exact(&mut out[..1]),
            Err(Error::Corrupt(c"the file ends early"))
        );
    }

    #[test]
    fn a_seek_in_the_buffer_reads_nothing_and_one_past_the_end_ends() {
        let (mut input, bytes, watch) = input(REQUEST * 3);
        let mut out = [0; 4];
        input.read_exact(&mut out).unwrap();
        input.seek(1000);
        input.read_exact(&mut out).unwrap();
        assert_eq!(out, bytes[1000..1004]);
        assert_eq!(watch.reads.load(Ordering::Relaxed), 1);
        input.seek(REQUEST as u64 * 2 + 5);
        input.read_exact(&mut out).unwrap();
        assert_eq!(out, bytes[REQUEST * 2 + 5..REQUEST * 2 + 9]);
        input.seek(u64::MAX);
        assert_eq!(input.read(&mut out), Ok(0));
    }

    #[test]
    fn a_peek_holds_what_was_asked_in_one_piece() {
        let (mut input, bytes, watch) = input(REQUEST * 2 + 100);
        assert_eq!(input.peek(10).unwrap(), &bytes[..REQUEST]);
        input.consume(REQUEST - 5);
        assert_eq!(input.peek(5).unwrap().len(), 5);
        assert_eq!(watch.reads.load(Ordering::Relaxed), 1);
        assert_eq!(input.peek(6).unwrap(), &bytes[REQUEST - 5..][..REQUEST]);
        assert_eq!(input.peek(usize::MAX).unwrap(), &bytes[REQUEST - 5..]);
        let mut out = [0; 3];
        input.read_exact(&mut out).unwrap();
        assert_eq!(out, bytes[REQUEST - 5..REQUEST - 2]);
        input.seek(bytes.len() as u64);
        assert!(input.peek(1).unwrap().is_empty());
    }

    #[test]
    fn a_read_ahead_is_one_read_and_the_next_is_a_request_again() {
        let (mut input, bytes, watch) = input(REQUEST * 8);
        input.read_ahead(REQUEST * 3);
        assert_eq!(input.peek(4).unwrap(), &bytes[..REQUEST * 3]);
        input.consume(REQUEST * 3);
        assert_eq!(input.peek(4).unwrap(), &bytes[REQUEST * 3..][..REQUEST]);
        input.read_ahead(REQUEST * 2);
        input.seek(REQUEST as u64 * 5);
        let mut out = vec![0; REQUEST * 2];
        input.read_exact(&mut out).unwrap();
        assert_eq!(out, bytes[REQUEST * 5..REQUEST * 7]);
        assert_eq!(watch.reads.load(Ordering::Relaxed), 3);
    }

    #[test]
    fn a_refill_asks_for_its_bytes_or_what_is_wanted() {
        let (mut input, bytes, watch) = input(REQUEST * 4);
        input.refill_by(1000);
        assert_eq!(input.peek(4).unwrap(), &bytes[..1000]);
        input.consume(1000);
        assert_eq!(input.peek(3000).unwrap(), &bytes[1000..4000]);
        input.read_ahead(REQUEST * 2);
        input.consume(3000);
        assert_eq!(input.peek(4).unwrap().len(), REQUEST * 2);
        assert_eq!(watch.reads.load(Ordering::Relaxed), 3);
    }

    #[test]
    fn a_cancelled_source_ends_the_read_and_a_later_one_goes_on() {
        let (mut input, bytes, watch) = input(REQUEST * 2);
        let mut out = vec![0; REQUEST];
        input.read_exact(&mut out).unwrap();
        watch.cancelled.store(true, Ordering::Relaxed);
        assert_eq!(input.read(&mut out), Err(Error::Cancelled));
        watch.cancelled.store(false, Ordering::Relaxed);
        input.read_exact(&mut out).unwrap();
        assert_eq!(out, bytes[REQUEST..]);
    }

    struct Largest(u64, Arc<AtomicUsize>);

    impl Source for Largest {
        fn size(&self) -> u64 {
            self.0
        }
        fn read_at(&mut self, offset: u64, out: &mut [u8]) -> Result<usize> {
            self.1.fetch_max(out.len(), Ordering::Relaxed);
            Ok(out.len().min((self.0 - offset) as usize))
        }
    }

    #[test]
    fn a_read_ahead_asks_for_no_more_than_the_file_holds_or_a_reader_needs() {
        for (size, most) in [(64 * 1024, 64 * 1024), (1 << 40, 16 << 20)] {
            for peeks in [true, false] {
                let largest = Arc::new(AtomicUsize::new(0));
                let mut input = Input::new(Box::new(Largest(size, largest.clone())));
                input.read_ahead(1 << 30);
                let got = if peeks { input.peek(10) } else { input.fill() };
                assert!(!got.unwrap().is_empty());
                assert!(largest.load(Ordering::Relaxed) <= most, "{size} {peeks}");
            }
        }
    }
}
