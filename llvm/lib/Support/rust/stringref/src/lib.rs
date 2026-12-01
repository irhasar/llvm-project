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

unsafe extern "C" {
    fn malloc(size: usize) -> *mut core::ffi::c_void;
    fn free(ptr: *mut core::ffi::c_void);
    fn abort() -> !;
    fn memchr(s: *const u8, c: i32, n: usize) -> *const u8;
}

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

    #[target_feature(enable = "avx2")]
    #[allow(unsafe_op_in_unsafe_fn)]
    pub(super) unsafe fn compare_insensitive(a: *const u8, b: *const u8, len: usize) -> usize {
        use core::arch::x86_64::*;
        let lower_bound = _mm256_set1_epi8(b'A' as i8 - 1);
        let upper_bound = _mm256_set1_epi8(b'Z' as i8 + 1);
        let delta = _mm256_set1_epi8(32);
        let mut i = 0;
        while i + 32 <= len {
            let va = _mm256_loadu_si256(a.add(i).cast());
            let vb = _mm256_loadu_si256(b.add(i).cast());
            let ua = _mm256_and_si256(
                _mm256_cmpgt_epi8(va, lower_bound),
                _mm256_cmpgt_epi8(upper_bound, va),
            );
            let ub = _mm256_and_si256(
                _mm256_cmpgt_epi8(vb, lower_bound),
                _mm256_cmpgt_epi8(upper_bound, vb),
            );
            let fa = _mm256_add_epi8(va, _mm256_and_si256(ua, delta));
            let fb = _mm256_add_epi8(vb, _mm256_and_si256(ub, delta));
            let bits = _mm256_movemask_epi8(_mm256_cmpeq_epi8(fa, fb)) as u32;
            if bits != u32::MAX {
                return i + (!bits).trailing_zeros() as usize;
            }
            i += 32;
        }
        i
    }

    #[target_feature(enable = "avx2")]
    #[allow(unsafe_op_in_unsafe_fn)]
    pub(super) unsafe fn digit_run_end(ptr: *const u8, start: usize, limit: usize) -> usize {
        use core::arch::x86_64::*;
        let lower = _mm256_set1_epi8(b'0' as i8 - 1);
        let upper = _mm256_set1_epi8(b'9' as i8 + 1);
        let mut i = start;
        while i + 32 <= limit {
            let v = _mm256_loadu_si256(ptr.add(i).cast());
            let digits = _mm256_and_si256(_mm256_cmpgt_epi8(v, lower), _mm256_cmpgt_epi8(upper, v));
            let bits = _mm256_movemask_epi8(digits) as u32;
            if bits != u32::MAX {
                return i + (!bits).trailing_zeros() as usize;
            }
            i += 32;
        }
        while i < limit && (*ptr.add(i)).is_ascii_digit() {
            i += 1;
        }
        i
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

/// Parses a decimal literal whose value is an exactly representable integer.
///
/// This is the fast path for `StringRef::getAsDouble`. It accepts an optional
/// sign, decimal digits with an optional fraction and exponent, and handles
/// arbitrarily long all-zero literals. Non-integer values, malformed input,
/// and magnitudes above 2^53 fall back to APFloat.
///
/// # Safety
///
/// `src` must describe `src_len` readable bytes and `out` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_get_as_double_fast(
    src: *const u8,
    src_len: usize,
    out: *mut f64,
) -> u32 {
    let bytes = unsafe { core::slice::from_raw_parts(src, src_len) };
    if bytes.is_empty() {
        return 0;
    }
    let mut i = 0usize;
    let mut negative = false;
    if bytes[0] == b'+' || bytes[0] == b'-' {
        negative = bytes[0] == b'-';
        i = 1;
    }
    if i == bytes.len() {
        return 0;
    }

    let zero_word = u128::from_ne_bytes([b'0'; 16]);
    let mut all_zero = true;
    let mut chunks = bytes[i..].chunks_exact(16);
    for chunk in &mut chunks {
        if u128::from_ne_bytes(chunk.try_into().unwrap()) != zero_word {
            all_zero = false;
            break;
        }
    }
    if all_zero {
        for &b in chunks.remainder() {
            if b != b'0' {
                all_zero = false;
                break;
            }
        }
    }
    if all_zero {
        unsafe { *out = if negative { -0.0 } else { 0.0 } };
        return 1;
    }

    if bytes[i..].iter().all(|b| b.is_ascii_digit()) {
        let mut value = 0u64;
        for &b in &bytes[i..] {
            let digit = (b - b'0') as u64;
            if value > (1u64 << 53) / 10 {
                return 0;
            }
            value = value * 10 + digit;
            if value > (1u64 << 53) {
                return 0;
            }
        }
        let mut result = value as f64;
        if negative {
            result = -result;
        }
        unsafe { *out = result };
        return 1;
    }

    let mut value = 0u64;
    let mut digits = 0usize;
    let mut fraction = 0i32;
    let mut exponent = 0i32;
    let mut seen_digit = false;
    let mut seen_dot = false;
    let mut nonzero = false;
    while i < bytes.len() {
        let b = bytes[i];
        if b.is_ascii_digit() {
            seen_digit = true;
            digits += 1;
            let digit = (b - b'0') as u64;
            if digit != 0 {
                nonzero = true;
            }
            if nonzero {
                if digits > 19 || value > (1u64 << 53) / 10 {
                    return 0;
                }
                value = value * 10 + digit;
                if value > (1u64 << 53) {
                    return 0;
                }
            }
            if seen_dot {
                fraction += 1;
            }
            i += 1;
            continue;
        }
        if b == b'.' && !seen_dot {
            seen_dot = true;
            i += 1;
            continue;
        }
        if b == b'e' || b == b'E' {
            i += 1;
            let mut exp_negative = false;
            if i < bytes.len() && (bytes[i] == b'+' || bytes[i] == b'-') {
                exp_negative = bytes[i] == b'-';
                i += 1;
            }
            let mut exp_value = 0i32;
            let mut exp_digits = 0usize;
            while i < bytes.len() && bytes[i].is_ascii_digit() {
                exp_digits += 1;
                if exp_value < 100000 {
                    exp_value = exp_value * 10 + (bytes[i] - b'0') as i32;
                }
                i += 1;
            }
            if exp_digits == 0 || i != bytes.len() {
                return 0;
            }
            exponent = if exp_negative { -exp_value } else { exp_value };
            break;
        }
        return 0;
    }
    if !seen_digit || i != bytes.len() {
        return 0;
    }
    if !nonzero {
        unsafe { *out = if negative { -0.0 } else { 0.0 } };
        return 1;
    }

    let mut scale = exponent - fraction;
    while scale < 0 && value % 10 == 0 {
        value /= 10;
        scale += 1;
    }
    if !(0..=19).contains(&scale) {
        return 0;
    }
    for _ in 0..scale {
        if value > (1u64 << 53) / 10 {
            return 0;
        }
        value *= 10;
    }
    if value > (1u64 << 53) {
        return 0;
    }
    let mut result = value as f64;
    if negative {
        result = -result;
    }
    unsafe { *out = result };
    1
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
        if bit_set(&bits, hay[i]) != invert {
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
    hay[..i]
        .iter()
        .rposition(|&b| bit_set(&bits, b) != invert)
        .unwrap_or(NONE)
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

const MAX_BITS: usize = 64;

#[inline]
fn folded(byte: u8, insensitive: bool) -> u8 {
    if insensitive {
        byte.to_ascii_lowercase()
    } else {
        byte
    }
}

fn build_masks(pattern: &[u8], insensitive: bool) -> [u64; 256] {
    let mut masks = [0u64; 256];
    for (i, &byte) in pattern.iter().enumerate() {
        masks[folded(byte, insensitive) as usize] |= 1u64 << i;
    }
    masks
}

#[inline]
fn myers8(pattern: &[u8], text: &[u8], insensitive: bool) -> u32 {
    let m = pattern.len();
    let mut masks = [0u8; 256];
    for (i, &byte) in pattern.iter().enumerate() {
        masks[folded(byte, insensitive) as usize] |= 1u8 << i;
    }
    let mut pv = u8::MAX;
    let mut mv = 0u8;
    let mut score = m as u32;
    let last = 1u8 << (m - 1);
    for &byte in text {
        let eq = masks[folded(byte, insensitive) as usize];
        let xv = eq | mv;
        let xh = (((eq & pv).wrapping_add(pv)) ^ pv) | eq;
        let ph = mv | !(xh | pv);
        let mh = pv & xh;
        if ph & last != 0 {
            score += 1;
        } else if mh & last != 0 {
            score -= 1;
        }
        let ph = (ph << 1) | 1;
        let mh = mh << 1;
        pv = mh | !(xv | ph);
        mv = ph & xv;
    }
    score
}

// Myers' bit-vector recurrence; the pattern is at most one machine word.
#[inline]
fn myers(pattern: &[u8], text: &[u8], insensitive: bool) -> u32 {
    let m = pattern.len();
    if m == 0 {
        return text.len() as u32;
    }
    let masks = build_masks(pattern, insensitive);
    let mut pv = u64::MAX;
    let mut mv = 0u64;
    let mut score = m as u32;
    let last = 1u64 << (m - 1);
    for &byte in text {
        let eq = masks[folded(byte, insensitive) as usize];
        let xv = eq | mv;
        let xh = (((eq & pv).wrapping_add(pv)) ^ pv) | eq;
        let ph = mv | !(xh | pv);
        let mh = pv & xh;
        if ph & last != 0 {
            score += 1;
        } else if mh & last != 0 {
            score -= 1;
        }
        let ph = (ph << 1) | 1;
        let mh = mh << 1;
        pv = mh | !(xv | ph);
        mv = ph & xv;
    }
    score
}

// Bit-parallel LCS; substitution-free distance is m + n - 2 * LCS.
#[inline]
fn lcs(pattern: &[u8], text: &[u8], insensitive: bool) -> u32 {
    if pattern.is_empty() {
        return 0;
    }
    let masks = build_masks(pattern, insensitive);
    let mut s = 0u64;
    for &byte in text {
        let x = masks[folded(byte, insensitive) as usize] | s;
        let y = (s << 1) | 1;
        s = x & !x.wrapping_sub(y);
    }
    s.count_ones()
}

// Out of line: the scalar fallback is cold for common inputs and inlining it
// would push the linked binary past the C++ baseline.
#[inline(never)]
fn scalar_rows(
    pattern: &[u8],
    text: &[u8],
    row: &mut [u32],
    allow_replacements: bool,
    max_distance: u32,
    insensitive: bool,
) -> u32 {
    let m = pattern.len();
    let n = text.len();
    for (i, slot) in row.iter_mut().enumerate() {
        *slot = i as u32;
    }
    for y in 1..=m {
        row[0] = y as u32;
        let mut previous = (y - 1) as u32;
        let mut best = y as u32;
        let a = folded(pattern[y - 1], insensitive);
        for x in 1..=n {
            let old = row[x];
            let b = folded(text[x - 1], insensitive);
            row[x] = if allow_replacements {
                (previous + u32::from(a != b))
                    .min(row[x - 1] + 1)
                    .min(row[x] + 1)
            } else if a == b {
                previous
            } else {
                row[x - 1].min(row[x]) + 1
            };
            previous = old;
            best = best.min(row[x]);
        }
        if max_distance != 0 && best > max_distance {
            return max_distance.wrapping_add(1);
        }
    }
    row[n]
}

#[inline(never)]
fn scalar_dp(
    pattern: &[u8],
    text: &[u8],
    allow_replacements: bool,
    insensitive: bool,
    max_distance: u32,
) -> u32 {
    let n = text.len();
    if n <= 64 {
        let mut row = [0u32; 65];
        return scalar_rows(
            pattern,
            text,
            &mut row[..=n],
            allow_replacements,
            max_distance,
            insensitive,
        );
    }
    let count = n.checked_add(1).unwrap_or_else(|| unsafe { abort() });
    let bytes = count
        .checked_mul(core::mem::size_of::<u32>())
        .unwrap_or_else(|| unsafe { abort() });
    let ptr = unsafe { malloc(bytes) }.cast::<u32>();
    if ptr.is_null() {
        unsafe { abort() };
    }
    unsafe { ptr.write_bytes(0, count) };
    let row = unsafe { core::slice::from_raw_parts_mut(ptr, count) };
    let result = scalar_rows(
        pattern,
        text,
        row,
        allow_replacements,
        max_distance,
        insensitive,
    );
    unsafe { free(ptr.cast()) };
    result
}

#[inline]
fn edit_distance_core(
    a: &[u8],
    b: &[u8],
    allow_replacements: bool,
    insensitive: bool,
    max_distance: u32,
) -> Option<u32> {
    if max_distance != 0 {
        let diff = a.len().abs_diff(b.len());
        if diff > max_distance as usize {
            return Some(max_distance.wrapping_add(1));
        }
        // The C++ early-exit checks the row minimum for the original From/To
        // orientation, so do not swap the strings on the bounded path.
        return Some(scalar_dp(
            a,
            b,
            allow_replacements,
            insensitive,
            max_distance,
        ));
    }
    let (pattern, text) = if a.len() <= b.len() { (a, b) } else { (b, a) };
    let m = pattern.len();
    let n = text.len();
    let total = m.checked_add(n)?;
    if total > u32::MAX as usize {
        return None;
    }
    let distance = if m == 0 {
        n as u32
    } else if m > MAX_BITS {
        scalar_dp(pattern, text, allow_replacements, insensitive, 0)
    } else if allow_replacements && m <= 8 {
        myers8(pattern, text, insensitive)
    } else if allow_replacements {
        myers(pattern, text, insensitive)
    } else {
        total as u32 - 2 * lcs(pattern, text, insensitive)
    };
    Some(distance)
}

/// Computes the Levenshtein distance between two byte strings.
///
/// Inputs whose shorter side fits one machine word use bit-parallel Myers or
/// LCS; longer inputs use a scalar dynamic-programming fallback.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_edit_distance(
    a: *const u8,
    a_len: usize,
    b: *const u8,
    b_len: usize,
    allow_replacements: bool,
    insensitive: bool,
    max_distance: u32,
) -> u32 {
    let a = unsafe { bytes(a, a_len) };
    let b = unsafe { bytes(b, b_len) };
    match edit_distance_core(a, b, allow_replacements, insensitive, max_distance) {
        Some(distance) => distance,
        None => unsafe { abort() },
    }
}

#[inline]
fn find_byte_core(hay: &[u8], start: usize, byte: u8) -> usize {
    if start >= hay.len() {
        return NONE;
    }
    let ptr = unsafe { memchr(hay.as_ptr().add(start), byte as i32, hay.len() - start) };
    if ptr.is_null() {
        NONE
    } else {
        (ptr as usize) - (hay.as_ptr() as usize)
    }
}

#[inline]
fn find_core(hay: &[u8], needle: &[u8], from: usize) -> usize {
    if from > hay.len() {
        return NONE;
    }
    let n = needle.len();
    if n == 0 {
        return from;
    }
    if hay.len() - from < n {
        return NONE;
    }
    if n == 1 {
        return find_byte_core(hay, from, needle[0]);
    }
    let last = hay.len() - n;
    let mut i = from;
    loop {
        i = find_byte_core(hay, i, needle[0]);
        if i == NONE || i > last {
            return NONE;
        }
        if hay[i + n - 1] == needle[n - 1] && hay[i..i + n] == *needle {
            return i;
        }
        i += 1;
    }
}

#[inline]
fn rfind_core(hay: &[u8], needle: &[u8]) -> usize {
    if needle.is_empty() {
        return hay.len();
    }
    if needle.len() > hay.len() {
        return NONE;
    }
    let n = needle.len();
    let last = hay.len() - n;
    if n == 1 {
        return find_last_impl(hay, needle, hay.len(), false);
    }
    let first = needle[0];
    let mut end = last + 1;
    loop {
        let idx = find_last_impl(hay, &[first], end, false);
        if idx == NONE {
            return NONE;
        }
        if &hay[idx..idx + n] == needle {
            return idx;
        }
        if idx == 0 {
            return NONE;
        }
        end = idx;
    }
}

/// Finds the last occurrence of `needle` in `hay`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_rfind(
    hay: *const u8,
    hay_len: usize,
    needle: *const u8,
    needle_len: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let needle = unsafe { bytes(needle, needle_len) };
    rfind_core(hay, needle)
}

