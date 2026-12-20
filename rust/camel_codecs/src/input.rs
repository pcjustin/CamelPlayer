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
const REQUEST: usize = 64 * 1024;

/// A source read in order through a buffer.
pub struct Input {
    source: Box<dyn Source>,
    size: u64,
    position: u64,
    buffer: Vec<u8>,
    start: u64,
    filled: usize,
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

    /// The bytes from the position on, at least one unless the file ended there. They stay unread until `consume`.
    pub fn fill(&mut self) -> Result<&[u8]> {
        if self.position >= self.size {
            return Ok(&[]);
        }
        let end = self.start + self.filled as u64;
        if self.position < self.start || self.position >= end {
            self.filled = 0;
            self.start = self.position;
            self.filled = self.source.read_at(self.position, &mut self.buffer)?;
            if self.filled == 0 {
                return Err(Error::Io); // shorter than it said
            }
        }
        Ok(&self.buffer[(self.position - self.start) as usize..self.filled])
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
}
