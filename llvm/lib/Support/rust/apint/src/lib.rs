#![cfg_attr(not(test), no_std)]
#![allow(unsafe_op_in_unsafe_fn)]

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe extern "C" {
        fn abort() -> !;
    }
    unsafe { abort() }
}

const MAX_WORDS: usize = 16384;

/// Parses leading radix-10 or radix-36 digits into little-endian APInt limbs.
///
/// Returns the number of digits consumed, or zero when the value overflows the
/// destination. The caller supplies the destination width in words.
///
/// # Safety
///
/// `src` must describe `src_len` readable bytes and `out` must have room for
/// `words_len` writable words.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringref_consume_integer_radix(
    src: *const u8,
    src_len: usize,
    radix: u32,
    out: *mut u64,
    words_len: usize,
) -> usize {
    let chunk_limit = match radix {
        2 => 63usize,
        8 => 21usize,
        10 => 19usize,
        16 => 15usize,
        36 => 12usize,
        _ => return 0,
    };
    if words_len == 0 {
        return 0;
    }
    let bytes = unsafe { core::slice::from_raw_parts(src, src_len) };
    let mut pos = 0usize;
    let mut consumed = 0usize;
    let mut active_words = 0usize;
    while pos < bytes.len() {
        let mut chunk = 0u64;
        let mut n = 0usize;
        while n < chunk_limit && pos < bytes.len() {
            let b = bytes[pos];
            let digit = match b {
                b'0'..=b'9' => (b - b'0') as u32,
                b'a'..=b'z' => (b - b'a') as u32 + 10,
                b'A'..=b'Z' => (b - b'A') as u32 + 10,
                _ => break,
            };
            if digit >= radix {
                break;
            }
            chunk = chunk * radix as u64 + digit as u64;
            pos += 1;
            n += 1;
        }
        if n == 0 {
            break;
        }
        let mut mul = 1u64;
        for _ in 0..n {
            mul *= radix as u64;
        }
        let mut carry = chunk as u128;
        let mut w = 0usize;
        while w < active_words || carry != 0 {
            if w == words_len {
                return 0;
            }
            let cur = unsafe { *out.add(w) } as u128 * mul as u128 + carry;
            unsafe { *out.add(w) = cur as u64 };
            carry = cur >> 64;
            w += 1;
        }
        active_words = w;
        consumed += n;
    }
    consumed
}

/// Formats a non-negative little-endian APInt in a supported radix.
///
/// Returns the number of bytes written, or zero when the input is too wide,
/// the radix is unsupported, or the output buffer is too small. The caller
/// owns `out`.
///
/// # Safety
///
/// `words` must describe `words_len` readable words, and `out` must have room
/// for `cap` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_apint_to_string_radix(
    words: *const u64,
    words_len: usize,
    radix: u32,
    grouping: u32,
    upper: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    if words_len == 0 || words_len > MAX_WORDS {
        return 0;
    }
    let mut limbs = [0u64; MAX_WORDS];
    for (i, limb) in limbs.iter_mut().enumerate().take(words_len) {
        *limb = unsafe { *words.add(i) };
    }
    match radix {
        2 => unsafe { format_binary(&limbs, words_len, grouping, out, cap) },
        8 => unsafe { format_octal(&limbs, words_len, grouping, out, cap) },
        10 => unsafe {
            format_limbs::<10, 10_000_000_000_000_000_000, 19>(
                &mut limbs, words_len, grouping, upper, out, cap,
            )
        },
        16 => unsafe { format_hex(&limbs, words_len, grouping, upper, out, cap) },
        36 => unsafe {
            format_limbs::<36, 4_738_381_338_321_616_896, 12>(
                &mut limbs, words_len, grouping, upper, out, cap,
            )
        },
        _ => 0,
    }
}

unsafe fn active_bits(limbs: &[u64; MAX_WORDS], words_len: usize) -> usize {
    for i in (0..words_len).rev() {
        let word = limbs[i];
        if word != 0 {
            return i * 64 + (64 - word.leading_zeros() as usize);
        }
    }
    0
}

unsafe fn extract_bits(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    bit: usize,
    width: usize,
) -> u64 {
    let word = bit / 64;
    if word >= words_len {
        return 0;
    }
    let shift = bit % 64;
    let mut value = limbs[word] >> shift;
    if shift + width > 64 && word + 1 < words_len {
        value |= limbs[word + 1] << (64 - shift);
    }
    value & ((1u64 << width) - 1)
}

unsafe fn format_pow2(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    upper: u32,
    bits_per_digit: usize,
    out: *mut u8,
    cap: usize,
) -> usize {
    const LOWER: &[u8; 16] = b"0123456789abcdef";
    const UPPER: &[u8; 16] = b"0123456789ABCDEF";
    let digits_table = if upper != 0 { UPPER } else { LOWER };
    let active = active_bits(limbs, words_len);
    let digits = if active == 0 {
        1
    } else {
        active.div_ceil(bits_per_digit)
    };
    let grouping = grouping.max(1) as usize;
    let extra = if grouping > 1 {
        (digits - 1) / grouping
    } else {
        0
    };
    if digits + extra > cap {
        return 0;
    }
    let mut o = 0usize;
    for i in 0..digits {
        if grouping > 1 && i > 0 && (digits - i) % grouping == 0 {
            *out.add(o) = b'\'';
            o += 1;
        }
        let digit_index = digits - 1 - i;
        let value = if active == 0 {
            0
        } else {
            extract_bits(
                limbs,
                words_len,
                digit_index * bits_per_digit,
                bits_per_digit,
            )
        };
        *out.add(o) = digits_table[value as usize];
        o += 1;
    }
    o
}