#[inline]
fn count_two(hay: &[u8], needle: &[u8]) -> usize {
    let pattern = u16::from_ne_bytes([needle[0], needle[1]]);
    let mut count = 0;
    let mut i = 0;
    while i + 2 <= hay.len() {
        let pair = unsafe { core::ptr::read_unaligned(hay.as_ptr().add(i).cast::<u16>()) };
        if pair == pattern {
            count += 1;
            i += 2;
        } else {
            i += 1;
        }
    }
    count
}

#[inline]
fn count_core(hay: &[u8], needle: &[u8]) -> usize {
    if needle.is_empty() || needle.len() > hay.len() {
        return 0;
    }
    let n = needle.len();
    let mut count = 0;
    let mut pos = 0;
    if n == 1 {
        while pos < hay.len() {
            let found = find_core(hay, needle, pos);
            if found == NONE {
                break;
            }
            count += 1;
            pos = found + 1;
        }
        return count;
    }
    let first = find_core(hay, needle, 0);
    if first == NONE {
        return 0;
    }
    let second = find_core(hay, needle, first + 1);
    if second != NONE && second - first <= 32 {
        if n == 2 {
            return count_two(hay, needle);
        }
        let mut i = 0;
        while i + n <= hay.len() {
            if hay[i] == needle[0] && &hay[i..i + n] == needle {
                count += 1;
                i += n;
            } else {
                i += 1;
            }
        }
        return count;
    }
    loop {
        let found = find_core(hay, needle, pos);
        if found == NONE {
            break;
        }
        count += 1;
        pos = found + n;
    }
    count
}

