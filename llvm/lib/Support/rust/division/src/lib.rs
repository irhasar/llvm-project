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
    fn zero_fails() {
        assert!(signed_get(0, 32).is_none());
    }
}
