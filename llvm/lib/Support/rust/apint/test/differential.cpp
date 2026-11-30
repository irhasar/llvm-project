//===-- differential.cpp - APInt base-10 Rust vs C++ ------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using namespace llvm;

namespace {

void refToString(const APInt &V, SmallVectorImpl<char> &Str, bool Signed,
                 bool Separators) {
  APInt Tmp(V);
  if (Signed && V.isNegative()) {
    Tmp.negate();
    Str.push_back('-');
  }
  unsigned Start = Str.size();
  int Pos = 0;
  while (Tmp.getBoolValue()) {
    uint64_t Digit;
    APInt::udivrem(Tmp, 10, Tmp, Digit);
    if (Separators && Pos % 3 == 0 && Pos > 0)
      Str.push_back('\'');
    Str.push_back('0' + Digit);
    ++Pos;
  }
  std::reverse(Str.begin() + Start, Str.end());
}

bool check(const APInt &V, bool Signed, bool Separators, size_t &Checks,
           size_t &Failures) {
  SmallVector<char, 256> Ref;
  SmallVector<char, 256> Got;
  refToString(V, Ref, Signed, Separators);
  V.toString(Got, 10, Signed, false, false, Separators);
  ++Checks;
  if (Ref != Got) {
    ++Failures;
    if (Failures <= 5)
      std::printf("FAIL width=%u signed=%d sep=%d ref=%.*s got=%.*s\n",
                  V.getBitWidth(), Signed, Separators, (int)Ref.size(),
                  Ref.data(), (int)Got.size(), Got.data());
    return false;
  }
  return true;
}

} // namespace

int main() {
  std::mt19937_64 Rng(0xa91u);
  size_t Checks = 0;
  size_t Failures = 0;
  std::vector<unsigned> Widths = {65, 66, 96, 127, 128, 129, 191, 256,
                                  257, 384, 511, 512};
  for (unsigned W : Widths) {
    unsigned N = APInt::getNumWords(W);
    for (unsigned I = 0; I != 200; ++I) {
      std::vector<uint64_t> Words(N);
      for (auto &Word : Words)
        Word = Rng();
      APInt V(W, ArrayRef<uint64_t>(Words));
      check(V, false, false, Checks, Failures);
      check(V, false, true, Checks, Failures);
      check(V, true, false, Checks, Failures);
      check(V, true, true, Checks, Failures);
    }
  }
  std::printf("apint corpus: %zu checks, %zu mismatches\n", Checks, Failures);

  auto Run = [](bool Rust, const APInt &V, bool Separators) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 2000; ++R) {
      SmallVector<char, 256> Str;
      if (Rust)
        V.toString(Str, 10, false, false, false, Separators);
      else
        refToString(V, Str, false, Separators);
      Sink += Str.size();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           2000.0;
  };
  for (unsigned W : {128u, 256u, 512u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    double Cpp = Run(false, V, false);
    double Rust = Run(true, V, false);
    std::printf("benchmark apint W=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  return Failures ? 1 : 0;
}