/// Counts non-overlapping occurrences of `needle`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_count(
    hay: *const u8,
    hay_len: usize,
    needle: *const u8,
    needle_len: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let needle = unsafe { bytes(needle, needle_len) };
    count_core(hay, needle)
}

fn autosense_radix(data: &[u8]) -> (u32, usize) {
    if data.is_empty() {
        return (10, 0);
    }
    if data.len() >= 2 && data[0] == b'0' && (data[1] == b'x' || data[1] == b'X') {
        return (16, 2);
    }
    if data.len() >= 2 && data[0] == b'0' && (data[1] == b'b' || data[1] == b'B') {
        return (2, 2);
    }
    if data.len() >= 2 && data[0] == b'0' && data[1] == b'o' {
        return (8, 2);
    }
    if data.len() > 1 && data[0] == b'0' && data[1].is_ascii_digit() {
        return (8, 1);
    }
    (10, 0)
}

#[inline]
fn digit_value(byte: u8) -> u32 {
    match byte {
        b'0'..=b'9' => (byte - b'0') as u32,
        b'a'..=b'z' => (byte - b'a') as u32 + 10,
        b'A'..=b'Z' => (byte - b'A') as u32 + 10,
        _ => 36,
    }
}

fn consume_unsigned_scalar(data: &[u8], radix: u32, result: &mut u64) -> (bool, usize) {
    let mut consumed = 0;
    while consumed < data.len() {
        let value = digit_value(data[consumed]);
        if value >= radix {
            break;
        }
        let (mul, overflow_mul) = result.overflowing_mul(radix as u64);
        let (add, overflow_add) = mul.overflowing_add(value as u64);
        *result = add;
        consumed += 1;
        if overflow_mul || overflow_add {
            return (true, consumed);
        }
    }
    (false, consumed)
}

