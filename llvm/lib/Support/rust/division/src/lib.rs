//===-- lib.rs - Rust port of signed division magic -------------*- Rust -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#![cfg_attr(not(test), no_std)]

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe extern "C" {
        fn abort() -> !;
    }
    unsafe { abort() }
}

#[repr(C)]
pub struct SignedOut {
    pub magic: u64,
    pub shift: u32,
    pub ok: u32,
}

#[inline]
fn width_mask(width: u32) -> u64 {
    if width >= 64 {
        u64::MAX
    } else {
        (1u64 << width) - 1
    }
}

fn signed_get(d: u64, width: u32) -> Option<SignedOut> {
    if !(3..=64).contains(&width) {
        return None;
    }
    let mask = width_mask(width);
    let d = d & mask;
    let sign = d >> (width - 1);
    let signed_min = 1u64 << (width - 1);
    let ad = if sign != 0 {
        d.wrapping_neg() & mask
    } else {
        d
    };
    if ad == 0 {
        return None;
    }
    let t = signed_min.wrapping_add(sign) & mask;
    let anc = t.wrapping_sub(1).wrapping_sub(t % ad) & mask;
    if anc == 0 {
        return None;
    }
    let mut p = width - 1;
    let mut q1 = signed_min / anc;
    let mut r1 = signed_min % anc;
    let mut q2 = signed_min / ad;
    let mut r2 = signed_min % ad;
    loop {
        p += 1;
        q1 = (q1 << 1) & mask;
        r1 = (r1 << 1) & mask;
        if r1 >= anc {
            q1 = q1.wrapping_add(1) & mask;
            r1 -= anc;
        }
        q2 = (q2 << 1) & mask;
        r2 = (r2 << 1) & mask;
        if r2 >= ad {
            q2 = q2.wrapping_add(1) & mask;
            r2 -= ad;
        }
        let delta = ad.wrapping_sub(r2) & mask;
        if !(q1 < delta || (q1 == delta && r1 == 0)) {
            break;
        }
    }
    let mut magic = q2.wrapping_add(1) & mask;
    if sign != 0 {
        magic = magic.wrapping_neg() & mask;
    }
    Some(SignedOut {
        magic,
        shift: p - width,
        ok: 1,
    })
}

#[repr(C)]
pub struct UnsignedOut {
    pub magic: u64,
    pub magic_hi: u64,
    pub is_add: u32,
    pub post_shift: u32,
    pub pre_shift: u32,
    pub widen: u32,
    pub ok: u32,
}

