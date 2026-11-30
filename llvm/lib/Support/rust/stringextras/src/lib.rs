//===-- lib.rs - Rust port of StringExtras case conversion ---------*- Rust -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#![cfg_attr(not(test), no_std)]

use core::mem::MaybeUninit;

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe extern "C" {
        fn abort() -> !;
    }
    unsafe { abort() }
}

const UPPER: u8 = 1;
const LOWER: u8 = 2;
const DIGIT: u8 = 4;

#[inline(always)]
fn lower_byte(byte: u8) -> u8 {
    byte + (byte.is_ascii_uppercase() as u8) * (b'a' - b'A')
}

#[inline(always)]
fn class(byte: u8) -> u8 {
    if byte.is_ascii_uppercase() {
        UPPER
    } else if byte.is_ascii_lowercase() {
        LOWER
    } else if byte.is_ascii_digit() {
        DIGIT
    } else {
        0
    }
}

fn snake_into(input: &[u8], output: &mut [MaybeUninit<u8>]) -> usize {
    let len = input.len();
    let mut written = 0;
    let mut slots = output.iter_mut();
    for i in 0..len {
        let Some(&byte) = input.get(i) else {
            break;
        };
        let Some(slot) = slots.next() else {
            break;
        };
        slot.write(lower_byte(byte));
        written += 1;

        let cls = class(byte);
        let next = input.get(i + 1).copied().unwrap_or(0);
        let after_next = input.get(i + 2).copied().unwrap_or(0);
        let upper_run = i + 2 < len
            && cls & UPPER != 0
            && class(next) & UPPER != 0
            && class(after_next) & LOWER != 0;
        let lower_to_upper = i + 1 < len && cls & (LOWER | DIGIT) != 0 && class(next) & UPPER != 0;
        if upper_run || lower_to_upper {
            if let Some(slot) = slots.next() {
                slot.write(b'_');
                written += 1;
            }
        }
    }
    written
}

#[inline(always)]
fn camel_lower(byte: u8) -> bool {
    byte.is_ascii_lowercase()
}

#[inline(always)]
fn camel_upper(byte: u8) -> u8 {
    if byte.is_ascii_lowercase() {
        byte - (b'a' - b'A')
    } else {
        byte
    }
}

fn camel_into(input: &[u8], capitalize_first: bool, output: &mut [MaybeUninit<u8>]) -> usize {
    let len = input.len();
    let mut written = 0;
    let mut pos = 0;
    let mut slots = output.iter_mut();
    while pos < len {
        let mut byte = input[pos];
        if pos == 0 {
            if capitalize_first && camel_lower(byte) {
                byte = camel_upper(byte);
            }
        } else if byte == b'_' && pos + 1 < len && camel_lower(input[pos + 1]) {
            pos += 1;
            byte = camel_upper(input[pos]);
        }
        let Some(slot) = slots.next() else {
            break;
        };
        slot.write(byte);
        written += 1;
        pos += 1;
    }
    written
}

#[inline(always)]
fn hex_upper(nibble: u8) -> u8 {
    if nibble < 10 {
        b'0' + nibble
    } else {
        b'A' + (nibble - 10)
    }
}

#[inline(always)]
fn is_alnum(byte: u8) -> bool {
    byte.is_ascii_alphanumeric()
}

/// Escapes a byte string the same way `printEscapedString` does.
///
/// # Safety
///
/// `dst` must be writable for `src_len * 3` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_print_escaped(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let input = unsafe { core::slice::from_raw_parts(src, src_len) };
    let mut written = 0;
    for &byte in input {
        if byte == b'\\' {
            unsafe {
                *dst.add(written) = b'\\';
                *dst.add(written + 1) = b'\\';
            }
            written += 2;
        } else if (0x20..=0x7e).contains(&byte) && byte != b'"' {
            unsafe { *dst.add(written) = byte };
            written += 1;
        } else {
            unsafe {
                *dst.add(written) = b'\\';
                *dst.add(written + 1) = hex_upper(byte >> 4);
                *dst.add(written + 2) = hex_upper(byte & 0x0f);
            }
            written += 3;
        }
    }
    written
}

