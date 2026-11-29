//===-- lib.rs - Rust port of LLVM's CRC-32 ---------------------*- Rust -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Bit-compatible reimplementation of llvm/lib/Support/CRC.cpp. Computes the
// same CRC-32 as llvm::crc32: reflected, polynomial 0xEDB88320, initial value
// 0xFFFFFFFF, final xor 0xFFFFFFFF.
//
// The C++ implementation is byte-at-a-time. Large inputs use a PCLMUL
// carry-less-multiply fold selected at runtime; from 256 bytes it keeps four
// independent accumulators to hide CLMUL latency. The fallback folds 32 bytes
// per iteration with 32 slicing tables, then 16, 8, 4 and 1 byte steps.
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

const POLY: u32 = 0xEDB8_8320;

const fn make_tables<const N: usize>() -> [[u32; 256]; N] {
    let mut tables = [[0u32; 256]; N];
    let mut i = 0;
    while i < 256 {
        let mut crc = i as u32;
        let mut bit = 0;
        while bit < 8 {
            crc = if crc & 1 != 0 {
                (crc >> 1) ^ POLY
            } else {
                crc >> 1
            };
            bit += 1;
        }
        tables[0][i] = crc;
        i += 1;
    }
    let mut k = 1;
    while k < N {
        let mut i = 0;
        while i < 256 {
            let prev = tables[k - 1][i];
            tables[k][i] = (prev >> 8) ^ tables[0][(prev & 0xff) as usize];
            i += 1;
        }
        k += 1;
    }
    tables
}

/// `TABLES[k]` advances a byte `k` positions further than `TABLES[0]`, so a
/// 32-byte step is 32 independent table lookups XORed together. Lower indices
/// of the same table serve the 16-, 8- and 4-byte steps.
static TABLES: [[u32; 256]; 32] = make_tables::<32>();

/// Remainders of a byte at positions 4..19 in a 160-bit polynomial, i.e.
/// `byte * x^(8 * (i + 4)) mod P`. Used once per PCLMUL hash to reduce the
/// 128-bit folding accumulator shifted left by 32 bits.
const fn mul_x(mut value: u32) -> u32 {
    let carry = value >> 31;
    value <<= 1;
    if carry != 0 {
        value ^= 0x04C1_1DB7;
    }
    value
}

const fn make_reduce160() -> [[u32; 256]; 16] {
    let mut table = [[0u32; 256]; 16];
    let mut pos = 0;
    while pos < 16 {
        let mut base = 1u32;
        let mut n = 0;
        while n < 8 * (pos + 4) {
            base = mul_x(base);
            n += 1;
        }
        let mut byte = 0;
        while byte < 256 {
            let mut value = 0u32;
            let mut bit = 0;
            while bit < 8 {
                if (byte >> bit) & 1 != 0 {
                    let mut power = base;
                    let mut k = 0;
                    while k < bit {
                        power = mul_x(power);
                        k += 1;
                    }
                    value ^= power;
                }
                bit += 1;
            }
            table[pos][byte] = value;
            byte += 1;
        }
        pos += 1;
    }
    table
}

static REDUCE160: [[u32; 256]; 16] = make_reduce160();

/// Multiplies two 32-bit polynomials modulo the reflected CRC-32 polynomial
/// `x^32 + 0x04C11DB7`. Only used once per hash to fold the initial state.
#[inline(always)]
fn gf_mul_mod(mut a: u32, mut b: u32) -> u32 {
    let mut result = 0u32;
    let mut i = 0;
    while i < 32 {
        if b & 1 != 0 {
            result ^= a;
        }
        b >>= 1;
        let carry = a >> 31;
        a <<= 1;
        if carry != 0 {
            a ^= 0x04C1_1DB7;
        }
        i += 1;
    }
    result
}

const K_FOLD: u64 = 0x0000_0000_e8a4_5605; // x^128 mod P
const K_FOLD_HI: u64 = 0x0000_0000_c5b9_cd4c; // x^192 mod P
const K_INIT: u32 = 0xcbf1_acda; // x^-32 mod P

const K_FOLD4: u64 = 0x0000_0000_e622_8b11; // x^512 mod P
const K_FOLD4_HI: u64 = 0x0000_0000_8833_794c; // x^576 mod P
const K_INIT4: u32 = 0x9832_a332; // x^-416 mod P