fn unsigned_get(
    d: u64,
    width: u32,
    leading_zeros: u32,
    allow_even: bool,
    allow_widen: bool,
) -> Option<UnsignedOut> {
    if !(2..=64).contains(&width) || leading_zeros >= width {
        return None;
    }
    let mask = width_mask(width);
    let d = d & mask;
    if d <= 1 {
        return None;
    }
    let low_bits = width - leading_zeros;
    let all_ones = if low_bits >= 64 {
        u64::MAX
    } else {
        (1u64 << low_bits) - 1
    };
    let signed_min = 1u64 << (width - 1);
    let signed_max = signed_min - 1;
    let diff = all_ones.wrapping_add(1).wrapping_sub(d) & mask;
    let nc = all_ones.wrapping_sub(diff % d) & mask;
    if nc == 0 {
        return None;
    }
    let mut p = width - 1;
    let mut q1 = signed_min / nc;
    let mut r1 = signed_min % nc;
    let mut q2 = signed_max / d;
    let mut r2 = signed_max % d;
    let mut is_add = false;
    loop {
        p += 1;
        if r1 >= nc.wrapping_sub(r1) {
            q1 = ((q1 << 1) | 1) & mask;
            r1 = (r1 << 1).wrapping_sub(nc) & mask;
        } else {
            q1 = (q1 << 1) & mask;
            r1 = (r1 << 1) & mask;
        }
        if r2.wrapping_add(1) >= d.wrapping_sub(r2) {
            if q2 >= signed_max {
                is_add = true;
            }
            q2 = ((q2 << 1) | 1) & mask;
            r2 = (r2 << 1).wrapping_add(1).wrapping_sub(d) & mask;
        } else {
            if q2 >= signed_min {
                is_add = true;
            }
            q2 = (q2 << 1) & mask;
            r2 = (r2 << 1).wrapping_add(1) & mask;
        }
        let delta = d.wrapping_sub(1).wrapping_sub(r2) & mask;
        if !(p < width * 2 && (q1 < delta || (q1 == delta && r1 == 0))) {
            break;
        }
    }
    if is_add && d & 1 == 0 && allow_even {
        let pre = d.trailing_zeros();
        let shifted = d >> pre;
        let mut inner = unsigned_get(shifted, width, leading_zeros + pre, true, false)?;
        if inner.is_add != 0 || inner.pre_shift != 0 {
            return None;
        }
        inner.pre_shift = pre;
        return Some(inner);
    }
    let magic = q2.wrapping_add(1) & mask;
    let mut post = p - width;
    if is_add {
        if post == 0 {
            return None;
        }
        post -= 1;
    }
    if is_add && allow_widen {
        let bits = width * 2;
        let original_shift = post + width + 1;
        let mut wide = (1u128 << width) | magic as u128;
        wide <<= bits - original_shift;
        if bits < 128 {
            wide &= (1u128 << bits) - 1;
        }
        return Some(UnsignedOut {
            magic: wide as u64,
            magic_hi: (wide >> 64) as u64,
            is_add: 0,
            post_shift: 0,
            pre_shift: 0,
            widen: 1,
            ok: 1,
        });
    }
    Some(UnsignedOut {
        magic,
        magic_hi: 0,
        is_add: is_add as u32,
        post_shift: post,
        pre_shift: 0,
        widen: 0,
        ok: 1,
    })
}

/// Computes the unsigned division magic constants without widening.
///
/// # Safety
///
/// `out` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_division_unsigned(
    d: u64,
    width: u32,
    leading_zeros: u32,
    allow_even: u32,
    allow_widen: u32,
    out: *mut UnsignedOut,
) {
    let value = unsigned_get(d, width, leading_zeros, allow_even != 0, allow_widen != 0).unwrap_or(
        UnsignedOut {
            magic: 0,
            magic_hi: 0,
            is_add: 0,
            post_shift: 0,
            pre_shift: 0,
            widen: 0,
            ok: 0,
        },
    );
    unsafe { *out = value };
}

/// Computes the signed division magic constants for widths up to 64.
///
/// # Safety
///
/// `out` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_division_signed(d: u64, width: u32, out: *mut SignedOut) {
    let value = signed_get(d, width).unwrap_or(SignedOut {
        magic: 0,
        shift: 0,
        ok: 0,
    });
    unsafe { *out = value };
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn known_values() {
        let out = signed_get(3, 32).unwrap();
        assert_eq!(out.magic, 0x55555556);
        assert_eq!(out.shift, 0);
        let out = signed_get(7, 32).unwrap();
        assert_eq!(out.magic, 0x92492493);
        assert_eq!(out.shift, 2);
    }

    #[test]
    fn unsigned_known_values() {
        let out = unsigned_get(3, 32, 0, true, false).unwrap();
        assert_eq!(out.magic, 0xAAAAAAAB);
        assert_eq!(out.post_shift, 1);
        assert_eq!(out.is_add, 0);
        let out = unsigned_get(7, 32, 0, true, false).unwrap();
        assert_eq!(out.magic, 0x24924925);
        assert_eq!(out.post_shift, 2);
        assert_eq!(out.is_add, 1);
    }

    #[test]
    fn zero_fails() {
        assert!(signed_get(0, 32).is_none());
    }
}
