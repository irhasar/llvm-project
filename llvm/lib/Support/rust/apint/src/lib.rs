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

const MAX_WORDS: usize = 4096;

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
        for w in 0..words_len {
            let cur = unsafe { *out.add(w) } as u128 * mul as u128 + carry;
            unsafe { *out.add(w) = cur as u64 };
            carry = cur >> 64;
        }
        if carry != 0 {
            return 0;
        }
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

unsafe fn format_octal(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    const SCRATCH_LEN: usize = 262144;
    let mut storage = core::mem::MaybeUninit::<[u8; SCRATCH_LEN]>::uninit();
    let reversed_ptr = storage.as_mut_ptr() as *mut u8;
    let mut len = 0usize;
    let total_bits = words_len * 64;
    let mut bit = 0usize;
    while bit < total_bits {
        let word = bit / 64;
        let shift = bit % 64;
        let mut value = limbs[word] >> shift;
        if shift > 61 && word + 1 < words_len {
            value |= limbs[word + 1] << (64 - shift);
        }
        if len + 1 > SCRATCH_LEN {
            return 0;
        }
        *reversed_ptr.add(len) = b'0' + (value & 7) as u8;
        len += 1;
        bit += 3;
    }
    let reversed = core::slice::from_raw_parts_mut(reversed_ptr, len);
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
    if digits_len + extra > cap {
        return 0;
    }
    let mut o = 0usize;
    for i in 0..digits_len {
        if grouping > 1 && i > 0 && (digits_len - i) % grouping == 0 {
            *out.add(o) = b'\'';
            o += 1;
        }
        *out.add(o) = reversed[first + i];
        o += 1;
    }
    o
}

const fn make_hex_table() -> [u32; 65536] {
    const LOWER: &[u8; 16] = b"0123456789abcdef";
    let mut table = [0u32; 65536];
    let mut value = 0usize;
    while value < 65536 {
        let mut bytes = [0u8; 4];
        let mut v = value;
        let mut i = 0usize;
        while i < 4 {
            bytes[i] = LOWER[v & 0xf];
            v >>= 4;
            i += 1;
        }
        table[value] = u32::from_le_bytes(bytes);
        value += 1;
    }
    table
}

static HEX_TABLE: [u32; 65536] = make_hex_table();

unsafe fn format_hex(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    upper: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    const SCRATCH_LEN: usize = 262144;
    let mut storage = core::mem::MaybeUninit::<[u8; SCRATCH_LEN]>::uninit();
    let reversed_ptr = storage.as_mut_ptr() as *mut u8;
    let mut len = 0usize;
    for word in limbs.iter().take(words_len) {
        let mut shift = 0usize;
        while shift < 64 {
            if len + 4 > SCRATCH_LEN {
                return 0;
            }
            let digits = HEX_TABLE[((word >> shift) & 0xffff) as usize].to_le_bytes();
            core::ptr::copy_nonoverlapping(digits.as_ptr(), reversed_ptr.add(len), 4);
            len += 4;
            shift += 16;
        }
    }
    let reversed = core::slice::from_raw_parts_mut(reversed_ptr, len);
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
    if digits_len + extra > cap {
        return 0;
    }
    let mut o = 0usize;
    for i in 0..digits_len {
        if grouping > 1 && i > 0 && (digits_len - i) % grouping == 0 {
            *out.add(o) = b'\'';
            o += 1;
        }
        let mut c = reversed[first + i];
        if upper != 0 && c > b'9' {
            c -= 32;
        }
        *out.add(o) = c;
        o += 1;
    }
    o
}

const fn make_binary_table() -> [u64; 256] {
    let mut table = [0u64; 256];
    let mut value = 0usize;
    while value < 256 {
        let mut bits = 0u64;
        let mut bit = 0usize;
        while bit < 8 {
            let digit = if value & (1 << bit) != 0 { b'1' } else { b'0' };
            bits |= (digit as u64) << (bit * 8);
            bit += 1;
        }
        table[value] = bits;
        value += 1;
    }
    table
}

static BINARY_TABLE: [u64; 256] = make_binary_table();

unsafe fn format_binary(
    limbs: &[u64; MAX_WORDS],
    words_len: usize,
    grouping: u32,
    out: *mut u8,
    cap: usize,
) -> usize {
    const SCRATCH_LEN: usize = 262144;
    let mut storage = core::mem::MaybeUninit::<[u8; SCRATCH_LEN]>::uninit();
    let reversed_ptr = storage.as_mut_ptr() as *mut u8;
    let mut len = 0usize;
    for word in limbs.iter().take(words_len) {
        let mut byte = 0usize;
        while byte < 8 {
            if len + 8 > SCRATCH_LEN {
                return 0;
            }
            let value = ((word >> (byte * 8)) & 0xff) as usize;
            let digits = BINARY_TABLE[value].to_le_bytes();
            core::ptr::copy_nonoverlapping(digits.as_ptr(), reversed_ptr.add(len), 8);
            len += 8;
            byte += 1;
        }
    }
    let reversed = core::slice::from_raw_parts_mut(reversed_ptr, len);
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
    if digits_len + extra > cap {
        return 0;
    }
    let mut o = 0usize;
    for i in 0..digits_len {
        if grouping > 1 && i > 0 && (digits_len - i) % grouping == 0 {
            *out.add(o) = b'\'';
            o += 1;
        }
        *out.add(o) = reversed[first + i];
        o += 1;
    }
    o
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
    const SCRATCH_LEN: usize = 262144;
    let mut storage = core::mem::MaybeUninit::<[u8; SCRATCH_LEN]>::uninit();
    let reversed_ptr = storage.as_mut_ptr() as *mut u8;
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
        if len + CHUNK > SCRATCH_LEN {
            return 0;
        }
        let mut v = rem;
        for _ in 0..CHUNK {
            *reversed_ptr.add(len) = digits[(v % RADIX as u64) as usize];
            v /= RADIX as u64;
            len += 1;
        }
        if !nonzero {
            break;
        }
    }
    let reversed = core::slice::from_raw_parts_mut(reversed_ptr, len);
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
    if digits_len + extra > cap {
        return 0;
    }
    let mut o = 0usize;
    for i in 0..digits_len {
        if grouping > 1 && i > 0 && (digits_len - i) % grouping == 0 {
            *out.add(o) = b'\'';
            o += 1;
        }
        *out.add(o) = reversed[first + i];
        o += 1;
    }
    o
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
        let mut out = [0u8; 262144];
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
        assert!(n > 87000);
        assert!(n <= out.len());
    }

    #[test]
    fn max_width_binary_fits_scratch() {
        let mut words = [0u64; MAX_WORDS];
        words[0] = 1;
        words[MAX_WORDS - 1] = 1u64 << 62;
        let mut out = [0u8; 262144];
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
        assert!(n > 260000);
        assert!(n <= out.len());
    }

    #[test]
    fn max_width_decimal_fits_scratch() {
        let mut words = [0u64; MAX_WORDS];
        words[0] = 1;
        words[MAX_WORDS - 1] = 1u64 << 62;
        let mut out = [0u8; 131072];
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
        assert!(n > 78000);
        assert!(n < out.len());
    }
}
