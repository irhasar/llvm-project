//===-- differential.cpp - LEB128 size Rust vs C++ -------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/LEB128.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

using namespace llvm;

namespace {

unsigned ulebReference(uint64_t Value) {
  unsigned Size = 0;
  do {
    Value >>= 7;
    Size += sizeof(int8_t);
  } while (Value);
  return Size;
}

unsigned slebReference(int64_t Value) {
  unsigned Size = 0;
  int64_t Sign = Value >> (8 * sizeof(Value) - 1);
  bool IsMore;
  do {
    unsigned Byte = Value & 0x7f;
    Value >>= 7;
    IsMore = Value != Sign || ((Byte ^ Sign) & 0x40) != 0;
    Size += sizeof(int8_t);
  } while (IsMore);
  return Size;
}

void benchmark() {
  volatile uint64_t Sink = 0;
  constexpr int Rounds = 32;
  constexpr int Count = 1000000;
  auto RunU = [&](auto Fn) {
    uint64_t State = 0x123456789abcdefULL;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != Rounds; ++R)
      for (int I = 0; I != Count; ++I) {
        State = State * 6364136223846793005ULL + 1442695040888963407ULL;
        Sink += Fn(State);
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto RunS = [&](auto Fn) {
    uint64_t State = 0x123456789abcdefULL;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != Rounds; ++R)
      for (int I = 0; I != Count; ++I) {
        State = State * 6364136223846793005ULL + 1442695040888963407ULL;
        Sink += Fn(static_cast<int64_t>(State));
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto CppU = std::min(RunU(ulebReference), RunU(ulebReference));
  auto RustU = std::min(RunU(getULEB128Size), RunU(getULEB128Size));
  auto CppS = std::min(RunS(slebReference), RunS(slebReference));
  auto RustS = std::min(RunS(getSLEB128Size), RunS(getSLEB128Size));
  double Ops = static_cast<double>(Rounds) * Count;
  std::printf("benchmark uleb size: c++ %.3f ns rust %.3f ns speedup %.2fx\n",
              CppU / Ops, RustU / Ops, CppU / RustU);
  std::printf("benchmark sleb size: c++ %.3f ns rust %.3f ns speedup %.2fx\n",
              CppS / Ops, RustS / Ops, CppS / RustS);
}

} // namespace

int main() {
  const uint64_t Boundaries[] = {0,
                                 1,
                                 0x7f,
                                 0x80,
                                 0x3fff,
                                 0x4000,
                                 0x1fffff,
                                 0xffffffffULL,
                                 0x100000000ULL,
                                 ~0ULL,
                                 0x8000000000000000ULL,
                                 0x7fffffffffffffffULL};
  size_t Checks = 0;
  for (uint64_t Value : Boundaries) {
    if (getULEB128Size(Value) != ulebReference(Value) ||
        getSLEB128Size(static_cast<int64_t>(Value)) !=
            slebReference(static_cast<int64_t>(Value))) {
      std::fprintf(stderr, "boundary mismatch\n");
      return 1;
    }
    Checks += 2;
  }
  uint64_t State = 0x9e3779b97f4a7c15ULL;
  for (int I = 0; I != 1000000; ++I) {
    State = State * 6364136223846793005ULL + 1442695040888963407ULL;
    if (getULEB128Size(State) != ulebReference(State) ||
        getSLEB128Size(static_cast<int64_t>(State)) !=
            slebReference(static_cast<int64_t>(State))) {
      std::fprintf(stderr, "random mismatch at %d\n", I);
      return 1;
    }
    Checks += 2;
  }
  std::printf("corpus: %zu checks, 0 mismatches\n", Checks);
  benchmark();
  std::printf("OK: Rust LEB128 sizes match C++\n");
}
