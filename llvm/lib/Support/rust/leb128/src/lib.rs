//===-- lib.rs - Rust port of LEB128 size helpers -----------------*- Rust -*-===//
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

/// Number of bytes needed for an unsigned LEB128 value.
#[unsafe(no_mangle)]
pub extern "C" fn llvm_leb128_uleb_size(value: u64) -> u32 {
    let bits = 64 - (value | 1).leading_zeros();
    (bits + 6) / 7
}

/// Number of bytes needed for a signed LEB128 value.
#[unsafe(no_mangle)]
pub extern "C" fn llvm_leb128_sleb_size(value: i64) -> u32 {
    let sign = value >> 63;
    let magnitude = (value ^ sign) as u64;
    let bits = 64 - magnitude.leading_zeros();
    (bits + 7) / 7
}

#[cfg(test)]
mod tests {
    use super::*;

    fn uleb_oracle(mut value: u64) -> u32 {
        let mut size = 0;
        loop {
            value >>= 7;
            size += 1;
            if value == 0 {
                return size;
            }
        }
    }

    fn sleb_oracle(mut value: i64) -> u32 {
        let sign = value >> 63;
        let mut size = 0;
        loop {
            let byte = value & 0x7f;
            value >>= 7;
            size += 1;
            let more = value != sign || ((byte ^ sign) & 0x40) != 0;
            if !more {
                return size;
            }
        }
    }

    #[test]
    fn sizes_match_the_llvm_loops() {
        let boundaries = [
            0,
            1,
            0x7f,
            0x80,
            0x3fff,
            0x4000,
            0x1fffff,
            u64::MAX,
            i64::MIN as u64,
            i64::MAX as u64,
        ];
        for value in boundaries {
            assert_eq!(llvm_leb128_uleb_size(value), uleb_oracle(value));
            assert_eq!(
                llvm_leb128_sleb_size(value as i64),
                sleb_oracle(value as i64)
            );
        }
        let mut state = 0x9e3779b97f4a7c15u64;
        for _ in 0..200000 {
            state = state.wrapping_mul(6364136223846793005).wrapping_add(1);
            assert_eq!(llvm_leb128_uleb_size(state), uleb_oracle(state));
            assert_eq!(
                llvm_leb128_sleb_size(state as i64),
                sleb_oracle(state as i64)
            );
        }
    }
}
