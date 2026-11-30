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

const BASE: u64 = 1_000_000_000;
const MAX_WORDS: usize = 16;

/// Formats a non-negative little-endian APInt as base-10 digits.
///
/// Returns the number of bytes written, or zero when the input is too wide or
/// the output buffer is too small. The caller owns `out`.
///
/// # Safety
///
/// `words` must describe `words_len` readable words, and `out` must have room
/// for `cap` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_apint_to_string_base10(
    words: *const u64,
    words_len: usize,
    separators: u32,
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

    let mut reversed = [0u8; 512];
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
        let mut v = rem;
        for _ in 0..9 {
            reversed[len] = b'0' + (v % 10) as u8;
            v /= 10;
            len += 1;
        }
        if !nonzero {
            break;
        }
        if len > 480 {
            return 0;
        }
    }
    reversed[..len].reverse();
    let mut first = 0usize;
    while first + 1 < len && reversed[first] == b'0' {
        first += 1;
    }
    let digits_len = len - first;
    let extra = if separators != 0 {
        (digits_len - 1) / 3
    } else {
        0
    };
    if digits_len + extra > cap {
        return 0;
    }
    let mut o = 0usize;
    for i in 0..digits_len {
        if separators != 0 && i > 0 && (digits_len - i) % 3 == 0 {
            unsafe { *out.add(o) = b'\'' };
            o += 1;
        }
        unsafe { *out.add(o) = reversed[first + i] };
        o += 1;
    }
    o
}
