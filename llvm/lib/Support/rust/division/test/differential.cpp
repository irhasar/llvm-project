//===-- differential.cpp - signed division magic Rust/C++ check --*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/APInt.h"
#include "llvm/Support/DivisionByConstantInfo.h"

#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using namespace llvm;

namespace {

SignedDivisionByConstantInfo refSigned(const APInt &D) {
  APInt Delta;
  APInt SignedMin = APInt::getSignedMinValue(D.getBitWidth());
  SignedDivisionByConstantInfo Retval;
  APInt AD = D.abs();
  APInt T = SignedMin + (D.lshr(D.getBitWidth() - 1));
  APInt ANC = T - 1 - T.urem(AD);
  unsigned P = D.getBitWidth() - 1;
  APInt Q1, R1, Q2, R2;
  APInt::udivrem(SignedMin, ANC, Q1, R1);
  APInt::udivrem(SignedMin, AD, Q2, R2);
  do {
    P = P + 1;
    Q1 <<= 1;
    R1 <<= 1;
    if (R1.uge(ANC)) {
      ++Q1;
      R1 -= ANC;
    }
    Q2 <<= 1;
    R2 <<= 1;
    if (R2.uge(AD)) {
      ++Q2;
      R2 -= AD;
    }
    Delta = AD;
    Delta -= R2;
  } while (Q1.ult(Delta) || (Q1 == Delta && R1.isZero()));
  Retval.Magic = std::move(Q2);
  ++Retval.Magic;
  if (D.isNegative())
    Retval.Magic.negate();
  Retval.ShiftAmount = P - D.getBitWidth();
  return Retval;
}

UnsignedDivisionByConstantInfo refUnsigned(const APInt &D,
                                           unsigned LeadingZeros,
                                           bool AllowEven, bool AllowWiden) {
  APInt Delta;
  UnsignedDivisionByConstantInfo Retval;
  Retval.IsAdd = false;
  Retval.Widen = false;
  APInt AllOnes =
      APInt::getLowBitsSet(D.getBitWidth(), D.getBitWidth() - LeadingZeros);
  APInt SignedMin = APInt::getSignedMinValue(D.getBitWidth());
  APInt SignedMax = APInt::getSignedMaxValue(D.getBitWidth());
  APInt NC = AllOnes - (AllOnes + 1 - D).urem(D);
  unsigned P = D.getBitWidth() - 1;
  APInt Q1, R1, Q2, R2;
  APInt::udivrem(SignedMin, NC, Q1, R1);
  APInt::udivrem(SignedMax, D, Q2, R2);
  do {
    P = P + 1;
    if (R1.uge(NC - R1)) {
      Q1 <<= 1;
      ++Q1;
      R1 <<= 1;
      R1 -= NC;
    } else {
      Q1 <<= 1;
      R1 <<= 1;
    }
    if ((R2 + 1).uge(D - R2)) {
      if (Q2.uge(SignedMax))
        Retval.IsAdd = true;
      Q2 <<= 1;
      ++Q2;
      R2 <<= 1;
      ++R2;
      R2 -= D;
    } else {
      if (Q2.uge(SignedMin))
        Retval.IsAdd = true;
      Q2 <<= 1;
      R2 <<= 1;
      ++R2;
    }
    Delta = D;
    --Delta;
    Delta -= R2;
  } while (P < D.getBitWidth() * 2 &&
           (Q1.ult(Delta) || (Q1 == Delta && R1.isZero())));
  if (Retval.IsAdd && !D[0] && AllowEven) {
    unsigned PreShift = D.countr_zero();
    APInt ShiftedD = D.lshr(PreShift);
    Retval = refUnsigned(ShiftedD, LeadingZeros + PreShift, true, false);
    Retval.PreShift = PreShift;
    return Retval;
  }
  Retval.Magic = std::move(Q2);
  ++Retval.Magic;
  Retval.PostShift = P - D.getBitWidth();
  if (Retval.IsAdd)
    Retval.PostShift -= 1;
  Retval.PreShift = 0;
  if (Retval.IsAdd && AllowWiden) {
    unsigned W = D.getBitWidth();
    unsigned OriginalShift = Retval.PostShift + W + 1;
    Retval.Magic = (APInt::getOneBitSet(W * 2, W) + Retval.Magic.zext(W * 2))
                       .shl(W * 2 - OriginalShift);
    Retval.IsAdd = false;
    Retval.PostShift = 0;
    Retval.Widen = true;
  }
  return Retval;
}

} // namespace

