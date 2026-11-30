//===-- lib.rs - Rust port of allocation token helpers -------------*- Rust -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#![cfg_attr(not(test), no_std)]

use core::num::NonZeroU64;

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe extern "C" {
        fn abort() -> !;
    }
    unsafe { abort() }
}

const KEY: [u8; 16] = [
    0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4,
];

macro_rules! sipround {
    ($v0:ident, $v1:ident, $v2:ident, $v3:ident) => {
        $v0 = $v0.wrapping_add($v1);
        $v2 = $v2.wrapping_add($v3);
        $v1 = $v1.rotate_left(13);
        $v3 = $v3.rotate_left(16);
        $v1 ^= $v0;
        $v3 ^= $v2;
        $v0 = $v0.rotate_left(32);
        $v0 = $v0.wrapping_add($v3);
        $v3 = $v3.rotate_left(21);
        $v3 ^= $v0;
        $v2 = $v2.wrapping_add($v1);
        $v1 = $v1.rotate_left(17);
        $v1 ^= $v2;
        $v2 = $v2.rotate_left(32);
    };
}

fn stable_hash(data: &[u8]) -> u64 {
    let k0 = u64::from_le_bytes(KEY[0..8].try_into().unwrap());
    let k1 = u64::from_le_bytes(KEY[8..16].try_into().unwrap());
    let mut v0 = 0x736f_6d65_7073_6575 ^ k0;
    let mut v1 = 0x646f_7261_6e64_6f6d ^ k1;
    let mut v2 = 0x6c79_6765_6e65_7261 ^ k0;
    let mut v3 = 0x7465_6462_7974_6573 ^ k1;

    let tail = data.len() & 7;
    let end = data.len() - tail;
    let mut offset = 0;
    while offset != end {
        let m = u64::from_le(unsafe {
            core::ptr::read_unaligned(data.as_ptr().add(offset).cast::<u64>())
        });
        v3 ^= m;
        sipround!(v0, v1, v2, v3);
        sipround!(v0, v1, v2, v3);
        v0 ^= m;
        offset += 8;
    }

    let mut b = (data.len() as u64) << 56;
    for i in 0..tail {
        b |= (data[end + i] as u64) << (8 * i);
    }
    v3 ^= b;
    sipround!(v0, v1, v2, v3);
    sipround!(v0, v1, v2, v3);
    v0 ^= b;
    v2 ^= 0xff;
    for _ in 0..4 {
        sipround!(v0, v1, v2, v3);
    }
    v0 ^ v1 ^ v2 ^ v3
}

#[inline]
fn modulo(hash: u64, max_tokens: NonZeroU64) -> u64 {
    let max_tokens = max_tokens.get();
    if max_tokens.is_power_of_two() {
        hash & (max_tokens - 1)
    } else {
        hash % max_tokens
    }
}

unsafe fn bytes<'a>(ptr: *const u8, len: usize) -> &'a [u8] {
    if len == 0 {
        &[]
    } else {
        unsafe { core::slice::from_raw_parts(ptr, len) }
    }
}

/// # Safety
/// `name` must be readable for `len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_alloctoken_mode_from_string(name: *const u8, len: usize) -> i32 {
    match unsafe { bytes(name, len) } {
        b"increment" => 0,
        b"random" => 1,
        b"typehash" => 2,
        b"typehashpointersplit" => 3,
        b"default" => 3,
        _ => -1,
    }
}

/// # Safety
/// `out_ptr` and `out_len` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_alloctoken_mode_as_string(
    mode: u32,
    out_ptr: *mut *const u8,
    out_len: *mut usize,
) -> u8 {
    let name: &'static [u8] = match mode {
        0 => b"increment",
        1 => b"random",
        2 => b"typehash",
        3 => b"typehashpointersplit",
        _ => return 0,
    };
    unsafe {
        *out_ptr = name.as_ptr();
        *out_len = name.len();
    }
    1
}

/// # Safety
/// `name` must be readable for `len` bytes and `out` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_alloctoken_get(
    mode: u32,
    name: *const u8,
    len: usize,
    contains_pointer: u8,
    max_tokens: u64,
    out: *mut u64,
) -> u8 {
    let Some(max_tokens) = NonZeroU64::new(max_tokens) else {
        return 0;
    };
    let data = unsafe { bytes(name, len) };
    let token = match mode {
        2 => modulo(stable_hash(data), max_tokens),
        3 if max_tokens.get() == 1 => 0,
        3 => {
            let Some(half) = NonZeroU64::new(max_tokens.get() / 2) else {
                return 0;
            };
            let hash = modulo(stable_hash(data), half);
            if contains_pointer != 0 {
                hash + half.get()
            } else {
                hash
            }
        }
        _ => return 0,
    };
    unsafe { *out = token };
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn token_rules_match_llvm() {
        let mut token = 0;
        assert_eq!(
            unsafe { llvm_alloctoken_get(2, b"Foo".as_ptr(), 3, 0, 1000, &mut token) },
            1
        );
        assert!(token < 1000);
        assert_eq!(
            unsafe { llvm_alloctoken_get(3, b"Foo".as_ptr(), 3, 0, 1000, &mut token) },
            1
        );
        assert!(token < 500);
        assert_eq!(
            unsafe { llvm_alloctoken_get(3, b"Foo".as_ptr(), 3, 1, 1000, &mut token) },
            1
        );
        assert!(token >= 500);
        assert_eq!(
            unsafe { llvm_alloctoken_get(0, b"Foo".as_ptr(), 3, 0, 1000, &mut token) },
            0
        );
        assert_eq!(
            unsafe { llvm_alloctoken_get(3, b"Foo".as_ptr(), 3, 0, 1, &mut token) },
            1
        );
        assert_eq!(token, 0);
        assert_eq!(
            unsafe { llvm_alloctoken_get(2, b"Foo".as_ptr(), 3, 0, 0, &mut token) },
            0
        );
    }
}