const K384_LO: u64 = 0x0000_0000_8c38_28a8; // x^384 mod P
const K384_HI: u64 = 0x0000_0000_64bf_7a9b; // x^448 mod P
const K256_LO: u64 = 0x0000_0000_75be_46b7; // x^256 mod P
const K256_HI: u64 = 0x0000_0000_5697_00e5; // x^320 mod P

const K_FOLD8: u64 = 0x0000_0000_567f_ddeb; // x^1024 mod P
const K_FOLD8_HI: u64 = 0x0000_0000_10bd_4d7c; // x^1088 mod P
const K_INIT8: u32 = 0x19f5_4cc8; // x^-928 mod P

const K896_LO: u64 = 0x0000_0000_3a06_a4c6; // x^896 mod P
const K896_HI: u64 = 0x0000_0000_2ecc_3300; // x^960 mod P
const K768_LO: u64 = 0x0000_0000_1d49_ada7; // x^768 mod P
const K768_HI: u64 = 0x0000_0000_7606_eeeb; // x^832 mod P
const K640_LO: u64 = 0x0000_0000_f91a_84e2; // x^640 mod P
const K640_HI: u64 = 0x0000_0000_e2ca_9d03; // x^704 mod P

const K_FOLD16: u64 = 0x0000_0000_88fe_2237; // x^2048 mod P
const K_FOLD16_HI: u64 = 0x0000_0000_cbcf_3bcb; // x^2112 mod P
const K_INIT16: u32 = 0xdb6e_d326; // x^-1952 mod P
const SHIFT16: [(u64, u64); 15] = [
    (0x3cb3_4bf1, 0x7844_17c8),
    (0xcad4_b8d6, 0x5a73_9de2),
    (0x4625_7894, 0xa47e_e42b),
    (0xd253_6d46, 0xdc53_dfcc),
    (0x6a54_b21e, 0xf474_0741),
    (0x44e7_7570, 0xb2cc_4e87),
    (0x3281_2adb, 0xb24c_969c),
    (0x567f_ddeb, 0x10bd_4d7c),
    (0x3a06_a4c6, 0x2ecc_3300),
    (0x1d49_ada7, 0x7606_eeeb),
    (0xf91a_84e2, 0xe2ca_9d03),
    (0xe622_8b11, 0x8833_794c),
    (0x8c38_28a8, 0x64bf_7a9b),
    (0x75be_46b7, 0x5697_00e5),
    (0xe8a4_5605, 0xc5b9_cd4c),
];

#[inline(always)]
unsafe fn load32(p: *const u8) -> u32 {
    unsafe { u32::from_le(core::ptr::read_unaligned(p as *const u32)) }
}

#[inline(always)]
unsafe fn load64(p: *const u8) -> u64 {
    unsafe { u64::from_le(core::ptr::read_unaligned(p as *const u64)) }
}

/// Volatile reads stop LLVM from turning the eight independent lookups into a
/// vector gather. Gathers are slower than eight scalar loads on every core
/// that has them, and SLP vectorization kicks in as soon as AVX2 is enabled.
#[inline(always)]
unsafe fn lookup(index: usize, byte: u64) -> u32 {
    unsafe { core::ptr::read_volatile(&TABLES[index][(byte & 0xff) as usize]) }
}

macro_rules! fold8 {
    ($i0:expr, $i1:expr, $i2:expr, $i3:expr, $i4:expr, $i5:expr, $i6:expr, $i7:expr, $x:expr) => {
        lookup($i0, $x)
            ^ lookup($i1, $x >> 8)
            ^ lookup($i2, $x >> 16)
            ^ lookup($i3, $x >> 24)
            ^ lookup($i4, $x >> 32)
            ^ lookup($i5, $x >> 40)
            ^ lookup($i6, $x >> 48)
            ^ lookup($i7, $x >> 56)
    };
}

#[cfg(target_arch = "x86_64")]
static PCLMUL: core::sync::atomic::AtomicU8 = core::sync::atomic::AtomicU8::new(0);

#[cfg(target_arch = "x86_64")]
fn has_pclmul() -> bool {
    use core::sync::atomic::Ordering;
    match PCLMUL.load(Ordering::Relaxed) {
        2 => true,
        1 => false,
        _ => {
            let ok = {
                use core::arch::x86_64::__cpuid;
                let leaf = __cpuid(1);
                leaf.ecx & (1 << 1) != 0 && leaf.ecx & (1 << 9) != 0
            };
            PCLMUL.store(if ok { 2 } else { 1 }, Ordering::Relaxed);
            ok
        }
    }
}

