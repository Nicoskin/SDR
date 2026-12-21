//! Windowed spectrum for the receiver displays. One plan per worker.
//! The caller owns the peak powers and decides when to publish a row.

use std::{f64::consts::TAU, slice};

#[derive(Clone, Copy, Default)]
struct Complex {
    re: f64,
    im: f64,
}

pub struct Plan {
    permutation: Vec<usize>,
    roots: Vec<Complex>,
    work: Vec<Complex>,
}

impl Plan {
    fn new(n: usize) -> Self {
        let shift = usize::BITS - n.trailing_zeros();
        let permutation = (0..n).map(|i| i.reverse_bits() >> shift).collect();
        // Pack roots in stage order so each butterfly loop reads linearly.
        let mut roots = vec![Complex::default(); n];
        let mut half = 1;
        while half < n {
            for j in 0..half {
                let (im, re) = (-TAU * j as f64 / (2 * half) as f64).sin_cos();
                roots[half + j] = Complex { re, im };
            }
            half *= 2;
        }
        Self { permutation, roots, work: vec![Complex::default(); n] }
    }

    fn fold(&mut self, iq: &[f32], peaks: &mut [f64]) {
        for (z, &i) in self.work.iter_mut().zip(&self.permutation) {
            *z = Complex { re: iq[2 * i] as f64, im: iq[2 * i + 1] as f64 };
        }

        let n = self.work.len();
        let mut half = 1;
        while half < n {
            let roots = &self.roots[half..2 * half];
            for group in self.work.chunks_exact_mut(2 * half) {
                let (lo, hi) = group.split_at_mut(half);
                for ((a, b), w) in lo.iter_mut().zip(hi).zip(roots) {
                    let re = b.re * w.re - b.im * w.im;
                    let im = b.re * w.im + b.im * w.re;
                    *b = Complex { re: a.re - re, im: a.im - im };
                    a.re += re;
                    a.im += im;
                }
            }
            half *= 2;
        }
        for (peak, z) in peaks.iter_mut().zip(&self.work) {
            *peak = peak.max(z.re * z.re + z.im * z.im);
        }
    }
}

#[no_mangle]
pub extern "C" fn spectrum_create(n: usize) -> *mut Plan {
    if !n.is_power_of_two() || !(2..=65536).contains(&n) {
        return std::ptr::null_mut();
    }
    Box::into_raw(Box::new(Plan::new(n)))
}

/// # Safety
/// Exclusive live plan, 2*n input floats and n writable doubles, all disjoint.
#[no_mangle]
pub unsafe extern "C" fn spectrum_fold(plan: &mut Plan, iq: *const f32, peaks: *mut f64) {
    let n = plan.work.len();
    plan.fold(slice::from_raw_parts(iq, 2 * n), slice::from_raw_parts_mut(peaks, n));
}

/// # Safety
/// Transfer ownership of a pointer returned by spectrum_create exactly once.
#[no_mangle]
pub unsafe extern "C" fn spectrum_destroy(plan: *mut Plan) {
    drop(Box::from_raw(plan));
}
