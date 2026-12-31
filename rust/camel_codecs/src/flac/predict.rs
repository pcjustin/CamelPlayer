// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

use crate::Result;
use camel_simd::Predictor;

pub const HISTORY: usize = camel_simd::LONGEST;

pub trait Predict {
    fn run(
        &self,
        samples: &mut [i32],
        from: usize,
        fill: impl FnMut(&mut [i32]) -> Result<()>,
    ) -> Result<()>;

    fn run_filled(&self, samples: &mut [i32], from: usize) -> Result<()> {
        self.run(samples, from, |_| Ok(()))
    }
}

pub struct Fixed(pub usize);

impl Predict for Fixed {
    #[inline(always)]
    fn run(
        &self,
        samples: &mut [i32],
        from: usize,
        mut fill: impl FnMut(&mut [i32]) -> Result<()>,
    ) -> Result<()> {
        match self.0 {
            1 => sum_up::<1>(samples, from, fill),
            2 => sum_up::<2>(samples, from, fill),
            3 => sum_up::<3>(samples, from, fill),
            4 => sum_up::<4>(samples, from, fill),
            _ => fill(&mut samples[from..]),
        }
    }
}

#[inline(always)]
fn sum_up<const N: usize>(
    samples: &mut [i32],
    from: usize,
    mut fill: impl FnMut(&mut [i32]) -> Result<()>,
) -> Result<()> {
    let (first, rest) = samples[from - N..].split_at_mut(N);
    let mut row: [i32; N] = std::array::from_fn(|at| first[at]);
    let mut last: [i32; N] = std::array::from_fn(|level| {
        let last = row[N - 1];
        for at in (level + 1..N).rev() {
            row[at] = row[at].wrapping_sub(row[at - 1]);
        }
        last
    });
    let mut add_up = |group: &mut [i32]| {
        for sample in group {
            let mut value = *sample;
            for sum in last.iter_mut().rev() {
                *sum = sum.wrapping_add(value);
                value = *sum;
            }
            *sample = value;
        }
    };
    let (groups, tail) = rest.as_chunks_mut::<8>();
    for group in groups {
        let (first, second) = group.split_at_mut(4);
        fill(first)?;
        fill(second)?;
        add_up(group);
    }
    fill(tail)?;
    add_up(tail);
    Ok(())
}

pub struct Linear {
    predictor: Predictor,
    order: usize,
}

impl Linear {
    pub fn new(coefficients: &[i32], shift: u32, depth: u32) -> Self {
        Self {
            predictor: Predictor::new(coefficients, shift, depth),
            order: coefficients.len(),
        }
    }
}

impl Predict for Linear {
    #[inline(always)]
    fn run(
        &self,
        samples: &mut [i32],
        from: usize,
        fill: impl FnMut(&mut [i32]) -> Result<()>,
    ) -> Result<()> {
        self.predictor
            .run(&mut samples[from - self.order - HISTORY..], fill)
    }

    fn run_filled(&self, samples: &mut [i32], from: usize) -> Result<()> {
        self.predictor
            .run_one_by_one(&mut samples[from - self.order - HISTORY..]);
        Ok(())
    }
}