#[cfg(target_arch = "x86_64")]
static AVX512: core::sync::atomic::AtomicU8 = core::sync::atomic::AtomicU8::new(0);

#[cfg(target_arch = "x86_64")]
fn has_avx512_vpclmul() -> bool {
    use core::sync::atomic::Ordering;
    match AVX512.load(Ordering::Relaxed) {
        2 => true,
        1 => false,
        _ => {
            let ok = unsafe {
                use core::arch::x86_64::{__cpuid, __cpuid_count, _xgetbv};
                let leaf1 = __cpuid(1);
                let max_leaf = __cpuid(0).eax;
                let osxsave = leaf1.ecx & (1 << 27) != 0;
                let avx = leaf1.ecx & (1 << 28) != 0;
                if max_leaf < 7 || !osxsave || !avx {
                    false
                } else {
                    let xcr0 = _xgetbv(0);
                    let leaf7 = __cpuid_count(7, 0);
                    xcr0 & 0xe6 == 0xe6
                        && leaf7.ebx & (1 << 16) != 0
                        && leaf7.ebx & (1 << 17) != 0
                        && leaf7.ebx & (1 << 30) != 0
                        && leaf7.ecx & (1 << 8) != 0
                        && leaf7.ecx & (1 << 10) != 0
                }
            };
            AVX512.store(if ok { 2 } else { 1 }, Ordering::Relaxed);
            ok
        }
    }
}

#[cfg(target_arch = "x86_64")]
mod pclmul {
    #![allow(unsafe_op_in_unsafe_fn)]

    use core::arch::x86_64::*;

