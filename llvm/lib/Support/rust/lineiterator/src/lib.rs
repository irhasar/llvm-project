//===-- lib.rs - Rust port of llvm::line_iterator -----------------*- Rust -*-===//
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
    pub(super) unsafe fn find_newline_or_nul(src: *const u8, len: usize) -> usize {
        use core::arch::x86_64::*;
        let newline = _mm256_set1_epi8(b'\n' as i8);
        let zero = _mm256_setzero_si256();
        let mut i = 0;
        while i + 32 <= len {
            let v = _mm256_loadu_si256(src.add(i).cast());
            let m = _mm256_or_si256(_mm256_cmpeq_epi8(v, newline), _mm256_cmpeq_epi8(v, zero));
            let bits = _mm256_movemask_epi8(m) as u32;
            if bits != 0 {
                return i + bits.trailing_zeros() as usize;
            }
            i += 32;
        }
        i
    }
}

#[inline(always)]
unsafe fn is_line_end(pos: *const u8) -> bool {
    unsafe { *pos == b'\n' || (*pos == b'\r' && *pos.add(1) == b'\n') }
}

#[inline(always)]
unsafe fn skip_line_end(pos: &mut *const u8) -> bool {
    if unsafe { **pos == b'\n' } {
        unsafe { *pos = pos.add(1) };
        return true;
    }
    if unsafe { **pos == b'\r' && *(*pos).add(1) == b'\n' } {
        unsafe { *pos = pos.add(2) };
        return true;
    }
    false
}

#[inline(always)]
unsafe fn find_line_end(pos: *const u8, end: *const u8) -> usize {
    let len = unsafe { end.offset_from(pos) as usize };
    let mut i = 0;
    #[cfg(target_arch = "x86_64")]
    if len >= 32 && avx2::available() {
        i = unsafe { avx2::find_newline_or_nul(pos, len) };
    }
    while i < len {
        let byte = unsafe { *pos.add(i) };
        if byte == b'\n' || byte == 0 {
            break;
        }
        i += 1;
    }
    if i < len && unsafe { *pos.add(i) == b'\n' } && i > 0 && unsafe { *pos.add(i - 1) == b'\r' } {
        i - 1
    } else {
        i
    }
}

/// Advances one `llvm::line_iterator` step.
///
/// `pos` is the current line end, `end` points at the buffer's terminating
/// NUL. Returns 1 and writes the next line range, or 0 at EOF. `line_number`
/// is updated in place.
///
/// # Safety
///
/// The range `pos..=end` must be readable, `end` must point at NUL, and the
/// output pointers must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_lineiterator_advance(
    pos_in: *const u8,
    end: *const u8,
    comment_marker: u8,
    skip_blanks: u8,
    line_number: *mut u32,
    line_start: *mut *const u8,
    line_len: *mut usize,
) -> u8 {
    let mut pos = pos_in;
    let mut number = unsafe { *line_number };

    if unsafe { skip_line_end(&mut pos) } {
        number += 1;
    }
    if skip_blanks == 0 && unsafe { is_line_end(pos) } {
        // Keep a blank line.
    } else if comment_marker == 0 {
        while unsafe { skip_line_end(&mut pos) } {
            number += 1;
        }
    } else {
        loop {
            if unsafe { is_line_end(pos) } && skip_blanks == 0 {
                break;
            }
            if unsafe { *pos } == comment_marker {
                loop {
                    unsafe { pos = pos.add(1) };
                    if unsafe { *pos } == 0 || unsafe { is_line_end(pos) } {
                        break;
                    }
                }
            }
            if !unsafe { skip_line_end(&mut pos) } {
                break;
            }
            number += 1;
        }
    }

    unsafe { *line_number = number };
    if unsafe { *pos } == 0 {
        return 0;
    }
    let len = unsafe { find_line_end(pos, end) };
    unsafe {
        *line_start = pos;
        *line_len = len;
    }
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    fn advance(data: &[u8], skip_blanks: bool, comment: u8) -> (Vec<(usize, usize)>, u32) {
        let mut out = Vec::new();
        let mut number = 1;
        let mut pos = data.as_ptr();
        let end = unsafe { data.as_ptr().add(data.len() - 1) };
        loop {
            let mut start = core::ptr::null();
            let mut len = 0;
            if unsafe {
                llvm_lineiterator_advance(
                    pos,
                    end,
                    comment,
                    skip_blanks as u8,
                    &mut number,
                    &mut start,
                    &mut len,
                )
            } == 0
            {
                break;
            }
            out.push(((start as usize) - (data.as_ptr() as usize), len));
            pos = unsafe { start.add(len) };
        }
        (out, number)
    }

    #[test]
    fn lines_match_llvm_rules() {
        let data = b"a\r\nb\n\n c\nd\0";
        let (lines, _) = advance(data, true, 0);
        assert_eq!(lines, vec![(0, 1), (3, 1), (6, 2), (9, 1)]);
        let (lines, _) = advance(data, false, 0);
        assert_eq!(lines, vec![(0, 1), (3, 1), (5, 0), (6, 2), (9, 1)]);
        let (lines, _) = advance(b"#x\ny\n\0", true, b'#');
        assert_eq!(lines, vec![(3, 1)]);
    }
}