unsafe fn format_octal(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    format_pow2(limbs, words_len, grouping, 0, 3, out, cap)
}

unsafe fn format_hex(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    upper: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    format_pow2(limbs, words_len, grouping, upper, 4, out, cap)
}

unsafe fn format_binary(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    format_pow2(limbs, words_len, grouping, 0, 1, out, cap)
}

unsafe fn format_limbs<const RADIX: u32, const BASE: u64, const CHUNK: usize>(
    limbs: &mut [u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    upper: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    const LOWER: &[u8; 36] = b"0123456789abcdefghijklmnopqrstuvwxyz";
    const UPPER: &[u8; 36] = b"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    let digits = if upper != 0 { UPPER } else { LOWER };
    let mut words_len = words_len;
    let mut len = 0usize;
    loop {
        let mut rem = 0u64;
        let mut nonzero = false;
        for i in (0..words_len).rev() {
            let cur = ((rem as u128) << 64) | limbs[i] as u128;
            let q = (cur / BASE as u128) as u64;
            limbs[i] = q;
            rem = (cur % BASE as u128) as u64;
            if q != 0 {
                nonzero = true;
            }
        }
        if len + CHUNK > cap {
            return 0;
        }
        let mut v = rem;
        for _ in 0..CHUNK {
            *out.add(len) = digits[(v % RADIX as u64) as usize];
            v /= RADIX as u64;
            len += 1;
        }
        if !nonzero {
            break;
        }
        while words_len > 0 && limbs[words_len - 1] == 0 {
            words_len -= 1;
        }
    }
    let reversed = core::slice::from_raw_parts_mut(out, len);
    reversed.reverse();
    let mut first = 0usize;
    while first + 1 < len && reversed[first] == b'0' {
        first += 1;
    }
    let digits_len = len - first;
    let grouping = grouping.max(1) as usize;
    let extra = if grouping > 1 {
        (digits_len - 1) / grouping
    } else {
        0
    };
    let out_len = digits_len + extra;
    if out_len > cap {
        return 0;
    }
    core::ptr::copy(out.add(first), out, digits_len);
    let mut src = digits_len;
    let mut dst = out_len;
    while src > 0 {
        src -= 1;
        dst -= 1;
        *out.add(dst) = *out.add(src);
        if grouping > 1 && src > 0 && (digits_len - src) % grouping == 0 {
            dst -= 1;
            *out.add(dst) = b'\'';
        }
    }
    out_len
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decimal_chunk_crosses_word_boundary() {
        let input = b"10000000000000000000";
        let mut words = [0u64; MAX_WORDS];
        let n = unsafe {
            llvm_stringref_consume_integer_radix(
                input.as_ptr(),
                input.len(),
                10,
                words.as_mut_ptr(),
                words.len(),
            )
        };
        assert_eq!(n, input.len());
        assert_eq!(words[0], 10_000_000_000_000_000_000);
    }

    #[test]
    fn big_base10() {
        let mut words = [0u64; MAX_WORDS];
        for (i, w) in words.iter_mut().enumerate() {
            *w = 0x9e3779b97f4a7c15u64.wrapping_mul(i as u64 + 1);
        }
        let mut out = [0u8; 8194];
        let n = unsafe {
            llvm_apint_to_string_radix(words.as_ptr(), 32, 10, 1, 0, out.as_mut_ptr(), out.len())
        };
        assert!(n > 0);
    }

    #[test]
    fn max_width_octal_fits_scratch() {
        let mut words = [0u64; MAX_WORDS];
        words[0] = 1;
        words[MAX_WORDS - 1] = 1u64 << 62;
        let mut out = [0u8; 524288];
        let n = unsafe {
            llvm_apint_to_string_radix(
                words.as_ptr(),
                MAX_WORDS,
                8,
                1,
                0,
                out.as_mut_ptr(),
                out.len(),
            )
        };
        assert!(n > 349000);
        assert!(n <= out.len());
    }

    #[test]
    fn max_width_binary_fits_scratch() {
        let mut words = [0u64; MAX_WORDS];
        words[0] = 1;
        words[MAX_WORDS - 1] = 1u64 << 62;
        let mut out = [0u8; 1048576];
        let n = unsafe {
            llvm_apint_to_string_radix(
                words.as_ptr(),
                MAX_WORDS,
                2,
                1,
                0,
                out.as_mut_ptr(),
                out.len(),
            )
        };
        assert_eq!(n, MAX_WORDS * 64 - 1);
        assert_eq!(out[0], b'1');
        assert_eq!(out[n - 1], b'1');
        assert!(out[1..n - 1].iter().all(|&b| b == b'0'));
    }

    #[test]
    fn max_width_decimal_fits_scratch() {
        let mut words = [0u64; MAX_WORDS];
        words[0] = 1;
        words[MAX_WORDS - 1] = 1u64 << 62;
        let mut out = [0u8; 1048576];
        let n = unsafe {
            llvm_apint_to_string_radix(
                words.as_ptr(),
                MAX_WORDS,
                10,
                1,
                0,
                out.as_mut_ptr(),
                out.len(),
            )
        };
        assert!(n > 315000);
        assert!(n < out.len());
    }
}
