// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

pub trait Sum: Copy + Default {
    fn plus(self, sample: i32, coefficient: i32) -> Self;
    fn shifted(self, shift: u32) -> i32;
}

impl Sum for i32 {
    #[inline(always)]
    fn plus(self, sample: i32, coefficient: i32) -> Self {
        self.wrapping_add(sample.wrapping_mul(coefficient))
    }
    #[inline(always)]
    fn shifted(self, shift: u32) -> i32 {
        self >> shift
    }
}

impl Sum for i64 {
    #[inline(always)]
    fn plus(self, sample: i32, coefficient: i32) -> Self {
        self.wrapping_add(i64::from(sample) * i64::from(coefficient))
    }
    #[inline(always)]
    fn shifted(self, shift: u32) -> i32 {
        (self >> shift) as i32
    }
}

pub trait Lanes: Copy {
    type Sum: Sum;
    type Row: Copy;
    fn none() -> Self;
    fn row(coefficients: [i32; 4]) -> Self::Row;
    fn add(self, sample: i32, row: Self::Row) -> Self;
    fn lanes(self) -> [Self::Sum; 4];
}

impl<S: Sum> Lanes for [S; 4] {
    type Sum = S;
    type Row = [i32; 4];
    #[inline(always)]
    fn none() -> Self {
        [S::default(); 4]
    }
    #[inline(always)]
    fn row(coefficients: [i32; 4]) -> Self::Row {
        coefficients
    }
    #[inline(always)]
    fn add(self, sample: i32, row: Self::Row) -> Self {
        std::array::from_fn(|at| self[at].plus(sample, row[at]))
    }
    #[inline(always)]
    fn lanes(self) -> [S; 4] {
        self
    }
}

#[cfg(all(target_arch = "aarch64", not(miri)))]
pub mod neon {
    use super::Lanes;
    use std::arch::aarch64::*;
    use std::mem::transmute;

    #[inline(always)]
    pub fn shuffle(bytes: &[u8; 16], places: &[u8; 16]) -> [i32; 4] {
        unsafe {
            let shuffled = vqtbl1q_u8(vld1q_u8(bytes.as_ptr()), vld1q_u8(places.as_ptr()));
            transmute::<uint8x16_t, [i32; 4]>(shuffled)
        }
    }

    pub const ADAPTED_AT_ONCE: usize = 16;
    const SUMS: usize = 16;

    #[inline(always)]
    pub fn adapt<const N: usize>(
        weights: &mut [i16; N],
        samples: &[i16; N],
        steps: &[i16; N],
        input: i32,
    ) -> i32 {
        assert!(N.is_multiple_of(ADAPTED_AT_ONCE));
        let (weights, samples, steps) = (weights.as_mut_ptr(), samples.as_ptr(), steps.as_ptr());
        unsafe {
            let sign = vdupq_n_s16(input.signum() as i16);
            let mut sums = [vdupq_n_s32(0); SUMS];
            let eight = |sums: &mut [int32x4_t; SUMS], sum: usize, at: usize| {
                let weight = vld1q_s16(weights.add(at));
                let sample = vld1q_s16(samples.add(at));
                let step = vld1q_s16(steps.add(at));
                sums[sum] = vmlal_s16(sums[sum], vget_low_s16(weight), vget_low_s16(sample));
                sums[sum + 1] = vmlal_high_s16(sums[sum + 1], weight, sample);
                vst1q_s16(weights.add(at), vmlaq_s16(weight, step, sign));
            };
            let whole = N / (4 * SUMS) * (4 * SUMS);
            for at in (0..whole).step_by(4 * SUMS) {
                eight(&mut sums, 0, at);
                eight(&mut sums, 2, at + 8);
                eight(&mut sums, 4, at + 16);
                eight(&mut sums, 6, at + 24);
                eight(&mut sums, 8, at + 32);
                eight(&mut sums, 10, at + 40);
                eight(&mut sums, 12, at + 48);
                eight(&mut sums, 14, at + 56);
            }
            for at in (whole..N).step_by(ADAPTED_AT_ONCE) {
                eight(&mut sums, 0, at);
                eight(&mut sums, 2, at + 8);
            }
            let [a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p] = sums;
            let add = |a, b| vaddq_s32(a, b);
            let halves = [add(add(a, b), add(c, d)), add(add(e, f), add(g, h))];
            let others = [add(add(i, j), add(k, l)), add(add(m, n), add(o, p))];
            vaddvq_s32(add(add(halves[0], halves[1]), add(others[0], others[1])))
        }
    }