    #[inline(always)]
    unsafe fn reverse_block(value: __m128i) -> __m128i {
        let nibbles = _mm_setr_epi8(0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15);
        let mask = _mm_set1_epi8(0x0f);
        let lo = _mm_and_si128(value, mask);
        let hi = _mm_and_si128(_mm_srli_epi16(value, 4), mask);
        let rev = _mm_or_si128(
            _mm_slli_epi16(_mm_shuffle_epi8(nibbles, lo), 4),
            _mm_shuffle_epi8(nibbles, hi),
        );
        _mm_shuffle_epi8(
            rev,
            _mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0),
        )
    }

    #[inline(always)]
    unsafe fn reduce160(value: u128) -> u32 {
        let bytes = value.to_le_bytes();
        let mut result = 0u32;
        let mut i = 0;
        while i < 16 {
            result ^= super::REDUCE160[i][bytes[i] as usize];
            i += 1;
        }
        result
    }

    #[inline(always)]
    unsafe fn fold(acc: __m128i, k: __m128i) -> __m128i {
        let lo = _mm_clmulepi64_si128(acc, k, 0x00);
        let hi = _mm_clmulepi64_si128(acc, k, 0x11);
        _mm_xor_si128(lo, hi)
    }

    #[target_feature(enable = "pclmulqdq,ssse3,sse2")]
    pub(super) unsafe fn crc32_pclmul(crc: u32, data: *const u8, len: usize) -> u32 {
        if len < 16 {
            return super::crc32_slicing(crc, data, len);
        }

        let k128 = _mm_set_epi64x(super::K_FOLD_HI as i64, super::K_FOLD as i64);
        let k512 = _mm_set_epi64x(super::K_FOLD4_HI as i64, super::K_FOLD4 as i64);
        let k384 = _mm_set_epi64x(super::K384_HI as i64, super::K384_LO as i64);
        let k256 = _mm_set_epi64x(super::K256_HI as i64, super::K256_LO as i64);

        let d0 = (!crc).reverse_bits();
        let blocks = len / 16;
        let mut p = data;
        let mut acc;

        if blocks >= 16 {
            let mut a0 = _mm_set_epi64x(0, super::gf_mul_mod(d0, super::K_INIT4) as i64);
            let mut a1 = _mm_setzero_si128();
            let mut a2 = _mm_setzero_si128();
            let mut a3 = _mm_setzero_si128();
            let groups = blocks / 4;
            let mut i = 0;
            while i < groups {
                a0 = _mm_xor_si128(fold(a0, k512), reverse_block(_mm_loadu_si128(p.cast())));
                a1 = _mm_xor_si128(
                    fold(a1, k512),
                    reverse_block(_mm_loadu_si128(p.add(16).cast())),
                );
                a2 = _mm_xor_si128(
                    fold(a2, k512),
                    reverse_block(_mm_loadu_si128(p.add(32).cast())),
                );
                a3 = _mm_xor_si128(
                    fold(a3, k512),
                    reverse_block(_mm_loadu_si128(p.add(48).cast())),
                );
                p = p.add(64);
                i += 1;
            }
            acc = _mm_xor_si128(
                _mm_xor_si128(fold(a0, k384), fold(a1, k256)),
                _mm_xor_si128(fold(a2, k128), a3),
            );
        } else {
            acc = _mm_set_epi64x(0, super::gf_mul_mod(d0, super::K_INIT) as i64);
        }

        let remaining = if blocks >= 16 { blocks % 4 } else { blocks };
        let mut i = 0;
        while i < remaining {
            acc = _mm_xor_si128(fold(acc, k128), reverse_block(_mm_loadu_si128(p.cast())));
            p = p.add(16);
            i += 1;
        }

        let lo = _mm_cvtsi128_si64(acc) as u64;
        let hi = _mm_cvtsi128_si64(_mm_srli_si128(acc, 8)) as u64;
        let folded = (lo as u128) | ((hi as u128) << 64);
        let normal = reduce160(folded);
        let public = !normal.reverse_bits();
        let tail = len - (blocks * 16);
        if tail == 0 {
            public
        } else {
            super::crc32_slicing(public, p, tail)
        }
    }

    #[inline(always)]
    unsafe fn reverse_blocks(value: __m512i) -> __m512i {
        let reverse = _mm512_broadcast_i32x4(_mm_setr_epi8(
            15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
        ));
        let matrix = _mm512_set1_epi64(0x8040_2010_0804_0201u64 as i64);
        let rev = _mm512_gf2p8affine_epi64_epi8(value, matrix, 0);
        _mm512_shuffle_epi8(rev, reverse)
    }

    #[inline(always)]
    unsafe fn fold512(acc: __m512i, k: __m512i, block: __m512i) -> __m512i {
        let lo = _mm512_clmulepi64_epi128(acc, k, 0x00);
        let hi = _mm512_clmulepi64_epi128(acc, k, 0x11);
        _mm512_xor_si512(_mm512_xor_si512(lo, hi), block)
    }

    #[target_feature(enable = "avx512f,avx512bw,avx512dq,vpclmulqdq,gfni,ssse3,sse2")]
    pub(super) unsafe fn crc32_avx512(crc: u32, data: *const u8, len: usize) -> u32 {
        let d0 = (!crc).reverse_bits();
        let init = super::gf_mul_mod(d0, super::K_INIT8);
        let k1024 = _mm512_set_epi64(
            super::K_FOLD8_HI as i64,
            super::K_FOLD8 as i64,
            super::K_FOLD8_HI as i64,
            super::K_FOLD8 as i64,
            super::K_FOLD8_HI as i64,
            super::K_FOLD8 as i64,
            super::K_FOLD8_HI as i64,
            super::K_FOLD8 as i64,
        );
        let mut acc0 = _mm512_set_epi64(0, 0, 0, 0, 0, 0, 0, init as i64);
        let mut acc1 = _mm512_setzero_si512();
        let blocks = len / 16;
        let groups = blocks / 8;
        let mut p = data;
        let mut i = 0;
        while i < groups {
            let block0 = reverse_blocks(_mm512_loadu_si512(p.cast()));
            let block1 = reverse_blocks(_mm512_loadu_si512(p.add(64).cast()));
            let lo0 = _mm512_clmulepi64_epi128(acc0, k1024, 0x00);
            let hi0 = _mm512_clmulepi64_epi128(acc0, k1024, 0x11);
            let lo1 = _mm512_clmulepi64_epi128(acc1, k1024, 0x00);
            let hi1 = _mm512_clmulepi64_epi128(acc1, k1024, 0x11);
            acc0 = _mm512_xor_si512(_mm512_xor_si512(lo0, hi0), block0);
            acc1 = _mm512_xor_si512(_mm512_xor_si512(lo1, hi1), block1);
            p = p.add(128);
            i += 1;
        }

        let k896 = _mm_set_epi64x(super::K896_HI as i64, super::K896_LO as i64);
        let k768 = _mm_set_epi64x(super::K768_HI as i64, super::K768_LO as i64);
        let k640 = _mm_set_epi64x(super::K640_HI as i64, super::K640_LO as i64);
        let k512 = _mm_set_epi64x(super::K_FOLD4_HI as i64, super::K_FOLD4 as i64);
        let k384 = _mm_set_epi64x(super::K384_HI as i64, super::K384_LO as i64);
        let k256 = _mm_set_epi64x(super::K256_HI as i64, super::K256_LO as i64);
        let k128 = _mm_set_epi64x(super::K_FOLD_HI as i64, super::K_FOLD as i64);
        let mut folded = _mm_xor_si128(
            _mm_xor_si128(
                _mm_xor_si128(
                    fold(_mm512_extracti32x4_epi32(acc0, 0), k896),
                    fold(_mm512_extracti32x4_epi32(acc0, 1), k768),
                ),
                _mm_xor_si128(
                    fold(_mm512_extracti32x4_epi32(acc0, 2), k640),
                    fold(_mm512_extracti32x4_epi32(acc0, 3), k512),
                ),
            ),
            _mm_xor_si128(
                _mm_xor_si128(
                    fold(_mm512_extracti32x4_epi32(acc1, 0), k384),
                    fold(_mm512_extracti32x4_epi32(acc1, 1), k256),
                ),
                _mm_xor_si128(
                    fold(_mm512_extracti32x4_epi32(acc1, 2), k128),
                    _mm512_extracti32x4_epi32(acc1, 3),
                ),
            ),
        );

        let remaining = blocks % 8;
        let mut i = 0;
        while i < remaining {
            folded = _mm_xor_si128(fold(folded, k128), reverse_block(_mm_loadu_si128(p.cast())));
            p = p.add(16);
            i += 1;
        }

        let lo = _mm_cvtsi128_si64(folded) as u64;
        let hi = _mm_cvtsi128_si64(_mm_srli_si128(folded, 8)) as u64;
        let value = (lo as u128) | ((hi as u128) << 64);
        let normal = reduce160(value);
        let public = !normal.reverse_bits();
        let tail = len - (blocks * 16);
        if tail == 0 {
            public
        } else {
            super::crc32_slicing(public, p, tail)
        }
    }

    #[target_feature(enable = "avx512f,avx512bw,avx512dq,vpclmulqdq,gfni,ssse3,sse2")]
    pub(super) unsafe fn crc32_avx512x4(crc: u32, data: *const u8, len: usize) -> u32 {
        let d0 = (!crc).reverse_bits();
        let init = super::gf_mul_mod(d0, super::K_INIT16);
        let k2048 = _mm512_set_epi64(
            super::K_FOLD16_HI as i64,
            super::K_FOLD16 as i64,
            super::K_FOLD16_HI as i64,
            super::K_FOLD16 as i64,
            super::K_FOLD16_HI as i64,
            super::K_FOLD16 as i64,
            super::K_FOLD16_HI as i64,
            super::K_FOLD16 as i64,
        );
        let mut a0 = _mm512_set_epi64(0, 0, 0, 0, 0, 0, 0, init as i64);
        let mut a1 = _mm512_setzero_si512();
        let mut a2 = _mm512_setzero_si512();
        let mut a3 = _mm512_setzero_si512();
        let blocks = len / 16;
        let groups = blocks / 16;
        let mut p = data;
        let mut i = 0;
        while i < groups {
            a0 = fold512(a0, k2048, reverse_blocks(_mm512_loadu_si512(p.cast())));
            a1 = fold512(
                a1,
                k2048,
                reverse_blocks(_mm512_loadu_si512(p.add(64).cast())),
            );
            a2 = fold512(
                a2,
                k2048,
                reverse_blocks(_mm512_loadu_si512(p.add(128).cast())),
            );
            a3 = fold512(
                a3,
                k2048,
                reverse_blocks(_mm512_loadu_si512(p.add(192).cast())),
            );
            p = p.add(256);
            i += 1;
        }

        let mut lanes = [0u8; 256];
        _mm512_storeu_si512(lanes.as_mut_ptr().cast(), a0);
        _mm512_storeu_si512(lanes.as_mut_ptr().add(64).cast(), a1);
        _mm512_storeu_si512(lanes.as_mut_ptr().add(128).cast(), a2);
        _mm512_storeu_si512(lanes.as_mut_ptr().add(192).cast(), a3);

        let mut folded = _mm_setzero_si128();
        let mut j = 0;
        while j < 15 {
            let lane = _mm_loadu_si128(lanes.as_ptr().add(j * 16).cast());
            let (lo, hi) = super::SHIFT16[j];
            folded = _mm_xor_si128(folded, fold(lane, _mm_set_epi64x(hi as i64, lo as i64)));
            j += 1;
        }
        folded = _mm_xor_si128(folded, _mm_loadu_si128(lanes.as_ptr().add(15 * 16).cast()));

        let k128 = _mm_set_epi64x(super::K_FOLD_HI as i64, super::K_FOLD as i64);
        let remaining = blocks % 16;
        let mut i = 0;
        while i < remaining {
            folded = _mm_xor_si128(fold(folded, k128), reverse_block(_mm_loadu_si128(p.cast())));
            p = p.add(16);
            i += 1;
        }

        let lo = _mm_cvtsi128_si64(folded) as u64;
        let hi = _mm_cvtsi128_si64(_mm_srli_si128(folded, 8)) as u64;
        let value = (lo as u128) | ((hi as u128) << 64);
        let normal = reduce160(value);
        let public = !normal.reverse_bits();
        let tail = len - (blocks * 16);
        if tail == 0 {
            public
        } else {
            super::crc32_slicing(public, p, tail)
        }
    }
}

