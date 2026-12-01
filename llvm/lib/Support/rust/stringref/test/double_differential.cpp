//===-- double_differential.cpp - getAsDouble Rust fast path ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace llvm;

namespace {

bool refDouble(StringRef S, double &Result, bool AllowInexact) {
  APFloat F(0.0);
  auto StatusOrErr = F.convertFromString(S, APFloat::rmNearestTiesToEven);
  if (errorToBool(StatusOrErr.takeError()))
    return true;
  APFloat::opStatus Status = *StatusOrErr;
  if (Status != APFloat::opOK) {
    if (!AllowInexact || !(Status & APFloat::opInexact))
      return true;
  }
  Result = F.convertToDouble();
  return false;
}

} // namespace

int main() {
  size_t Checks = 0;
  size_t Failures = 0;
  std::vector<std::string> Corpus = {
      "0", "00", "000000", "-0", "+0", "1", "-1", "+1", "42", "9007199254740991",
      "9007199254740992", "9007199254740993", "12345678901234567890",
      "-9007199254740991", "0000000000000000000000000000000000000000001",
      "", "+", "-", "1.0", "1e3", "0x10", " 1", "1 ", "abc",
      "123.000", "1.23e2", "1.2300e2", "100e-2", "0.000e999", "-0.0",
      "1e0", "1.20e1", "9007199254740991.0", "9007199254740992e0"};
  std::string Zeros(65536, '0');
  std::string ZerosSign = "-" + Zeros;
  Corpus.push_back(Zeros);
  Corpus.push_back(ZerosSign);
  std::mt19937_64 Rng(0xd0u);
  for (unsigned I = 0; I != 5000; ++I) {
    uint64_t V = Rng() % 9007199254740993ULL;
    std::string S = std::to_string(V);
    if (Rng() & 1)
      S.insert(S.begin(), '-');
    Corpus.push_back(std::move(S));
  }
  for (const std::string &S : Corpus) {
    double Ref = 0.0, Got = 0.0;
    bool RefErr = refDouble(StringRef(S), Ref, false);
    bool GotErr = StringRef(S).getAsDouble(Got, false);
    ++Checks;
    if (RefErr != GotErr ||
        (!RefErr && std::memcmp(&Ref, &Got, sizeof(double)) != 0)) {
      ++Failures;
      if (Failures <= 5)
        std::printf("FAIL len=%zu refErr=%d gotErr=%d\n", S.size(), RefErr,
                    GotErr);
    }
  }
  std::printf("double corpus: %zu checks, %zu mismatches\n", Checks, Failures);

  auto Run = [](bool Rust, StringRef S) {
    volatile double Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 2000; ++R) {
      double D = 0;
      bool Err;
      if (Rust)
        Err = S.getAsDouble(D, false);
      else
        Err = refDouble(S, D, false);
      Sink += D + Err;
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() / 2000.0;
  };
  for (const auto &[Name, S] :
       {std::pair{"zero64K", StringRef(Zeros)},
        std::pair{"small", StringRef("123456789")},
        std::pair{"negative", StringRef("-9007199254740991")},
        std::pair{"decimal", StringRef("123.000")},
        std::pair{"exponent", StringRef("1.23e2")}}) {
    double Cpp = Run(false, S);
    double Rust = Run(true, S);
    std::printf("benchmark double %s: c++ %.2f ns rust %.2f ns speedup %.2fx\n",
                Name, Cpp, Rust, Cpp / Rust);
  }
  return Failures ? 1 : 0;
}