/// Escapes HTML metacharacters the same way `printHTMLEscaped` does.
///
/// # Safety
///
/// `dst` must be writable for `src_len * 6` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_print_html(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let input = unsafe { core::slice::from_raw_parts(src, src_len) };
    let mut written = 0;
    for &byte in input {
        let entity: &[u8] = match byte {
            b'&' => b"&amp;",
            b'<' => b"&lt;",
            b'>' => b"&gt;",
            b'"' => b"&quot;",
            b'\'' => b"&apos;",
            _ => {
                unsafe { *dst.add(written) = byte };
                written += 1;
                continue;
            }
        };
        unsafe { core::ptr::copy_nonoverlapping(entity.as_ptr(), dst.add(written), entity.len()) };
        written += entity.len();
    }
    written
}

/// Writes the ASCII lowercase form of every byte.
///
/// # Safety
///
/// `dst` must be writable for `src_len` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_print_lower(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let input = unsafe { core::slice::from_raw_parts(src, src_len) };
    for (i, &byte) in input.iter().enumerate() {
        let lower = if byte.is_ascii_uppercase() {
            byte + (b'a' - b'A')
        } else {
            byte
        };
        unsafe { *dst.add(i) = lower };
    }
    src_len
}

/// Percent-encodes bytes for a URL query component.
///
/// # Safety
///
/// `dst` must be writable for `src_len * 3` bytes. `src` may be null when
/// `src_len` is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_print_percent(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let input = unsafe { core::slice::from_raw_parts(src, src_len) };
    let mut written = 0;
    for &byte in input {
        if is_alnum(byte) || matches!(byte, b'-' | b'_' | b'.' | b'~') {
            unsafe { *dst.add(written) = byte };
            written += 1;
        } else {
            unsafe {
                *dst.add(written) = b'%';
                *dst.add(written + 1) = hex_upper(byte >> 4);
                *dst.add(written + 2) = hex_upper(byte & 0x0f);
            }
            written += 3;
        }
    }
    written
}

#[inline(always)]
fn delimiter_table(delims: &[u8]) -> [u64; 4] {
    let mut table = [0u64; 4];
    for &byte in delims {
        table[(byte >> 6) as usize] |= 1u64 << (byte & 63);
    }
    table
}

#[inline(always)]
fn is_delimiter(table: &[u64; 4], byte: u8) -> bool {
    table[(byte >> 6) as usize] & (1u64 << (byte & 63)) != 0
}

/// Extracts one token, matching `llvm::getToken`.
///
/// # Safety
///
/// `src` and `delims` must be readable for their lengths. The three output
/// pointers must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_get_token(
    src: *const u8,
    src_len: usize,
    delims: *const u8,
    delims_len: usize,
    token_start: *mut usize,
    token_len: *mut usize,
    tail_start: *mut usize,
) {
    let input = if src_len == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(src, src_len) }
    };
    let delimiters = if delims_len == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(delims, delims_len) }
    };
    let table = delimiter_table(delimiters);
    let mut start = 0;
    while start < input.len() && is_delimiter(&table, input[start]) {
        start += 1;
    }
    let mut end = start;
    while end < input.len() && !is_delimiter(&table, input[end]) {
        end += 1;
    }
    unsafe {
        *token_start = start;
        *token_len = end - start;
        *tail_start = end;
    }
}

/// Splits a string on delimiters, matching `llvm::SplitString`.
///
/// The output receives `(start, length)` pairs. Returns the number of tokens,
/// or `usize::MAX` when `out_cap` is too small.
///
/// # Safety
///
/// `src` and `delims` must be readable for their lengths. `out` must be
/// writable for `out_cap` entries.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_split(
    src: *const u8,
    src_len: usize,
    delims: *const u8,
    delims_len: usize,
    out: *mut usize,
    out_cap: usize,
) -> usize {
    let input = if src_len == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(src, src_len) }
    };
    let delimiters = if delims_len == 0 {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(delims, delims_len) }
    };
    let table = delimiter_table(delimiters);
    let mut pos = 0;
    let mut count = 0;
    while pos < input.len() {
        while pos < input.len() && is_delimiter(&table, input[pos]) {
            pos += 1;
        }
        if pos == input.len() {
            break;
        }
        let start = pos;
        while pos < input.len() && !is_delimiter(&table, input[pos]) {
            pos += 1;
        }
        if count > (out_cap / 2).saturating_sub(1) {
            return usize::MAX;
        }
        unsafe {
            *out.add(count * 2) = start;
            *out.add(count * 2 + 1) = pos - start;
        }
        count += 1;
    }
    count
}

