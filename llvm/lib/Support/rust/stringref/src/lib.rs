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
    use core::arch::x86_64::*;
    let mut i = 0;
    if src.len() >= 32 && avx2::available() {
        i = unsafe { avx2::case_convert(src.as_ptr(), src.len(), dst, upper) };
    }
    let lower_bound = unsafe {
        _mm_set1_epi8(if upper {
            b'a' as i8 - 1
        } else {
            b'A' as i8 - 1
        })
    };
    let upper_bound = unsafe {
        _mm_set1_epi8(if upper {
            b'z' as i8 + 1
        } else {
            b'Z' as i8 + 1
        })
    };
    let delta = unsafe { _mm_set1_epi8(if upper { -32 } else { 32 }) };
    while i + 16 <= src.len() {
        let v = unsafe { _mm_loadu_si128(src.as_ptr().add(i).cast()) };
        let above_lower = unsafe { _mm_cmpgt_epi8(v, lower_bound) };
        let below_upper = unsafe { _mm_cmpgt_epi8(upper_bound, v) };
        let in_range = unsafe { _mm_and_si128(above_lower, below_upper) };
        let converted = unsafe { _mm_add_epi8(v, _mm_and_si128(in_range, delta)) };
        unsafe { _mm_storeu_si128(dst.add(i).cast(), converted) };
        i += 16;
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
    if chars.is_empty() || from >= hay.len() {
        return NONE;
    }
    if chars.len() > 8 {
        let bits = build_bits(chars);
        return hay
            .iter()
            .enumerate()
            .skip(from)
            .find_map(|(i, &byte)| bit_set(&bits, byte).then_some(i))
            .unwrap_or(NONE);
    }
    let mut i = from;
    let bits = build_bits(chars);
    let scalar_end = (i + 16).min(hay.len());
    while i < scalar_end {
        if bit_set(&bits, hay[i]) {
            return i;
        }
        i += 1;
    }
    #[cfg(target_arch = "x86_64")]
    {
        if hay.len() >= 64 && avx2::available() {
            i = unsafe { avx2::find_first_of(hay.as_ptr(), hay.len(), i, chars, false) };
        }
        if i + 16 <= hay.len() {
            use core::arch::x86_64::*;
            let mut masks = [unsafe { _mm_setzero_si128() }; 8];
            let count = chars.len().min(masks.len());
            for (slot, &byte) in masks.iter_mut().zip(chars) {
                *slot = unsafe { _mm_set1_epi8(byte as i8) };
            }
            while i + 16 <= hay.len() {
                let v = unsafe { _mm_loadu_si128(hay.as_ptr().add(i).cast()) };
                let mut found = unsafe { _mm_setzero_si128() };
                for &mask in &masks[..count] {
                    found = unsafe { _mm_or_si128(found, _mm_cmpeq_epi8(v, mask)) };
                }
                let bits = unsafe { _mm_movemask_epi8(found) } as u32;
                if bits != 0 {
                    return i + bits.trailing_zeros() as usize;
                }
                i += 16;
            }
        }
    }
    while i < hay.len() {
        if bit_set(&bits, hay[i]) {
            return i;
        }
        i += 1;
    }
    NONE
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
    if from >= hay.len() {
        return NONE;
    }
    let bits = build_bits(chars);
    if chars.len() > 8 {
        return hay
            .iter()
            .enumerate()
            .skip(from)
            .find_map(|(i, &byte)| (!bit_set(&bits, byte)).then_some(i))
            .unwrap_or(NONE);
    }
    let mut i = from;
    let scalar_end = (i + 16).min(hay.len());
    while i < scalar_end {
        if !bit_set(&bits, hay[i]) {
            return i;
        }
        i += 1;
    }
    #[cfg(target_arch = "x86_64")]
    {
        if hay.len() >= 64 && avx2::available() {
            i = unsafe { avx2::find_first_of(hay.as_ptr(), hay.len(), i, chars, true) };
        }
        if i + 16 <= hay.len() {
            use core::arch::x86_64::*;
            let mut masks = [unsafe { _mm_setzero_si128() }; 8];
            let count = chars.len().min(masks.len());
            for (slot, &byte) in masks.iter_mut().zip(chars) {
                *slot = unsafe { _mm_set1_epi8(byte as i8) };
            }
            while i + 16 <= hay.len() {
                let v = unsafe { _mm_loadu_si128(hay.as_ptr().add(i).cast()) };
                let mut found = unsafe { _mm_setzero_si128() };
                for &mask in &masks[..count] {
                    found = unsafe { _mm_or_si128(found, _mm_cmpeq_epi8(v, mask)) };
                }
                let bits = (!(unsafe { _mm_movemask_epi8(found) } as u32)) & 0xffff;
                if bits != 0 {
                    return i + bits.trailing_zeros() as usize;
                }
                i += 16;
            }
        }
    }
    while i < hay.len() {
        if !bit_set(&bits, hay[i]) {
            return i;
        }
        i += 1;
    }
    NONE
}