fn consume_unsigned_raw(data: &[u8], radix: u32, result: &mut u64) -> (bool, usize) {
    *result = 0;
    let chunk_len = match radix {
        10 | 16 => 8,
        _ => 0,
    };
    let mut consumed = 0;
    if chunk_len != 0 {
        let multiplier = if radix == 10 { 100_000_000 } else { 1u64 << 32 };
        while consumed + chunk_len <= data.len() {
            let word = u64::from_le_bytes(
                data[consumed..consumed + 8]
                    .try_into()
                    .expect("eight bytes"),
            );
            if word == 0x3030_3030_3030_3030 {
                let (mul, overflow_mul) = result.overflowing_mul(multiplier);
                if overflow_mul {
                    let (_, _) = consume_unsigned_scalar(&data[consumed..], radix, result);
                    return (true, 0);
                }
                *result = mul;
                consumed += chunk_len;
                continue;
            }
            let mut chunk = 0u64;
            let mut valid = true;
            for k in 0..chunk_len {
                let value = digit_value(data[consumed + k]);
                if value >= radix {
                    valid = false;
                    break;
                }
                chunk = chunk * radix as u64 + value as u64;
            }
            if !valid {
                break;
            }
            let base = *result;
            let (mul, overflow_mul) = base.overflowing_mul(multiplier);
            let (add, overflow_add) = mul.overflowing_add(chunk);
            if overflow_mul || overflow_add {
                *result = base;
                let (_, _) = consume_unsigned_scalar(&data[consumed..], radix, result);
                return (true, 0);
            }
            *result = add;
            consumed += chunk_len;
        }
    }
    let (overflow, tail) = consume_unsigned_scalar(&data[consumed..], radix, result);
    if overflow {
        return (true, 0);
    }
    (consumed + tail == 0, consumed + tail)
}

/// Autosenses the radix and advances past a base prefix.
///
/// # Safety
///
/// The pointer/length pair must describe a readable byte range.
#[unsafe(no_mangle)]
#[allow(unsafe_op_in_unsafe_fn)]
pub unsafe extern "C" fn llvm_stringref_autosense(data: *mut *const u8, len: *mut usize) -> u32 {
    let input = unsafe { bytes(*data, *len) };
    let (radix, skip) = autosense_radix(input);
    unsafe {
        *data = (*data).cast::<u8>().add(skip);
        *len -= skip;
    }
    radix
}

/// Parses an unsigned integer, advancing past the consumed bytes.
///
/// # Safety
///
/// The pointer/length pair must describe a readable byte range.
#[unsafe(no_mangle)]
#[allow(unsafe_op_in_unsafe_fn)]
pub unsafe extern "C" fn llvm_stringref_consume_unsigned(
    data: *mut *const u8,
    len: *mut usize,
    radix: u32,
    result: *mut u64,
) -> bool {
    let mut input = unsafe { bytes(*data, *len) };
    let mut radix = radix;
    if radix == 0 {
        let (detected, skip) = autosense_radix(input);
        radix = detected;
        input = &input[skip..];
        unsafe {
            *data = (*data).cast::<u8>().add(skip);
            *len -= skip;
        }
    }
    if input.is_empty() {
        return true;
    }
    let mut value = 0;
    let (failed, consumed) = consume_unsigned_raw(input, radix, &mut value);
    unsafe { *result = value };
    if failed {
        return true;
    }
    unsafe {
        *data = (*data).cast::<u8>().add(consumed);
        *len -= consumed;
    }
    false
}

