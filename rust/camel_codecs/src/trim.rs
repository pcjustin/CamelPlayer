// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use crate::{Error, Result, Stream, StreamInfo};

/// A stream without the frames its encoder added: frame 0 is the first after `delay`, and it ends after `frames`.
pub struct Trimmed<S> {
    inner: S,
    info: StreamInfo,
    delay: u64,
    position: u64,
}

impl<S: Stream> Trimmed<S> {
    /// `frames` is the length left, `None` for all that follows the delay.
    pub fn new(mut inner: S, delay: u64, frames: Option<u64>) -> Result<Self> {
        let mut info = inner.info().clone();
        let rest = info.frames.map(|all| all.saturating_sub(delay));
        info.frames = match (frames, rest) {
            (Some(wanted), Some(rest)) => Some(wanted.min(rest)),
            (wanted, rest) => wanted.or(rest),
        };
        if delay > 0 {
            inner.seek(delay)?;
        }
        Ok(Self {
            inner,
            info,
            delay,
            position: 0,
        })
    }

    fn wanted(&self, samples: usize) -> usize {
        let left = self.info.frames.map_or(u64::MAX, |all| all - self.position);
        let channels = self.info.channels as usize;
        (samples / channels).min(usize::try_from(left).unwrap_or(usize::MAX)) * channels
    }
}

impl<S: Stream> Stream for Trimmed<S> {
    fn info(&self) -> &StreamInfo {
        &self.info
    }

    fn read(&mut self, out: &mut [i32]) -> Result<usize> {
        let wanted = self.wanted(out.len());
        if wanted == 0 {
            return Ok(0);
        }
        let frames = self.inner.read(&mut out[..wanted])?;
        self.position += frames as u64;
        Ok(frames)
    }

    fn read_float(&mut self, out: &mut [f32]) -> Result<usize> {
        let wanted = self.wanted(out.len());
        if wanted == 0 {
            return Ok(0);
        }
        let frames = self.inner.read_float(&mut out[..wanted])?;
        self.position += frames as u64;
        Ok(frames)
    }

    fn seek(&mut self, frame: u64) -> Result<()> {
        if self.info.frames.is_some_and(|all| frame >= all) {
            return Err(Error::PastEnd);
        }
        self.inner.seek(self.delay + frame)?;
        self.position = frame;
        Ok(())
    }

    fn damage(&self) -> Vec<u64> {
        let mut damage: Vec<u64> = self
            .inner
            .damage()
            .iter()
            .map(|&at| at.saturating_sub(self.delay))
            .collect();
        damage.dedup();
        damage
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::Encoding;

    // Stereo whose frame n is (n, -n), read 100 frames at most at a time.
    struct Counting(StreamInfo, u64);

    impl Stream for Counting {
        fn info(&self) -> &StreamInfo {
            &self.0
        }
        fn read(&mut self, out: &mut [i32]) -> Result<usize> {
            let frames = (out.len() / 2).min(100).min((1000 - self.1) as usize);
            for frame in out[..frames * 2].as_chunks_mut::<2>().0 {
                frame[0] = self.1 as i32;
                frame[1] = -(self.1 as i32);
                self.1 += 1;
            }
            Ok(frames)
        }
        fn seek(&mut self, frame: u64) -> Result<()> {
            self.1 = frame;
            Ok(())
        }
    }

    fn counting(frames: Option<u64>) -> Counting {
        let info = StreamInfo {
            sample_rate: 44100,
            channels: 2,
            bits_per_sample: 16,
            encoding: Encoding::Integer,
            frames,
            channel_mask: 0,
            md5: None,
        };
        Counting(info, 0)
    }

    fn firsts(stream: &mut impl Stream) -> Vec<i32> {
        let mut out = [0; 2 * 64];
        let mut all = Vec::new();
        loop {
            let frames = stream.read(&mut out).unwrap();
            if frames == 0 {
                return all;
            }
            all.extend(out[..frames * 2].iter().step_by(2));
        }
    }

    #[test]
    fn plays_only_what_lies_between_delay_and_padding() {
        let mut stream = Trimmed::new(counting(Some(1000)), 300, Some(500)).unwrap();
        assert_eq!(stream.info().frames, Some(500));
        assert_eq!(firsts(&mut stream), (300..800).collect::<Vec<_>>());
        stream.seek(499).unwrap();
        assert_eq!(firsts(&mut stream), [799]);
        assert_eq!(stream.seek(500), Err(Error::PastEnd));
    }

    #[test]
    fn a_trim_longer_than_the_stream_is_cut_to_it() {
        let mut stream = Trimmed::new(counting(Some(1000)), 900, Some(500)).unwrap();
        assert_eq!(stream.info().frames, Some(100));
        assert_eq!(firsts(&mut stream).len(), 100);
        let mut nothing = Trimmed::new(counting(Some(1000)), 2000, None).unwrap();
        assert_eq!(nothing.info().frames, Some(0));
        assert!(firsts(&mut nothing).is_empty());
    }

    #[test]
    fn a_stream_of_unknown_length_plays_to_its_end() {
        let mut stream = Trimmed::new(counting(None), 10, None).unwrap();
        assert_eq!(stream.info().frames, None);
        assert_eq!(firsts(&mut stream), (10..1000).collect::<Vec<_>>());
    }
}
