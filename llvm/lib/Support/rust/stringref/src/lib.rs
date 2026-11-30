//===-- lib.rs - Rust port of StringRef ASCII case conversion ---*- Rust -*-===//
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

const NONE: usize = usize::MAX;

#[inline]
fn bit_set(bits: &[u64; 4], byte: u8) -> bool {
    bits[(byte >> 6) as usize] & (1u64 << (byte & 63)) != 0
}

#[inline]
fn build_bits(chars: &[u8]) -> [u64; 4] {
    let mut bits = [0u64; 4];
    for &byte in chars {
        bits[(byte >> 6) as usize] |= 1u64 << (byte & 63);
    }
    bits
}

#[inline]
unsafe fn bytes<'a>(ptr: *const u8, len: usize) -> &'a [u8] {
    if len == 0 {
        &[]
    } else {
        unsafe { core::slice::from_raw_parts(ptr, len) }
    }
}

#[cfg(target_arch = "x86_64")]
mod avx2 {
    use core::sync::atomic::{AtomicU8, Ordering};

    static HAVE: AtomicU8 = AtomicU8::new(0);

    pub(super) fn available() -> bool {
        match HAVE.load(Ordering::Relaxed) {
            2 => true,
            1 => false,
            _ => {
                let ok = unsafe {
                    use core::arch::x86_64::{__cpuid, __cpuid_count, _xgetbv};
                    let leaf1 = __cpuid(1);
                    let osxsave = leaf1.ecx & (1 << 27) != 0;
                    let avx = leaf1.ecx & (1 << 28) != 0;
                    if __cpuid(0).eax < 7 || !osxsave || !avx || (_xgetbv(0) & 0x6) != 0x6 {
                        false
                    } else {
                        __cpuid_count(7, 0).ebx & (1 << 5) != 0
                    }
                };
                HAVE.store(if ok { 2 } else { 1 }, Ordering::Relaxed);
                ok
            }
        }
    }

    #[target_feature(enable = "avx2")]
    #[allow(unsafe_op_in_unsafe_fn)]
    pub(super) unsafe fn case_convert(
        src: *const u8,
        len: usize,
        dst: *mut u8,
        upper: bool,
    ) -> usize {
        use core::arch::x86_64::*;
        let lower_bound = _mm256_set1_epi8(if upper {
            b'a' as i8 - 1
        } else {
            b'A' as i8 - 1
        });
        let upper_bound = _mm256_set1_epi8(if upper {
            b'z' as i8 + 1
        } else {
            b'Z' as i8 + 1
        });
        let delta = _mm256_set1_epi8(if upper { -32 } else { 32 });
        let mut i = 0;
        while i + 32 <= len {
            let v = _mm256_loadu_si256(src.add(i).cast());
            let above_lower = _mm256_cmpgt_epi8(v, lower_bound);
            let below_upper = _mm256_cmpgt_epi8(upper_bound, v);
            let in_range = _mm256_and_si256(above_lower, below_upper);
            let converted = _mm256_add_epi8(v, _mm256_and_si256(in_range, delta));
            _mm256_storeu_si256(dst.add(i).cast(), converted);
            i += 32;
        }
        i
    }

    #[target_feature(enable = "avx2")]
    #[allow(unsafe_op_in_unsafe_fn)]
    pub(super) unsafe fn find_first_of(
        src: *const u8,
        len: usize,
        start: usize,
        chars: &[u8],
        invert: bool,
    ) -> usize {
        use core::arch::x86_64::*;
        let mut masks = [_mm256_setzero_si256(); 8];
        let count = chars.len().min(masks.len());
        for (slot, &byte) in masks.iter_mut().zip(chars) {
            *slot = _mm256_set1_epi8(byte as i8);
        }
        let mut i = start;
        while i + 32 <= len {
            let v = _mm256_loadu_si256(src.add(i).cast());
            let mut found = _mm256_setzero_si256();
            for &mask in &masks[..count] {
                found = _mm256_or_si256(found, _mm256_cmpeq_epi8(v, mask));
            }
            let mut bits = _mm256_movemask_epi8(found) as u32;
            if invert {
                bits = !bits;
            }
            if bits != 0 {
                return i + bits.trailing_zeros() as usize;
            }
            i += 32;
        }
        i
    }

    #[target_feature(enable = "avx2")]
    #[allow(unsafe_op_in_unsafe_fn)]
    pub(super) unsafe fn find_last_of(
        src: *const u8,
        end: usize,
        chars: &[u8],
        invert: bool,
    ) -> (usize, usize) {
        use core::arch::x86_64::*;
        let mut masks = [_mm256_setzero_si256(); 8];
        let count = chars.len().min(masks.len());
        for (slot, &byte) in masks.iter_mut().zip(chars) {
            *slot = _mm256_set1_epi8(byte as i8);
        }
        let mut i = end;
        while i >= 32 {
            let start = i - 32;
            let v = _mm256_loadu_si256(src.add(start).cast());
            let mut found = _mm256_setzero_si256();
            for &mask in &masks[..count] {
                found = _mm256_or_si256(found, _mm256_cmpeq_epi8(v, mask));
            }
            let mut bits = _mm256_movemask_epi8(found) as u32;
            if invert {
                bits = !bits;
            }
            if bits != 0 {
                return (start + (31 - bits.leading_zeros()) as usize, i);
            }
            i = start;
        }
        (super::NONE, i)
    }
}