/// Parses a signed integer, advancing past the consumed bytes.
///
/// # Safety
///
/// The pointer/length pair must describe a readable byte range.
#[unsafe(no_mangle)]
#[allow(unsafe_op_in_unsafe_fn)]
pub unsafe extern "C" fn llvm_stringref_consume_signed(
    data: *mut *const u8,
    len: *mut usize,
    radix: u32,
    result: *mut i64,
) -> bool {
    let input = unsafe { bytes(*data, *len) };
    if !input.starts_with(b"-") {
        let mut data2 = *data;
        let mut len2 = *len;
        let mut value = 0u64;
        let failed =
            unsafe { llvm_stringref_consume_unsigned(&mut data2, &mut len2, radix, &mut value) };
        unsafe {
            *data = data2;
            *len = len2;
            *result = value as i64;
        }
        if failed || (value as i64) < 0 {
            return true;
        }
        return false;
    }
    let mut data2: *const u8 = unsafe { (*data).cast::<u8>().add(1) };
    let mut len2 = *len - 1;
    let mut value = 0u64;
    let failed =
        unsafe { llvm_stringref_consume_unsigned(&mut data2, &mut len2, radix, &mut value) };
    let signed = (value as i128).wrapping_neg() as i64;
    unsafe { *result = signed };
    if failed || signed > 0 {
        return true;
    }
    unsafe {
        *data = data2;
        *len = len2;
    }
    false
}

/// Finds the first occurrence of `needle` in `hay` at or after `from`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find(
    hay: *const u8,
    hay_len: usize,
    needle: *const u8,
    needle_len: usize,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let needle = unsafe { bytes(needle, needle_len) };
    find_core(hay, needle, from)
}

#[inline]
fn lower_byte(byte: u8) -> u8 {
    byte.to_ascii_lowercase()
}

#[inline]
fn find_insensitive_char_core(hay: &[u8], from: usize, c: u8) -> usize {
    if from >= hay.len() {
        return NONE;
    }
    let lower = lower_byte(c);
    let upper = c.to_ascii_uppercase();
    let a = find_byte_core(hay, from, lower);
    if lower == upper {
        return a;
    }
    let b = find_byte_core(hay, from, upper);
    match (a, b) {
        (NONE, NONE) => NONE,
        (NONE, _) => b,
        (_, NONE) => a,
        _ => a.min(b),
    }
}

#[inline]
fn rfind_insensitive_char_core(hay: &[u8], from: usize, c: u8) -> usize {
    let end = from.min(hay.len());
    if end == 0 {
        return NONE;
    }
    let lower = lower_byte(c);
    let upper = c.to_ascii_uppercase();
    let chars = [lower, upper];
    let count = if lower == upper { 1 } else { 2 };
    find_last_impl(hay, &chars[..count], end, false)
}

#[inline]
fn eq_insensitive(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len()
        && a.iter()
            .zip(b)
            .all(|(&x, &y)| lower_byte(x) == lower_byte(y))
}

#[inline]
fn find_insensitive_core(hay: &[u8], needle: &[u8], from: usize) -> usize {
    let n = needle.len();
    if n == 0 {
        return from;
    }
    if from > hay.len() || hay.len() - from < n {
        return NONE;
    }
    let last = hay.len() - n;
    let first = needle[0];
    let lower = lower_byte(first);
    let upper = first.to_ascii_uppercase();
    let mut i = from;
    loop {
        while i <= last {
            let byte = hay[i];
            if byte == lower || byte == upper {
                break;
            }
            i += 1;
        }
        if i > last {
            return NONE;
        }
        if eq_insensitive(&hay[i..i + n], needle) {
            return i;
        }
        i += 1;
    }
}

#[inline]
fn rfind_insensitive_core(hay: &[u8], needle: &[u8]) -> usize {
    let n = needle.len();
    if n > hay.len() {
        return NONE;
    }
    if n == 0 {
        return hay.len();
    }
    let last = hay.len() - n;
    let mut end = last + 1;
    loop {
        let i = rfind_insensitive_char_core(hay, end, needle[0]);
        if i == NONE {
            return NONE;
        }
        if eq_insensitive(&hay[i..i + n], needle) {
            return i;
        }
        end = i;
    }
}

/// Finds the first case-insensitive byte match.
///
/// # Safety
///
/// The pointer/length pair must describe a readable byte range.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find_insensitive_char(
    hay: *const u8,
    hay_len: usize,
    c: u8,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    find_insensitive_char_core(hay, from, c)
}

/// Finds the first case-insensitive occurrence of `needle`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_find_insensitive(
    hay: *const u8,
    hay_len: usize,
    needle: *const u8,
    needle_len: usize,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let needle = unsafe { bytes(needle, needle_len) };
    find_insensitive_core(hay, needle, from)
}

/// Finds the last case-insensitive byte match before `from`.
///
/// # Safety
///
/// The pointer/length pair must describe a readable byte range.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_rfind_insensitive_char(
    hay: *const u8,
    hay_len: usize,
    c: u8,
    from: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    rfind_insensitive_char_core(hay, from, c)
}