#[inline]
unsafe fn find_last_impl(hay: &[u8], chars: &[u8], from: usize, invert: bool) -> usize {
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
    let mut i = end;
    #[cfg(target_arch = "x86_64")]
    {
        if hay.len() >= 64 && avx2::available() {
            let (found, boundary) = unsafe { avx2::find_last_of(hay.as_ptr(), end, chars, invert) };
            if found != NONE {
                return found;
            }
            i = boundary;
        }
        if i >= 16 {
            use core::arch::x86_64::*;
            let mut masks = [unsafe { _mm_setzero_si128() }; 8];
            let count = chars.len().min(masks.len());
            for (slot, &byte) in masks.iter_mut().zip(chars) {
                *slot = unsafe { _mm_set1_epi8(byte as i8) };
            }
            while i >= 16 {
                let start = i - 16;
                let v = unsafe { _mm_loadu_si128(hay.as_ptr().add(start).cast()) };
                let mut found = unsafe { _mm_setzero_si128() };
                for &mask in &masks[..count] {
                    found = unsafe { _mm_or_si128(found, _mm_cmpeq_epi8(v, mask)) };
                }
                let mut bits = unsafe { _mm_movemask_epi8(found) } as u32 & 0xffff;
                if invert {
                    bits = (!bits) & 0xffff;
                }
                if bits != 0 {
                    return start + (31 - bits.leading_zeros()) as usize;
                }
                i = start;
            }
        }
    }
    while i != 0 {
        i -= 1;
        if bit_set(&bits, hay[i]) != invert {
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
    unsafe { find_last_impl(hay, chars, from, false) }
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
    unsafe { find_last_impl(hay, chars, from, true) }
}

/// Writes the ASCII lowercase form of every byte.
///
/// # Safety
///
/// `dst` must be writable for `src_len` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_lower(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let src = unsafe { bytes(src, src_len) };
    unsafe { case_convert(src, dst, false) }
}

/// Writes the ASCII uppercase form of every byte.
///
/// # Safety
///
/// `dst` must be writable for `src_len` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_upper(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let src = unsafe { bytes(src, src_len) };
    unsafe { case_convert(src, dst, true) }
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
                llvm_stringref_lower(src.as_ptr(), src.len(), out.as_mut_ptr()),
                src.len()
            );
            assert_eq!(&out[..src.len()], b"hello, world! 123 {abcxyz}");
            assert_eq!(
                llvm_stringref_upper(src.as_ptr(), src.len(), out.as_mut_ptr()),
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
            llvm_stringref_lower(src.as_ptr(), src.len(), lower.as_mut_ptr());
            llvm_stringref_upper(src.as_ptr(), src.len(), upper.as_mut_ptr());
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
                llvm_stringref_lower(core::ptr::null(), 0, out.as_mut_ptr()),
                0
            );
            assert_eq!(
                llvm_stringref_upper(core::ptr::null(), 0, out.as_mut_ptr()),
                0
            );
        }
    }
}