#[cfg(target_arch = "x86_64")]
#[inline]
unsafe fn case_convert(src: &[u8], dst: *mut u8, upper: bool) -> usize {
    let mut i = 0;
    if src.len() >= 32 && avx2::available() {
        i = unsafe { avx2::case_convert(src.as_ptr(), src.len(), dst, upper) };
    }
    while i < src.len() {
        let byte = src[i];
        let converted = if upper {
            byte.to_ascii_uppercase()
        } else {
            byte.to_ascii_lowercase()
        };
        unsafe { *dst.add(i) = converted };
        i += 1;
    }
    src.len()
}

#[cfg(not(target_arch = "x86_64"))]
unsafe fn case_convert(src: &[u8], dst: *mut u8, upper: bool) -> usize {
    for (i, &byte) in src.iter().enumerate() {
        let converted = if upper {
            byte.to_ascii_uppercase()
        } else {
            byte.to_ascii_lowercase()
        };
        unsafe { *dst.add(i) = converted };
    }
    src.len()
}

#[inline]
fn find_first_of_core(hay: &[u8], chars: &[u8], from: usize, invert: bool) -> usize {
    if from >= hay.len() {
        return NONE;
    }
    if chars.is_empty() {
        return if invert { from } else { NONE };
    }
    let bits = build_bits(chars);
    if chars.len() > 8 {
        return hay
            .iter()
            .enumerate()
            .skip(from)
            .find_map(|(i, &byte)| (bit_set(&bits, byte) != invert).then_some(i))
            .unwrap_or(NONE);
    }
    let mut i = from;
    let scalar_end = (i + 16).min(hay.len());
    while i < scalar_end {
        if bit_set(&bits, hay[i]) != invert {
            return i;
        }
        i += 1;
    }
    #[cfg(target_arch = "x86_64")]
    {
        if hay.len() >= 64 && avx2::available() {
            i = unsafe { avx2::find_first_of(hay.as_ptr(), hay.len(), i, chars, invert) };
        }
    }
    while i < hay.len() {
        if bit_set(&bits, hay[i]) != invert {
            return i;
        }
        i += 1;
    }
    NONE
}

/// Finds the first byte in `chars`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find_first_of(
    hay: *const u8,
    hay_len: usize,
    chars: *const u8,
    chars_len: usize,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let chars = unsafe { bytes(chars, chars_len) };
    find_first_of_core(hay, chars, from, false)
}

/// Finds the first byte not in `chars`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find_first_not_of(
    hay: *const u8,
    hay_len: usize,
    chars: *const u8,
    chars_len: usize,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let chars = unsafe { bytes(chars, chars_len) };
    find_first_of_core(hay, chars, from, true)
}

#[inline]
fn find_last_impl(hay: &[u8], chars: &[u8], from: usize, invert: bool) -> usize {
    let end = from.min(hay.len());
    if end == 0 {
        return NONE;
    }
    let bits = build_bits(chars);
    if chars.len() > 8 {
        let mut i = end;
        while i != 0 {
            i -= 1;
            if bit_set(&bits, hay[i]) != invert {
                return i;
            }
        }
        return NONE;
    }
    let simd = hay.len() >= 64;
    let mut i = end;
    if simd {
        i -= 1;
        if bit_set(&bits, unsafe { *hay.get_unchecked(i) }) != invert {
            return i;
        }
    }
    #[cfg(target_arch = "x86_64")]
    {
        if simd && end >= 32 && avx2::available() {
            let (found, boundary) = unsafe { avx2::find_last_of(hay.as_ptr(), end, chars, invert) };
            if found != NONE {
                return found;
            }
            i = boundary;
        }
    }
    while i != 0 {
        i -= 1;
        if bit_set(&bits, unsafe { *hay.get_unchecked(i) }) != invert {
            return i;
        }
    }
    NONE
}

/// Finds the last byte in `chars`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find_last_of(
    hay: *const u8,
    hay_len: usize,
    chars: *const u8,
    chars_len: usize,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let chars = unsafe { bytes(chars, chars_len) };
    if hay.is_empty() {
        return NONE;
    }
    find_last_impl(hay, chars, from, false)
}

/// Finds the last byte not in `chars`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find_last_not_of(
    hay: *const u8,
    hay_len: usize,
    chars: *const u8,
    chars_len: usize,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let chars = unsafe { bytes(chars, chars_len) };
    if hay.is_empty() {
        return NONE;
    }
    find_last_impl(hay, chars, from, true)
}