/// Finds the last case-insensitive occurrence of `needle`.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_rfind_insensitive(
    hay: *const u8,
    hay_len: usize,
    needle: *const u8,
    needle_len: usize,
) -> usize {
    let hay = unsafe { bytes(hay, hay_len) };
    let needle = unsafe { bytes(needle, needle_len) };
    rfind_insensitive_core(hay, needle)
}

#[inline(always)]
fn compare_insensitive_core(a: &[u8], b: &[u8]) -> i32 {
    let n = a.len().min(b.len());
    let mut i = 0;
    #[cfg(target_arch = "x86_64")]
    if n >= 32 && avx2::available() {
        i = unsafe { avx2::compare_insensitive(a.as_ptr(), b.as_ptr(), n) };
    }
    while i < n {
        let x = lower_byte(unsafe { *a.get_unchecked(i) });
        let y = lower_byte(unsafe { *b.get_unchecked(i) });
        if x != y {
            return if x < y { -1 } else { 1 };
        }
        i += 1;
    }
    if a.len() == b.len() {
        0
    } else if a.len() < b.len() {
        -1
    } else {
        1
    }
}

/// Compares two byte ranges ASCII-case-insensitively.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_compare_insensitive(
    a: *const u8,
    a_len: usize,
    b: *const u8,
    b_len: usize,
) -> i32 {
    let a = unsafe { bytes(a, a_len) };
    let b = unsafe { bytes(b, b_len) };
    compare_insensitive_core(a, b)
}

#[inline]
fn compare_numeric_core(a: &[u8], b: &[u8]) -> i32 {
    let min = a.len().min(b.len());
    let mut i = 0;
    while i < min {
        if a[i].is_ascii_digit() && b[i].is_ascii_digit() {
            let end_a = {
                #[cfg(target_arch = "x86_64")]
                if a.len() - i >= 32 && avx2::available() {
                    unsafe { avx2::digit_run_end(a.as_ptr(), i, a.len()) }
                } else {
                    let mut j = i;
                    while j < a.len() && a[j].is_ascii_digit() {
                        j += 1;
                    }
                    j
                }
            };
            let end_b = {
                #[cfg(target_arch = "x86_64")]
                if b.len() - i >= 32 && avx2::available() {
                    unsafe { avx2::digit_run_end(b.as_ptr(), i, b.len()) }
                } else {
                    let mut j = i;
                    while j < b.len() && b[j].is_ascii_digit() {
                        j += 1;
                    }
                    j
                }
            };
            if end_a < end_b {
                return -1;
            }
            if end_b < end_a {
                return 1;
            }
            match a[i..end_a].cmp(&b[i..end_b]) {
                core::cmp::Ordering::Less => return -1,
                core::cmp::Ordering::Greater => return 1,
                core::cmp::Ordering::Equal => {}
            }
            i = end_a;
            continue;
        }
        if a[i] != b[i] {
            return if a[i] < b[i] { -1 } else { 1 };
        }
        i += 1;
    }
    if a.len() == b.len() {
        0
    } else if a.len() < b.len() {
        -1
    } else {
        1
    }
}