    #[target_feature(enable = "neon,aes")]
    pub unsafe fn folded<'a>(
        first: &[u8; 16],
        more: &'a [u8],
        keys: [u64; 2],
    ) -> ([u8; 16], &'a [u8]) {
        let (chunks, rest) = more.as_chunks::<16>();
        let ordered = |chunk: &[u8; 16]| {
            let turned = vrev64q_u8(vld1q_u8(chunk.as_ptr()));
            vextq_u8(turned, turned, 8)
        };
        let keys = vreinterpretq_p64_u64(vld1q_u64(keys.as_ptr()));
        let sum = chunks.iter().fold(ordered(first), |sum, chunk| {
            let sum = vreinterpretq_p64_u8(sum);
            let near = vmull_p64(vgetq_lane_p64(sum, 0), vgetq_lane_p64(keys, 0));
            let far = vmull_high_p64(sum, keys);
            let both = veorq_u8(vreinterpretq_u8_p128(near), vreinterpretq_u8_p128(far));
            veorq_u8(both, ordered(chunk))
        });
        let mut bytes = [0; 16];
        vst1q_u8(
            bytes.as_mut_ptr(),
            ordered(&transmute::<uint8x16_t, [u8; 16]>(sum)),
        );
        (bytes, rest)
    }

    #[target_feature(enable = "crc")]
    pub unsafe fn crc32_of_16(crc: u32, samples: &[i16]) -> u32 {
        let (fours, rest) = samples.as_chunks::<4>();
        let crc = fours.iter().fold(crc, |crc, four| {
            let [a, b, c, d] = four.map(|sample| u64::from(sample as u16));
            __crc32d(crc, a | b << 16 | c << 32 | d << 48)
        });
        rest.iter()
            .fold(crc, |crc, &sample| __crc32h(crc, sample as u16))
    }

    #[target_feature(enable = "crc")]
    pub unsafe fn crc32_of_24(crc: u32, samples: &[i32]) -> u32 {
        let (eights, rest) = samples.as_chunks::<8>();
        let crc = eights.iter().fold(crc, |crc, eight| {
            let [a, b, c, d, e, f, g, h] = eight.map(|sample| u64::from(sample as u32 & 0xFF_FFFF));
            let crc = __crc32d(crc, a | b << 24 | c << 48);
            let crc = __crc32d(crc, c >> 16 | d << 8 | e << 32 | f << 56);
            __crc32d(crc, f >> 8 | g << 16 | h << 40)
        });
        rest.iter().fold(crc, |crc, &sample| {
            __crc32b(__crc32h(crc, sample as u16), (sample >> 16) as u8)
        })
    }

    #[derive(Clone, Copy)]
    pub struct Narrow4(int32x4_t);

    impl Lanes for Narrow4 {
        type Sum = i32;
        type Row = int32x4_t;
        #[inline(always)]
        fn none() -> Self {
            Self(unsafe { vdupq_n_s32(0) })
        }
        #[inline(always)]
        fn row(coefficients: [i32; 4]) -> Self::Row {
            unsafe { transmute::<[i32; 4], int32x4_t>(coefficients) }
        }
        #[inline(always)]
        fn add(self, sample: i32, row: Self::Row) -> Self {
            Self(unsafe { vmlaq_n_s32(self.0, row, sample) })
        }
        #[inline(always)]
        fn lanes(self) -> [i32; 4] {
            unsafe { transmute::<int32x4_t, [i32; 4]>(self.0) }
        }
    }

    #[derive(Clone, Copy)]
    pub struct Wide4(int64x2_t, int64x2_t);

    impl Lanes for Wide4 {
        type Sum = i64;
        type Row = int32x4_t;
        #[inline(always)]
        fn none() -> Self {
            unsafe { Self(vdupq_n_s64(0), vdupq_n_s64(0)) }
        }
        #[inline(always)]
        fn row(coefficients: [i32; 4]) -> Self::Row {
            Narrow4::row(coefficients)
        }
        #[inline(always)]
        fn add(self, sample: i32, row: Self::Row) -> Self {
            unsafe {
                let sample = vdupq_n_s32(sample);
                Self(
                    vmlal_s32(self.0, vget_low_s32(row), vget_low_s32(sample)),
                    vmlal_high_s32(self.1, row, sample),
                )
            }
        }
        #[inline(always)]
        fn lanes(self) -> [i64; 4] {
            unsafe { transmute::<[int64x2_t; 2], [i64; 4]>([self.0, self.1]) }
        }
    }
}

#[cfg(all(target_arch = "x86_64", not(miri)))]
pub mod avx2 {
    use super::Lanes;
    use std::arch::x86_64::*;
    use std::mem::transmute;