unsafe fn crc32_impl(crc: u32, data: *const u8, len: usize) -> u32 {
    #[cfg(target_arch = "x86_64")]
    if len >= 128 {
        if len >= 8192 && has_avx512_vpclmul() {
            return unsafe { pclmul::crc32_avx512x4(crc, data, len) };
        }
        if len >= 256 && has_avx512_vpclmul() {
            return unsafe { pclmul::crc32_avx512(crc, data, len) };
        }
        if has_pclmul() {
            return unsafe { pclmul::crc32_pclmul(crc, data, len) };
        }
    }
    unsafe { crc32_slicing(crc, data, len) }
}

unsafe fn crc32_slicing(crc: u32, data: *const u8, len: usize) -> u32 {
    unsafe {
        let mut c = !crc;
        let mut p = data;
        let mut n = len;

        while n >= 32 {
            let x0 = load64(p) ^ c as u64;
            let x1 = load64(p.add(8));
            let x2 = load64(p.add(16));
            let x3 = load64(p.add(24));
            c = fold8!(31, 30, 29, 28, 27, 26, 25, 24, x0)
                ^ fold8!(23, 22, 21, 20, 19, 18, 17, 16, x1)
                ^ fold8!(15, 14, 13, 12, 11, 10, 9, 8, x2)
                ^ fold8!(7, 6, 5, 4, 3, 2, 1, 0, x3);
            p = p.add(32);
            n -= 32;
        }

        if n >= 16 {
            let x = load64(p) ^ c as u64;
            let y = load64(p.add(8));
            c = fold8!(15, 14, 13, 12, 11, 10, 9, 8, x) ^ fold8!(7, 6, 5, 4, 3, 2, 1, 0, y);
            p = p.add(16);
            n -= 16;
        }

        if n >= 8 {
            let x = load64(p) ^ c as u64;
            c = fold8!(7, 6, 5, 4, 3, 2, 1, 0, x);
            p = p.add(8);
            n -= 8;
        }

        if n >= 4 {
            let x = load32(p) ^ c;
            c = lookup(3, x as u64)
                ^ lookup(2, (x >> 8) as u64)
                ^ lookup(1, (x >> 16) as u64)
                ^ lookup(0, (x >> 24) as u64);
            p = p.add(4);
            n -= 4;
        }

        while n > 0 {
            c = lookup(0, (c ^ (*p as u32)) as u64) ^ (c >> 8);
            p = p.add(1);
            n -= 1;
        }

        !c
    }
}