/// Converts a camelCase or PascalCase ASCII string to snake_case.
///
/// # Safety
///
/// `src` must be readable for `src_len` bytes and `dst` must be writable for
/// `src_len * 2` bytes. Either pointer may be null when its length is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_snake(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    if src_len > usize::MAX / 2 {
        return 0;
    }
    let input = unsafe { core::slice::from_raw_parts(src, src_len) };
    let output =
        unsafe { core::slice::from_raw_parts_mut(dst.cast::<MaybeUninit<u8>>(), src_len * 2) };
    snake_into(input, output)
}

/// Converts a snake_case ASCII string to camelCase or PascalCase.
///
/// # Safety
///
/// `src` must be readable for `src_len` bytes and `dst` must be writable for
/// `src_len` bytes. Either pointer may be null when its length is zero.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_stringextras_camel(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
    capitalize_first: u8,
) -> usize {
    if src_len == 0 {
        return 0;
    }
    let input = unsafe { core::slice::from_raw_parts(src, src_len) };
    let output = unsafe { core::slice::from_raw_parts_mut(dst.cast::<MaybeUninit<u8>>(), src_len) };
    camel_into(input, capitalize_first != 0, output)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn snake(input: &[u8]) -> Vec<u8> {
        let mut output = vec![MaybeUninit::uninit(); input.len() * 2];
        let written = snake_into(input, &mut output);
        output[..written]
            .iter()
            .map(|byte| unsafe { byte.assume_init() })
            .collect()
    }

    fn camel(input: &[u8], capitalize_first: bool) -> Vec<u8> {
        let mut output = vec![MaybeUninit::uninit(); input.len()];
        let written = camel_into(input, capitalize_first, &mut output);
        output[..written]
            .iter()
            .map(|byte| unsafe { byte.assume_init() })
            .collect()
    }

    #[test]
    fn snake_handles_runs_and_boundaries() {
        assert_eq!(snake(b"HTTPServer"), b"http_server");
        assert_eq!(snake(b"ABCDef"), b"abc_def");
        assert_eq!(snake(b"foo123Bar"), b"foo123_bar");
        assert_eq!(snake(b"already_snake"), b"already_snake");
        assert_eq!(snake(b""), b"");
    }

    #[test]
    fn camel_handles_underscores() {
        assert_eq!(camel(b"http_server", false), b"httpServer");
        assert_eq!(camel(b"http_server", true), b"HttpServer");
        assert_eq!(camel(b"a__b", false), b"a_B");
        assert_eq!(camel(b"a_", false), b"a_");
        assert_eq!(camel(b"", true), b"");
    }

    fn print_escaped(input: &[u8]) -> Vec<u8> {
        let mut output = vec![0; input.len() * 3];
        let written = unsafe {
            llvm_stringextras_print_escaped(input.as_ptr(), input.len(), output.as_mut_ptr())
        };
        output.truncate(written);
        output
    }

    fn print_html(input: &[u8]) -> Vec<u8> {
        let mut output = vec![0; input.len() * 6];
        let written = unsafe {
            llvm_stringextras_print_html(input.as_ptr(), input.len(), output.as_mut_ptr())
        };
        output.truncate(written);
        output
    }

    fn print_lower(input: &[u8]) -> Vec<u8> {
        let mut output = vec![0; input.len()];
        let written = unsafe {
            llvm_stringextras_print_lower(input.as_ptr(), input.len(), output.as_mut_ptr())
        };
        output.truncate(written);
        output
    }

    fn print_percent(input: &[u8]) -> Vec<u8> {
        let mut output = vec![0; input.len() * 3];
        let written = unsafe {
            llvm_stringextras_print_percent(input.as_ptr(), input.len(), output.as_mut_ptr())
        };
        output.truncate(written);
        output
    }

    fn token(input: &[u8], delims: &[u8]) -> (usize, usize, usize) {
        let mut start = 0;
        let mut len = 0;
        let mut tail = 0;
        unsafe {
            llvm_stringextras_get_token(
                input.as_ptr(),
                input.len(),
                delims.as_ptr(),
                delims.len(),
                &mut start,
                &mut len,
                &mut tail,
            )
        };
        (start, len, tail)
    }

    fn split(input: &[u8], delims: &[u8]) -> Vec<(usize, usize)> {
        let mut ranges = vec![0usize; (input.len() + 1) * 2];
        let count = unsafe {
            llvm_stringextras_split(
                input.as_ptr(),
                input.len(),
                delims.as_ptr(),
                delims.len(),
                ranges.as_mut_ptr(),
                ranges.len(),
            )
        };
        assert_ne!(count, usize::MAX);
        ranges.truncate(count * 2);
        ranges
            .chunks_exact(2)
            .map(|pair| (pair[0], pair[1]))
            .collect()
    }

    #[test]
    fn token_and_split_match_llvm_rules() {
        assert_eq!(token(b"  alpha,beta ", b" ,"), (2, 5, 7));
        assert_eq!(token(b",;", b",;"), (2, 0, 2));
        assert_eq!(token(b"", b" ,"), (0, 0, 0));
        assert_eq!(split(b"  alpha,beta ", b" ,"), vec![(2, 5), (8, 4)]);
        assert_eq!(split(b",;", b",;"), Vec::new());
        assert_eq!(split(b"a\0b", b"\0"), vec![(0, 1), (2, 1)]);
        assert_eq!(split(b"", b" ,"), Vec::new());
    }

    #[test]
    fn print_helpers_match_llvm_rules() {
        assert_eq!(print_escaped(b"a\\b\"\x01"), b"a\\\\b\\22\\01");
        assert_eq!(print_html(b"<a&\"'>"), b"&lt;a&amp;&quot;&apos;&gt;");
        assert_eq!(print_lower(b"AbC\xff"), b"abc\xff");
        assert_eq!(print_percent(b"a b/~?"), b"a%20b%2F~%3F");
        assert_eq!(print_escaped(b""), b"");
        assert_eq!(print_html(b""), b"");
        assert_eq!(print_lower(b""), b"");
        assert_eq!(print_percent(b""), b"");
    }

    #[test]
    fn high_bytes_are_unchanged() {
        assert_eq!(snake(&[0x80, 0xff]), &[0x80, 0xff]);
        assert_eq!(camel(&[0x80, 0xff], true), &[0x80, 0xff]);
    }

    #[test]
    fn capacity_is_respected() {
        let mut output = [MaybeUninit::uninit(); 3];
        let written = snake_into(b"ABCDef", &mut output);
        assert_eq!(written, 3);
        let bytes: Vec<u8> = output
            .iter()
            .map(|byte| unsafe { byte.assume_init() })
            .collect();
        assert_eq!(bytes, b"abc");
    }

    #[test]
    fn production_converters_respect_capacity() {
        let input = b"HTTPServerWithAReallyLongName_AndMore";
        let mut snake_output = vec![0xAAu8; input.len() * 2 + 8];
        let written = unsafe {
            llvm_stringextras_snake(input.as_ptr(), input.len(), snake_output.as_mut_ptr())
        };
        assert!(written <= input.len() * 2);
        assert!(
            snake_output[input.len() * 2..]
                .iter()
                .all(|&byte| byte == 0xAA)
        );

        let mut camel_output = vec![0xAAu8; input.len() + 8];
        let written = unsafe {
            llvm_stringextras_camel(input.as_ptr(), input.len(), camel_output.as_mut_ptr(), 0)
        };
        assert!(written <= input.len());
        assert!(camel_output[input.len()..].iter().all(|&byte| byte == 0xAA));
    }
}