/// Writes the ASCII lowercase or uppercase form of every byte.
///
/// # Safety
///
/// `dst` must be writable for `src_len` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_case_convert(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
    upper: bool,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let src = unsafe { bytes(src, src_len) };
    unsafe { case_convert(src, dst, upper) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn known_cases() {
        let mut out = [0u8; 40];
        let src = b"Hello, World! 123 {abcXYZ}";
        unsafe {
            assert_eq!(
                llvm_stringref_case_convert(src.as_ptr(), src.len(), out.as_mut_ptr(), false),
                src.len()
            );
            assert_eq!(&out[..src.len()], b"hello, world! 123 {abcxyz}");
            assert_eq!(
                llvm_stringref_case_convert(src.as_ptr(), src.len(), out.as_mut_ptr(), true),
                src.len()
            );
            assert_eq!(&out[..src.len()], b"HELLO, WORLD! 123 {ABCXYZ}");
        }
    }

    #[test]
    fn all_byte_values() {
        let src: [u8; 256] = core::array::from_fn(|i| i as u8);
        let mut lower = [0u8; 256];
        let mut upper = [0u8; 256];
        unsafe {
            llvm_stringref_case_convert(src.as_ptr(), src.len(), lower.as_mut_ptr(), false);
            llvm_stringref_case_convert(src.as_ptr(), src.len(), upper.as_mut_ptr(), true);
        }
        for i in 0..256 {
            assert_eq!(lower[i], src[i].to_ascii_lowercase());
            assert_eq!(upper[i], src[i].to_ascii_uppercase());
        }
    }

    #[test]
    fn find_first_of() {
        let hay = b"abc ,;xyz";
        unsafe {
            assert_eq!(
                llvm_stringref_find_first_of(hay.as_ptr(), hay.len(), b" ,;".as_ptr(), 3, 0),
                3
            );
            assert_eq!(
                llvm_stringref_find_first_of(hay.as_ptr(), hay.len(), b" ,;".as_ptr(), 3, 4),
                4
            );
            assert_eq!(
                llvm_stringref_find_first_of(hay.as_ptr(), hay.len(), b"".as_ptr(), 0, 0),
                NONE
            );
            assert_eq!(
                llvm_stringref_find_first_of(hay.as_ptr(), hay.len(), b"z".as_ptr(), 1, 0),
                8
            );
        }
    }

    #[test]
    fn find_not_and_last() {
        let hay = b"  abc  ";
        unsafe {
            let space = b" ".as_ptr();
            assert_eq!(
                llvm_stringref_find_first_not_of(hay.as_ptr(), hay.len(), space, 1, 0),
                2
            );
            assert_eq!(
                llvm_stringref_find_first_not_of(hay.as_ptr(), hay.len(), space, 1, 5),
                NONE
            );
            assert_eq!(
                llvm_stringref_find_first_not_of(hay.as_ptr(), hay.len(), b"".as_ptr(), 0, 1),
                1
            );
            assert_eq!(
                llvm_stringref_find_last_not_of(hay.as_ptr(), hay.len(), space, 1, usize::MAX),
                4
            );
            assert_eq!(
                llvm_stringref_find_last_not_of(hay.as_ptr(), hay.len(), space, 1, 4),
                3
            );
            assert_eq!(
                llvm_stringref_find_last_not_of(
                    hay.as_ptr(),
                    hay.len(),
                    b"".as_ptr(),
                    0,
                    usize::MAX
                ),
                6
            );
            assert_eq!(
                llvm_stringref_find_last_of(hay.as_ptr(), hay.len(), space, 1, usize::MAX),
                6
            );
            assert_eq!(
                llvm_stringref_find_last_of(hay.as_ptr(), hay.len(), space, 1, 4),
                1
            );
            assert_eq!(
                llvm_stringref_find_last_of(hay.as_ptr(), hay.len(), b"".as_ptr(), 0, usize::MAX),
                NONE
            );
            assert_eq!(
                llvm_stringref_find_last_of(hay.as_ptr(), hay.len(), space, 1, 0),
                NONE
            );
        }
    }

    #[test]
    fn find_long_runs() {
        let mut hay = [b' '; 4096];
        hay[4095] = b'x';
        unsafe {
            let space = b" ".as_ptr();
            assert_eq!(
                llvm_stringref_find_first_not_of(hay.as_ptr(), hay.len(), space, 1, 0),
                4095
            );
            assert_eq!(
                llvm_stringref_find_last_not_of(hay.as_ptr(), hay.len(), space, 1, usize::MAX),
                4095
            );
            assert_eq!(
                llvm_stringref_find_last_of(hay.as_ptr(), hay.len(), space, 1, usize::MAX),
                4094
            );
            hay[4095] = b' ';
            assert_eq!(
                llvm_stringref_find_first_not_of(hay.as_ptr(), hay.len(), space, 1, 0),
                NONE
            );
            assert_eq!(
                llvm_stringref_find_last_not_of(hay.as_ptr(), hay.len(), space, 1, usize::MAX),
                NONE
            );
        }
    }

    #[test]
    fn empty_input() {
        let mut out = [0u8; 1];
        unsafe {
            assert_eq!(
                llvm_stringref_case_convert(core::ptr::null(), 0, out.as_mut_ptr(), false),
                0
            );
            assert_eq!(
                llvm_stringref_case_convert(core::ptr::null(), 0, out.as_mut_ptr(), true),
                0
            );
        }
    }
}