int main() {
  std::mt19937_64 Rng(0x5eed1234);
  size_t Checks = 0;
  size_t Failures = 0;
  for (unsigned W = 3; W <= 64; ++W) {
    for (unsigned I = 0; I != 300; ++I) {
      uint64_t Bits = Rng();
      if (W < 64)
        Bits &= (1ull << W) - 1;
      if (Bits == 0)
        Bits = 1;
      APInt D(W, Bits);
      auto Ref = refSigned(D);
      auto Got = SignedDivisionByConstantInfo::get(D);
      ++Checks;
      if (Ref.Magic != Got.Magic || Ref.ShiftAmount != Got.ShiftAmount) {
        ++Failures;
        if (Failures <= 5)
          std::printf("FAIL signed W=%u D=%llu\n", W,
                      static_cast<unsigned long long>(Bits));
      }
    }
  }
  std::printf("signed division corpus: %zu checks, %zu mismatches\n", Checks,
              Failures);
  for (unsigned W = 2; W <= 64; ++W) {
    for (unsigned I = 0; I != 300; ++I) {
      uint64_t Bits = Rng();
      if (W < 64)
        Bits &= (1ull << W) - 1;
      if (Bits <= 1)
        Bits += 2;
      unsigned Leading = I % W;
      bool AllowEven = (I & 1) != 0;
      bool AllowWiden = (I & 2) != 0;
      APInt D(W, Bits);
      APInt AllOnes = APInt::getLowBitsSet(W, W - Leading);
      APInt NC = AllOnes - (AllOnes + 1 - D).urem(D);
      if (NC.isZero())
        continue;
      if (AllowEven && Leading + D.countr_zero() >= W)
        continue;
      auto Ref = refUnsigned(D, Leading, AllowEven, AllowWiden);
      auto Got = UnsignedDivisionByConstantInfo::get(D, Leading, AllowEven,
                                                    AllowWiden);
      ++Checks;
      if (Ref.Magic != Got.Magic || Ref.IsAdd != Got.IsAdd ||
          Ref.PostShift != Got.PostShift || Ref.PreShift != Got.PreShift ||
          Ref.Widen != Got.Widen) {
        ++Failures;
        if (Failures <= 5)
          std::printf("FAIL unsigned W=%u D=%llu leading=%u even=%d widen=%d\n",
                      W, static_cast<unsigned long long>(Bits), Leading,
                      AllowEven, AllowWiden);
      }
    }
  }
  std::printf("division corpus: %zu checks, %zu mismatches\n", Checks,
              Failures);

  auto Run = [](bool Rust, unsigned W, const std::vector<uint64_t> &Values) {
    volatile uint64_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 200; ++R)
      for (uint64_t V : Values) {
        APInt D(W, V);
        auto Info = Rust ? SignedDivisionByConstantInfo::get(D) : refSigned(D);
        Sink += Info.Magic.getZExtValue();
        Sink += Info.ShiftAmount;
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           (200.0 * Values.size());
  };
  for (unsigned W : {32u, 64u}) {
    std::vector<uint64_t> Values;
    for (unsigned I = 0; I != 128; ++I) {
      uint64_t V = Rng();
      if (W < 64)
        V &= (1ull << W) - 1;
      if (V == 0)
        V = 1;
      Values.push_back(V);
    }
    double Cpp = Run(false, W, Values);
    double Rust = Run(true, W, Values);
    std::printf("benchmark signed W=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  auto RunUnsigned = [](bool Rust, unsigned W,
                        const std::vector<uint64_t> &Values) {
    volatile uint64_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 200; ++R)
      for (uint64_t V : Values) {
        APInt D(W, V);
        auto Info = Rust ? UnsignedDivisionByConstantInfo::get(D)
                         : refUnsigned(D, 0, true, false);
        Sink += Info.Magic.getZExtValue();
        Sink += Info.PostShift + Info.IsAdd + Info.PreShift;
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           (200.0 * Values.size());
  };
  for (unsigned W : {32u, 64u}) {
    std::vector<uint64_t> Values;
    for (unsigned I = 0; I != 128; ++I) {
      uint64_t V = Rng();
      if (W < 64)
        V &= (1ull << W) - 1;
      if (V <= 1)
        V += 2;
      Values.push_back(V);
    }
    double Cpp = RunUnsigned(false, W, Values);
    double Rust = RunUnsigned(true, W, Values);
    std::printf("benchmark unsigned W=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  auto RunUnsignedWiden = [](bool Rust, unsigned W,
                              const std::vector<uint64_t> &Values) {
    volatile uint64_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 200; ++R)
      for (uint64_t V : Values) {
        APInt D(W, V);
        auto Info = Rust ? UnsignedDivisionByConstantInfo::get(D, 0, true, true)
                         : refUnsigned(D, 0, true, true);
        Sink += Info.Magic.getZExtValue();
        Sink += Info.PostShift + Info.IsAdd + Info.PreShift + Info.Widen;
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           (200.0 * Values.size());
  };
  for (unsigned W : {32u, 64u}) {
    std::vector<uint64_t> Values;
    for (unsigned I = 0; I != 128; ++I) {
      uint64_t V = Rng();
      if (W < 64)
        V &= (1ull << W) - 1;
      if (V <= 1)
        V += 2;
      Values.push_back(V);
    }
    double Cpp = RunUnsignedWiden(false, W, Values);
    double Rust = RunUnsignedWiden(true, W, Values);
    std::printf("benchmark unsigned widen W=%u: c++ %.2f ns rust %.2f ns "
                "speedup %.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  auto RunUnsignedLeading = [](bool Rust, unsigned W, unsigned Leading,
                                 const std::vector<uint64_t> &Values) {
    volatile uint64_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 200; ++R)
      for (uint64_t V : Values) {
        APInt D(W, V);
        auto Info = Rust ? UnsignedDivisionByConstantInfo::get(D, Leading)
                         : refUnsigned(D, Leading, true, false);
        Sink += Info.Magic.getZExtValue();
        Sink += Info.PostShift + Info.IsAdd + Info.PreShift;
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           (200.0 * Values.size());
  };
  for (unsigned W : {32u, 64u}) {
    unsigned Leading = W / 4;
    std::vector<uint64_t> Values;
    for (unsigned I = 0; I != 128; ++I) {
      uint64_t V = Rng();
      if (W < 64)
        V &= (1ull << W) - 1;
      if (V <= 1)
        V += 2;
      Values.push_back(V);
    }
    double Cpp = RunUnsignedLeading(false, W, Leading, Values);
    double Rust = RunUnsignedLeading(true, W, Leading, Values);
    std::printf("benchmark unsigned leading W=%u: c++ %.2f ns rust %.2f ns "
                "speedup %.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  return Failures ? 1 : 0;
}