/// Running CRC-32 update. `crc` is the previous result, as in
/// `llvm::crc32(uint32_t CRC, ArrayRef<uint8_t> Data)`.
///
/// # Safety
/// `data` must be readable for `len` bytes (may be null when `len` is 0).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn llvm_crc32_update(crc: u32, data: *const u8, len: usize) -> u32 {
    unsafe { crc32_impl(crc, data, len) }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hash(data: &[u8]) -> u32 {
        unsafe { crc32_impl(0, data.as_ptr(), data.len()) }
    }

    fn update(crc: u32, data: &[u8]) -> u32 {
        unsafe { crc32_impl(crc, data.as_ptr(), data.len()) }
    }

    /// Straightforward bit-at-a-time implementation used as the oracle.
    fn reference(crc: u32, data: &[u8]) -> u32 {
        let mut c = !crc;
        for &byte in data {
            c ^= byte as u32;
            for _ in 0..8 {
                c = if c & 1 != 0 { (c >> 1) ^ POLY } else { c >> 1 };
            }
        }
        !c
    }

    #[test]
    fn check_value() {
        assert_eq!(hash(b"123456789"), 0xCBF4_3926);
        assert_eq!(hash(b""), 0);
    }

    #[test]
    fn incremental_updates_match() {
        let data: Vec<u8> = (0..=255u8).cycle().take(1000).collect();
        let whole = hash(&data);
        for split in 0..data.len() {
            let a = update(0, &data[..split]);
            let b = update(a, &data[split..]);
            assert_eq!(whole, b, "split at {split}");
        }
    }

    #[cfg(target_arch = "x86_64")]
    #[test]
    fn pclmul_matches_slicing() {
        if !has_pclmul() {
            return;
        }
        let data: Vec<u8> = (0..2048u32)
            .map(|i| (i.wrapping_mul(37) >> 3) as u8)
            .collect();
        for len in [
            16usize, 17, 31, 32, 63, 64, 127, 128, 129, 255, 256, 257, 511, 512, 513, 767, 768,
            1023, 2048,
        ] {
            let seed = (len as u32).wrapping_mul(0x9e37_79b9);
            let expected = unsafe { crc32_slicing(seed, data.as_ptr(), len) };
            let actual = unsafe { pclmul::crc32_pclmul(seed, data.as_ptr(), len) };
            assert_eq!(actual, expected, "len {len}");
        }
    }

    #[cfg(target_arch = "x86_64")]
    #[test]
    fn avx512_matches_slicing() {
        if !has_avx512_vpclmul() {
            return;
        }
        let data: Vec<u8> = (0..70000u32)
            .map(|i| (i.wrapping_mul(53) >> 4) as u8)
            .collect();
        for len in [
            256usize, 257, 511, 512, 513, 767, 768, 1023, 1024, 1025, 1535, 1536, 2047, 2048, 4095,
            4096, 65535, 65536, 65537, 70000,
        ] {
            let seed = (len as u32).wrapping_mul(0x85eb_ca6b);
            let expected = unsafe { crc32_slicing(seed, data.as_ptr(), len) };
            let actual = unsafe { pclmul::crc32_avx512(seed, data.as_ptr(), len) };
            assert_eq!(actual, expected, "len {len}");
        }
    }

    #[cfg(target_arch = "x86_64")]
    #[test]
    fn avx512x4_matches_slicing() {
        if !has_avx512_vpclmul() {
            return;
        }
        let data: Vec<u8> = (0..70000u32)
            .map(|i| (i.wrapping_mul(71) >> 5) as u8)
            .collect();
        for len in [
            8192usize, 8193, 16383, 16384, 16385, 65535, 65536, 65537, 70000,
        ] {
            let seed = (len as u32).wrapping_mul(0xc2b2_ae35);
            let expected = unsafe { crc32_slicing(seed, data.as_ptr(), len) };
            let actual = unsafe { pclmul::crc32_avx512x4(seed, data.as_ptr(), len) };
            assert_eq!(actual, expected, "len {len}");
        }
    }

    #[test]
    fn randomized_lengths() {
        let mut state = 0x243F_6A88_85A3_08D3u64;
        let mut next = || {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            state
        };
        let data: Vec<u8> = (0..2048).map(|_| next() as u8).collect();
        for len in 0..data.len() {
            let seed = next() as u32;
            assert_eq!(
                update(seed, &data[..len]),
                reference(seed, &data[..len]),
                "len {len}"
            );
        }
    }
}