    #[target_feature(enable = "pclmulqdq,ssse3")]
    pub unsafe fn folded<'a>(
        first: &[u8; 16],
        more: &'a [u8],
        keys: [u64; 2],
    ) -> ([u8; 16], &'a [u8]) {
        let (chunks, rest) = more.as_chunks::<16>();
        let turn = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
        let ordered =
            |chunk: &[u8; 16]| _mm_shuffle_epi8(_mm_loadu_si128(chunk.as_ptr().cast()), turn);
        let keys = _mm_loadu_si128(keys.as_ptr().cast());
        let sum = chunks.iter().fold(ordered(first), |sum, chunk| {
            let near = _mm_clmulepi64_si128::<0x00>(sum, keys);
            let far = _mm_clmulepi64_si128::<0x11>(sum, keys);
            _mm_xor_si128(_mm_xor_si128(near, far), ordered(chunk))
        });
        let mut bytes = [0; 16];
        _mm_storeu_si128(bytes.as_mut_ptr().cast(), _mm_shuffle_epi8(sum, turn));
        (bytes, rest)
    }

    #[target_feature(enable = "avx2")]
    pub unsafe fn predict<E>(
        predictor: &crate::Predictor,
        samples: &mut [i32],
        fill: impl FnMut(&mut [i32]) -> Result<(), E>,
    ) -> Result<(), E> {
        crate::by_order::<Narrow4, Wide4, E>(predictor, samples, fill)
    }

    pub const ADAPTED_AT_ONCE: usize = 16;

    #[target_feature(enable = "avx2")]
    pub unsafe fn adapt<const N: usize>(
        weights: &mut [i16; N],
        samples: &[i16; N],
        steps: &[i16; N],
        input: i32,
    ) -> i32 {
        let sign = _mm256_set1_epi16(input.signum() as i16);
        let mut sums = _mm256_setzero_si256();
        let blocks = weights.as_chunks_mut::<ADAPTED_AT_ONCE>().0;
        let others = samples
            .as_chunks::<ADAPTED_AT_ONCE>()
            .0
            .iter()
            .zip(steps.as_chunks::<ADAPTED_AT_ONCE>().0);
        for (weight, (sample, step)) in blocks.iter_mut().zip(others) {
            let load =
                |from: &[i16; ADAPTED_AT_ONCE]| unsafe { _mm256_loadu_si256(from.as_ptr().cast()) };
            let old = load(weight);
            sums = _mm256_add_epi32(sums, _mm256_madd_epi16(old, load(sample)));
            let moved = _mm256_add_epi16(old, _mm256_sign_epi16(load(step), sign));
            unsafe { _mm256_storeu_si256(weight.as_mut_ptr().cast(), moved) };
        }
        let halves = _mm_add_epi32(
            _mm256_castsi256_si128(sums),
            _mm256_extracti128_si256::<1>(sums),
        );
        let lanes = unsafe { transmute::<__m128i, [i32; 4]>(halves) };
        lanes.into_iter().fold(0, i32::wrapping_add)
    }

    #[target_feature(enable = "avx2")]
    pub unsafe fn widen<const BIG: bool>(bytes: &[u8], out: &mut [i32]) {
        crate::in_fours::<BIG>(bytes, out, |bytes, places| {
            let load = |from: &[u8; 16]| unsafe { _mm_loadu_si128(from.as_ptr().cast()) };
            let shuffled = _mm_shuffle_epi8(load(bytes), load(places));
            unsafe { transmute::<__m128i, [i32; 4]>(shuffled) }
        });
    }

    #[derive(Clone, Copy)]
    struct Narrow4(__m128i);

    impl Lanes for Narrow4 {
        type Sum = i32;
        type Row = __m128i;
        #[inline(always)]
        fn none() -> Self {
            Self(unsafe { _mm_setzero_si128() })
        }
        #[inline(always)]
        fn row(coefficients: [i32; 4]) -> Self::Row {
            unsafe { transmute::<[i32; 4], __m128i>(coefficients) }
        }
        #[inline(always)]
        fn add(self, sample: i32, row: Self::Row) -> Self {
            Self(unsafe { _mm_add_epi32(self.0, _mm_mullo_epi32(row, _mm_set1_epi32(sample))) })
        }
        #[inline(always)]
        fn lanes(self) -> [i32; 4] {
            unsafe { transmute::<__m128i, [i32; 4]>(self.0) }
        }
    }

    #[derive(Clone, Copy)]
    struct Wide4(__m256i);

    impl Lanes for Wide4 {
        type Sum = i64;
        type Row = __m256i;
        #[inline(always)]
        fn none() -> Self {
            Self(unsafe { _mm256_setzero_si256() })
        }
        #[inline(always)]
        fn row(coefficients: [i32; 4]) -> Self::Row {
            unsafe { _mm256_cvtepi32_epi64(Narrow4::row(coefficients)) }
        }
        #[inline(always)]
        fn add(self, sample: i32, row: Self::Row) -> Self {
            Self(unsafe {
                _mm256_add_epi64(self.0, _mm256_mul_epi32(row, _mm256_set1_epi32(sample)))
            })
        }
        #[inline(always)]
        fn lanes(self) -> [i64; 4] {
            unsafe { transmute::<__m256i, [i64; 4]>(self.0) }
        }
    }
}