/// Compares strings with embedded digit runs treated as numbers.
///
/// # Safety
///
/// The pointer/length pairs must describe readable byte ranges.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_compare_numeric(
    a: *const u8,
    a_len: usize,
    b: *const u8,
    b_len: usize,
) -> i32 {
    let a = unsafe { bytes(a, a_len) };
    let b = unsafe { bytes(b, b_len) };
    compare_numeric_core(a, b)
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

    fn ref_edit_distance(
        a: &[u8],
        b: &[u8],
        allow_replacements: bool,
        insensitive: bool,
        max_distance: u32,
    ) -> u32 {
        let m = a.len();
        let n = b.len();
        let diff = m.abs_diff(n);
        if max_distance != 0 && diff > max_distance as usize {
            return max_distance.wrapping_add(1);
        }
        let mut row: Vec<u32> = (0..=n as u32).collect();
        for y in 1..=m {
            row[0] = y as u32;
            let mut previous = (y - 1) as u32;
            let mut best = y as u32;
            for x in 1..=n {
                let old = row[x];
                let ca = if insensitive {
                    a[y - 1].to_ascii_lowercase()
                } else {
                    a[y - 1]
                };
                let cb = if insensitive {
                    b[x - 1].to_ascii_lowercase()
                } else {
                    b[x - 1]
                };
                row[x] = if allow_replacements {
                    (previous + u32::from(ca != cb))
                        .min(row[x - 1] + 1)
                        .min(row[x] + 1)
                } else if ca == cb {
                    previous
                } else {
                    row[x - 1].min(row[x]) + 1
                };
                previous = old;
                best = best.min(row[x]);
            }
            if max_distance != 0 && best > max_distance {
                return max_distance.wrapping_add(1);
            }
        }
        row[n]
    }

    #[test]
    fn edit_distance_matches_dp() {
        let mut state = 0x1234_5678_9abc_def0u64;
        let mut next = || {
            state = state.wrapping_mul(6364136223846793005).wrapping_add(1);
            state
        };
        for case in 0..4000 {
            let alen = (next() % 65) as usize;
            let blen = (next() % 65) as usize;
            let mut a = vec![0u8; alen];
            let mut b = vec![0u8; blen];
            for byte in &mut a {
                *byte = b"abcXYZ019 "[(next() % 10) as usize];
            }
            for byte in &mut b {
                *byte = b"abcXYZ019 "[(next() % 10) as usize];
            }
            for allow in [false, true] {
                for insensitive in [false, true] {
                    let maxes = [0, 1, 2, 4, 8, 32, 64, 1000];
                    let max = maxes[case % maxes.len()];
                    let got = edit_distance_core(&a, &b, allow, insensitive, max).unwrap();
                    let want = ref_edit_distance(&a, &b, allow, insensitive, max);
                    assert_eq!(
                        got, want,
                        "case {case} allow {allow} ins {insensitive} max {max} a={a:?} b={b:?}"
                    );
                }
            }
        }
    }

    #[test]
    fn edit_distance_long_matches_dp() {
        let mut state = 0x0bad_c0de_dead_beefu64;
        let mut next = || {
            state = state.wrapping_mul(6364136223846793005).wrapping_add(1);
            state
        };
        for _ in 0..300 {
            let alen = 65 + (next() % 136) as usize;
            let blen = 65 + (next() % 136) as usize;
            let mut a = vec![0u8; alen];
            let mut b = vec![0u8; blen];
            for byte in &mut a {
                *byte = b"abcXYZ019 "[(next() % 10) as usize];
            }
            for byte in &mut b {
                *byte = b"abcXYZ019 "[(next() % 10) as usize];
            }
            for allow in [false, true] {
                for insensitive in [false, true] {
                    let max = [0, 3, 16][(next() % 3) as usize];
                    let got = edit_distance_core(&a, &b, allow, insensitive, max).unwrap();
                    let want = ref_edit_distance(&a, &b, allow, insensitive, max);
                    assert_eq!(got, want);
                }
            }
        }
    }

    #[test]
    fn edit_distance_long_inputs() {
        let a = vec![b'a'; 65];
        let b = vec![b'b'; 65];
        assert_eq!(edit_distance_core(&a, &b, true, false, 0), Some(65));
        assert_eq!(edit_distance_core(&a, &b[..64], true, false, 0), Some(65));
        assert_eq!(edit_distance_core(&a, &b, false, false, 0), Some(130));
    }

    #[test]
    fn insensitive_compare_matches_naive() {
        let cases: &[(&[u8], &[u8])] = &[
            (b"", b""),
            (b"abc", b"ABC"),
            (b"abc", b"abd"),
            (b"ABC", b"abc"),
            (b"abc", b"ab"),
            (b"ab", b"abc"),
            (b"aBcDeF", b"AbCdEf"),
            (b"z", b"A"),
            (b"\xffA", b"\xffa"),
        ];
        for &(a, b) in cases {
            let got = compare_insensitive_core(a, b);
            let want = {
                let n = a.len().min(b.len());
                let mut r = 0;
                for i in 0..n {
                    let x = lower_byte(a[i]);
                    let y = lower_byte(b[i]);
                    if x != y {
                        r = if x < y { -1 } else { 1 };
                        break;
                    }
                }
                if r == 0 {
                    if a.len() == b.len() {
                        0
                    } else if a.len() < b.len() {
                        -1
                    } else {
                        1
                    }
                } else {
                    r
                }
            };
            assert_eq!(got, want, "a={a:?} b={b:?}");
        }
        let long_a = vec![b'a'; 100];
        let mut long_b = long_a.clone();
        long_b[99] = b'B';
        assert_eq!(compare_insensitive_core(&long_a, &long_b), -1);
    }

    #[test]
    fn insensitive_find_matches_naive() {
        let hay = b"AbCxxabcABc";
        let needles = [
            b"".as_slice(),
            b"abc".as_slice(),
            b"ABC".as_slice(),
            b"ab".as_slice(),
            b"zz".as_slice(),
        ];
        for needle in needles {
            for from in 0..=hay.len() + 1 {
                let got = find_insensitive_core(hay, needle, from);
                let mut want = NONE;
                if needle.is_empty() {
                    want = from;
                } else if from <= hay.len() {
                    for i in from..=hay.len().saturating_sub(needle.len()) {
                        if eq_insensitive(&hay[i..i + needle.len()], needle) {
                            want = i;
                            break;
                        }
                    }
                }
                assert_eq!(got, want, "needle={needle:?} from={from}");
            }
            let got = rfind_insensitive_core(hay, needle);
            let mut want = NONE;
            if needle.is_empty() {
                want = hay.len();
            } else if needle.len() <= hay.len() {
                for i in (0..=hay.len() - needle.len()).rev() {
                    if eq_insensitive(&hay[i..i + needle.len()], needle) {
                        want = i;
                        break;
                    }
                }
            }
            assert_eq!(got, want, "rfind needle={needle:?}");
        }
        for c in [b'a', b'A', b'z', b'0', 0xff] {
            for from in 0..=hay.len() + 1 {
                let got = find_insensitive_char_core(hay, from, c);
                let want = hay
                    .iter()
                    .enumerate()
                    .skip(from)
                    .find(|&(_, &b)| lower_byte(b) == lower_byte(c))
                    .map(|(i, _)| i)
                    .unwrap_or(NONE);
                assert_eq!(got, want, "char={c} from={from}");
                let got = rfind_insensitive_char_core(hay, from, c);
                let want = hay
                    .iter()
                    .enumerate()
                    .take(from.min(hay.len()))
                    .rev()
                    .find(|&(_, &b)| lower_byte(b) == lower_byte(c))
                    .map(|(i, _)| i)
                    .unwrap_or(NONE);
                assert_eq!(got, want, "rchar={c} from={from}");
            }
        }
    }

    #[test]
    fn rfind_matches_naive() {
        let cases: &[(&[u8], &[u8])] = &[
            (b"", b""),
            (b"abc", b""),
            (b"abc", b"c"),
            (b"abcabc", b"bc"),
            (b"abcabc", b"abc"),
            (b"aaaa", b"aa"),
            (b"abc", b"z"),
            (b"abc", b"abcd"),
            (b"\xffA\xff", b"\xff"),
        ];
        for &(hay, needle) in cases {
            let mut want = NONE;
            if needle.is_empty() {
                want = hay.len();
            } else if needle.len() <= hay.len() {
                for i in (0..=hay.len() - needle.len()).rev() {
                    if &hay[i..i + needle.len()] == needle {
                        want = i;
                        break;
                    }
                }
            }
            assert_eq!(
                rfind_core(hay, needle),
                want,
                "hay={hay:?} needle={needle:?}"
            );
        }
    }

    #[test]
    fn compare_numeric_matches_naive() {
        let cases: &[(&[u8], &[u8])] = &[
            (b"", b""),
            (b"abc10", b"abc2"),
            (b"abc2", b"abc10"),
            (b"abc10", b"abc10"),
            (b"a01", b"a1"),
            (b"a1", b"a01"),
            (b"a1b", b"a1a"),
            (b"a1", b"a1b"),
            (b"a123x", b"a123y"),
            (b"a999", b"a1000"),
        ];
        for &(a, b) in cases {
            let got = compare_numeric_core(a, b);
            let want = {
                let min = a.len().min(b.len());
                let mut i = 0;
                let mut r = 0;
                while i < min {
                    if a[i].is_ascii_digit() && b[i].is_ascii_digit() {
                        let mut j = i + 1;
                        loop {
                            let ld = j < a.len() && a[j].is_ascii_digit();
                            let rd = j < b.len() && b[j].is_ascii_digit();
                            if ld != rd {
                                r = if rd { -1 } else { 1 };
                                break;
                            }
                            if !rd {
                                break;
                            }
                            j += 1;
                        }
                        if r != 0 {
                            break;
                        }
                        r = match a[i..j].cmp(&b[i..j]) {
                            core::cmp::Ordering::Less => -1,
                            core::cmp::Ordering::Greater => 1,
                            core::cmp::Ordering::Equal => 0,
                        };
                        if r != 0 {
                            break;
                        }
                        i = j;
                        continue;
                    }
                    if a[i] != b[i] {
                        r = if a[i] < b[i] { -1 } else { 1 };
                        break;
                    }
                    i += 1;
                }
                if r == 0 {
                    if a.len() == b.len() {
                        0
                    } else if a.len() < b.len() {
                        -1
                    } else {
                        1
                    }
                } else {
                    r
                }
            };
            assert_eq!(got, want, "a={a:?} b={b:?}");
        }
    }

    #[test]
    fn count_matches_naive() {
        let cases: &[(&[u8], &[u8])] = &[
            (b"", b""),
            (b"abc", b""),
            (b"aaaa", b"aa"),
            (b"ababab", b"ab"),
            (b"abcabc", b"bc"),
            (b"abc", b"z"),
            (b"abc", b"abcd"),
        ];
        for &(hay, needle) in cases {
            let mut want = 0;
            let mut pos = 0;
            while !needle.is_empty() && pos + needle.len() <= hay.len() {
                if &hay[pos..pos + needle.len()] == needle {
                    want += 1;
                    pos += needle.len();
                } else {
                    pos += 1;
                }
            }
            assert_eq!(
                count_core(hay, needle),
                want,
                "hay={hay:?} needle={needle:?}"
            );
        }
    }

    #[test]
    #[allow(clippy::type_complexity)]
    fn parse_unsigned_matches_cases() {
        let cases: &[(&[u8], u32, Option<(u64, usize)>)] = &[
            (b"", 10, None),
            (b"0", 10, Some((0, 1))),
            (b"42", 10, Some((42, 2))),
            (b"0x2a", 0, Some((42, 4))),
            (b"0X2A", 0, Some((42, 4))),
            (b"052", 0, Some((42, 3))),
            (b"0b101", 0, Some((5, 5))),
            (b"0o52", 0, Some((42, 4))),
            (b"2a", 16, Some((42, 2))),
            (b"2A", 16, Some((42, 2))),
            (b"42x", 10, Some((42, 2))),
            (b"x", 10, None),
            (b"2", 2, None),
        ];
        for &(input, radix, expected) in cases {
            let mut data = input.as_ptr();
            let mut len = input.len();
            let mut value = 0u64;
            let failed =
                unsafe { llvm_stringref_consume_unsigned(&mut data, &mut len, radix, &mut value) };
            let got = if failed {
                None
            } else {
                Some((value, input.len() - len))
            };
            assert_eq!(got, expected, "input={input:?} radix={radix}");
        }
    }

    #[test]
    fn parse_signed_matches_cases() {
        let cases: &[(&[u8], i64, usize)] = &[
            (b"42", 42, 2),
            (b"-42", -42, 3),
            (b"-0", 0, 2),
            (b"-9223372036854775808", i64::MIN, 20),
        ];
        for &(input, want, consumed) in cases {
            let mut data = input.as_ptr();
            let mut len = input.len();
            let mut value = 0i64;
            let failed =
                unsafe { llvm_stringref_consume_signed(&mut data, &mut len, 10, &mut value) };
            assert!(!failed, "input={input:?}");
            assert_eq!(value, want, "input={input:?}");
            assert_eq!(input.len() - len, consumed, "input={input:?}");
        }
    }

    #[test]
    fn find_matches_naive() {
        let hay = b"xxabcxxabcdxx";
        for needle in [
            b"".as_slice(),
            b"x".as_slice(),
            b"xx".as_slice(),
            b"abc".as_slice(),
            b"abcd".as_slice(),
            b"zz".as_slice(),
        ] {
            for from in 0..=hay.len() + 1 {
                let got = find_core(hay, needle, from);
                let mut want = NONE;
                if from <= hay.len() {
                    if needle.is_empty() {
                        want = from;
                    } else {
                        for i in from..=hay.len().saturating_sub(needle.len()) {
                            if i + needle.len() <= hay.len() && &hay[i..i + needle.len()] == needle
                            {
                                want = i;
                                break;
                            }
                        }
                    }
                }
                assert_eq!(got, want, "needle={needle:?} from={from}");
            }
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
