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
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using namespace llvm;

namespace {

void refToString(const APInt &V, SmallVectorImpl<char> &Str, bool Signed,
                 bool Separators, unsigned Radix = 10, bool Upper = false) {
  const char *Lower = "0123456789abcdefghijklmnopqrstuvwxyz";
  const char *UpperDigits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const char *Digits = Upper ? UpperDigits : Lower;
  unsigned Grouping = (Radix == 8 || Radix == 10) ? 3 : 4;
  APInt Tmp(V);
  if (Signed && V.isNegative()) {
    Tmp.negate();
    Str.push_back('-');
  }
  unsigned Start = Str.size();
  int Pos = 0;
  while (Tmp.getBoolValue()) {
    uint64_t Digit;
    APInt::udivrem(Tmp, Radix, Tmp, Digit);
    if (Separators && Pos % Grouping == 0 && Pos > 0)
      Str.push_back('\'');
    Str.push_back(Digits[Digit]);
    ++Pos;
  }
  std::reverse(Str.begin() + Start, Str.end());
}

bool refConsume(StringRef &Str, APInt &Result, unsigned Radix = 10) {
  StringRef Original = Str;
  if (Original.empty())
    return true;
  Str = Str.ltrim('0');
  if (Str.empty()) {
    Result = APInt(64, 0);
    return false;
  }
  unsigned Log2Radix = 0;
  while ((1U << Log2Radix) < Radix)
    ++Log2Radix;
  unsigned BitWidth = Log2Radix * Str.size();
  if (BitWidth < Result.getBitWidth())
    BitWidth = Result.getBitWidth();
  else if (BitWidth > Result.getBitWidth())
    Result = Result.zext(BitWidth);
  APInt RadixAP(BitWidth, Radix);
  APInt CharAP(BitWidth, 0);
  Result = 0;
  while (!Str.empty()) {
    unsigned CharVal;
    if (Str[0] >= '0' && Str[0] <= '9')
      CharVal = Str[0] - '0';
    else if (Str[0] >= 'a' && Str[0] <= 'z')
      CharVal = Str[0] - 'a' + 10;
    else if (Str[0] >= 'A' && Str[0] <= 'Z')
      CharVal = Str[0] - 'A' + 10;
    else
      break;
    if (CharVal >= Radix)
      break;
    Result *= RadixAP;
    CharAP = CharVal;
    Result += CharAP;
    Str = Str.substr(1);
  }
  return Str.size() == Original.size();
}

bool refConsumeShift(StringRef &Str, APInt &Result, unsigned Radix) {
  StringRef Original = Str;
  if (Original.empty())
    return true;
  Str = Str.ltrim('0');
  if (Str.empty()) {
    Result = APInt(64, 0);
    return false;
  }
  unsigned Log2Radix = 0;
  while ((1U << Log2Radix) < Radix)
    ++Log2Radix;
  unsigned BitWidth = Log2Radix * Str.size();
  if (BitWidth < Result.getBitWidth())
    BitWidth = Result.getBitWidth();
  else if (BitWidth > Result.getBitWidth())
    Result = Result.zext(BitWidth);
  Result = 0;
  while (!Str.empty()) {
    unsigned CharVal;
    if (Str[0] >= '0' && Str[0] <= '9')
      CharVal = Str[0] - '0';
    else if (Str[0] >= 'a' && Str[0] <= 'z')
      CharVal = Str[0] - 'a' + 10;
    else if (Str[0] >= 'A' && Str[0] <= 'Z')
      CharVal = Str[0] - 'A' + 10;
    else
      break;
    if (CharVal >= Radix)
      break;
    Result <<= Log2Radix;
    Result += CharVal;
    Str = Str.substr(1);
  }
  return Str.size() == Original.size();
}

bool checkParse(StringRef Input, size_t &Checks, size_t &Failures,
                unsigned Radix = 10) {
  StringRef RefRem = Input;
  StringRef GotRem = Input;
  APInt Ref(64, 0);
  APInt Got(64, 0);
  bool RefFailed = refConsume(RefRem, Ref, Radix);
  bool GotFailed = GotRem.consumeInteger(Radix, Got);
  ++Checks;
  if (RefFailed != GotFailed || RefRem != GotRem || Ref != Got) {
    ++Failures;
    if (Failures <= 5)
      std::printf("FAIL parse '%.*s' refFail=%d gotFail=%d refRem='%.*s' "
                  "gotRem='%.*s'\n",
                  (int)Input.size(), Input.data(), RefFailed, GotFailed,
                  (int)RefRem.size(), RefRem.data(), (int)GotRem.size(),
                  GotRem.data());
    return false;
  }
  return true;
}

bool checkFromString(StringRef Input, unsigned Radix, size_t &Checks,
                     size_t &Failures) {
  constexpr unsigned W = 8192;
  StringRef RefRem = Input;
  APInt Ref(W, 0);
  refConsume(RefRem, Ref, Radix);
  Ref = Ref.zext(W);
  APInt Got(W, Input, Radix);
  ++Checks;
  if (Ref != Got) {
    ++Failures;
    if (Failures <= 5)
      std::printf("FAIL fromString R=%u '%.*s'\n", Radix, (int)Input.size(),
                  Input.data());
    return false;
  }
  return true;
}

std::string makeWideDigits(std::mt19937_64 &Rng, unsigned W, unsigned Radix) {
  static const char Digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
  size_t Len;
  switch (Radix) {
  case 2: Len = W; break;
  case 8: Len = W / 3; break;
  case 16: Len = W / 4; break;
  case 10: Len = (size_t(W) * 30103) / 100000; break;
  case 36: Len = (size_t(W) * 193) / 1000; break;
  default: llvm_unreachable("unsupported radix");
  }
  std::string S(Len, '0');
  for (char &C : S)
    C = Digits[Rng() % Radix];
  S[0] = Digits[1 + Rng() % (Radix - 1)];
  return S;
}

bool checkWideParse(StringRef Input, unsigned W, unsigned Radix,
                    size_t &Checks, size_t &Failures) {
  StringRef RefRem = Input;
  unsigned Log2Radix = 0;
  while ((1U << Log2Radix) < Radix)
    ++Log2Radix;
  unsigned RefW = std::max(W, Log2Radix * unsigned(Input.size()));
  APInt Ref(RefW, 0);
  bool RefFailed = (Radix == 2 || Radix == 8 || Radix == 16)
                       ? refConsumeShift(RefRem, Ref, Radix)
                       : refConsume(RefRem, Ref, Radix);
  APInt Got(W, Input, Radix);
  ++Checks;
  if (RefFailed || !RefRem.empty() || Ref.trunc(W) != Got) {
    ++Failures;
    if (Failures <= 5)
      std::printf("FAIL wide parse R=%u W=%u '%.*s'\n", Radix, W,
                  (int)Input.size(), Input.data());
    return false;
  }
  return true;
}

void refToStringShift(const APInt &V, SmallVectorImpl<char> &Str, bool Signed,
                      bool Separators, unsigned Radix, bool Upper) {
  const char *Lower = "0123456789abcdefghijklmnopqrstuvwxyz";
  const char *UpperDigits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  const char *Digits = Upper ? UpperDigits : Lower;
  APInt Tmp(V);
  if (Signed && V.isNegative()) {
    Tmp.negate();
    Str.push_back('-');
  }
  unsigned Start = Str.size();
  unsigned ShiftAmt = Radix == 16 ? 4 : (Radix == 8 ? 3 : 1);
  unsigned MaskAmt = Radix - 1;
  int Pos = 0;
  while (Tmp.getBoolValue()) {
    unsigned Digit = unsigned(Tmp.getRawData()[0]) & MaskAmt;
    if (Separators && Pos % 4 == 0 && Pos > 0)
      Str.push_back('\'');
    Str.push_back(Digits[Digit]);
    Tmp.lshrInPlace(ShiftAmt);
    ++Pos;
  }
  std::reverse(Str.begin() + Start, Str.end());
}

bool check(const APInt &V, bool Signed, bool Separators, size_t &Checks,
           size_t &Failures, unsigned Radix = 10, bool Upper = false) {
  SmallVector<char, 256> Ref;
  SmallVector<char, 256> Got;
  refToString(V, Ref, Signed, Separators, Radix, Upper);
  V.toString(Got, Radix, Signed, false, Upper, Separators);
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

enum class BenchBackend { Both, Cpp, Rust };

void runWideFormat(std::mt19937_64 &Rng, BenchBackend Backend,
                   unsigned RoundsOverride, unsigned OnlyRadix) {
  for (unsigned W : {8192u, 16384u, 32768u, 65536u, 131072u, 262144u, 1048576u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    unsigned Iterations =
        RoundsOverride ? RoundsOverride : (W >= 65536 ? 1 : (W >= 32768 ? 5 : 20));
    auto Run = [&](bool Rust, unsigned Radix) {
      volatile size_t Sink = 0;
      auto Start = std::chrono::steady_clock::now();
      for (unsigned R = 0; R != Iterations; ++R) {
        SmallVector<char, 4096> Str;
        if (Rust)
          V.toString(Str, Radix, false, false, false, false);
        else
          refToStringShift(V, Str, false, false, Radix, false);
        Sink += Str.size();
      }
      auto End = std::chrono::steady_clock::now();
      return std::chrono::duration<double, std::nano>(End - Start).count() /
             Iterations;
    };
    for (unsigned Radix : {2u, 8u, 16u}) {
      if (OnlyRadix != 0 && Radix != OnlyRadix)
        continue;
      double Cpp = 0;
      double Rust = 0;
      if (Backend != BenchBackend::Rust)
        Cpp = Run(false, Radix);
      if (Backend != BenchBackend::Cpp)
        Rust = Run(true, Radix);
      if (Backend == BenchBackend::Both)
        std::printf("benchmark powfmt r=%u W=%u: c++ %.2f ns rust %.2f ns "
                    "speedup %.2fx\n",
                    Radix, W, Cpp, Rust, Cpp / Rust);
      else if (Backend == BenchBackend::Cpp)
        std::printf("benchmark powfmt r=%u W=%u: c++ %.2f ns\n", Radix, W,
                    Cpp);
      else
        std::printf("benchmark powfmt r=%u W=%u: rust %.2f ns\n", Radix, W,
                    Rust);
    }
  }
}

void runWideDecimal(std::mt19937_64 &Rng, BenchBackend Backend,
                    unsigned RoundsOverride) {
  for (unsigned W : {65536u, 131072u, 262144u, 1048576u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    unsigned Iterations = RoundsOverride ? RoundsOverride : 1;
    auto Run = [&](bool Rust) {
      volatile size_t Sink = 0;
      auto Start = std::chrono::steady_clock::now();
      for (unsigned R = 0; R != Iterations; ++R) {
        SmallVector<char, 256> Str;
        if (Rust)
          V.toString(Str, 10, false, false, false, false);
        else
          refToString(V, Str, false, false, 10, false);
        Sink += Str.size();
      }
      auto End = std::chrono::steady_clock::now();
      return std::chrono::duration<double, std::nano>(End - Start).count() /
             Iterations;
    };
    double Cpp = 0;
    double Rust = 0;
    if (Backend != BenchBackend::Rust)
      Cpp = Run(false);
    if (Backend != BenchBackend::Cpp)
      Rust = Run(true);
    if (Backend == BenchBackend::Both)
      std::printf("benchmark decimal W=%u: c++ %.2f ns rust %.2f ns speedup "
                  "%.2fx\n",
                  W, Cpp, Rust, Cpp / Rust);
    else if (Backend == BenchBackend::Cpp)
      std::printf("benchmark decimal W=%u: c++ %.2f ns\n", W, Cpp);
    else
      std::printf("benchmark decimal W=%u: rust %.2f ns\n", W, Rust);
  }
}

void runWideParse(std::mt19937_64 &Rng, BenchBackend Backend,
                  unsigned RoundsOverride) {
  auto RunRadix = [&](unsigned Radix, unsigned W) {
    std::string S = makeWideDigits(Rng, W, Radix);
    unsigned Iterations = RoundsOverride ? RoundsOverride : 1;
    auto Run = [&](bool Rust) {
      volatile size_t Sink = 0;
      auto Start = std::chrono::steady_clock::now();
      for (unsigned R = 0; R != Iterations; ++R) {
        if (Rust) {
          APInt V(W, StringRef(S), Radix);
          Sink += V.getNumWords();
        } else {
          StringRef Rem = S;
          unsigned Log2Radix = 0;
          while ((1U << Log2Radix) < Radix)
            ++Log2Radix;
          unsigned RefW = std::max(W, Log2Radix * unsigned(S.size()));
          APInt V(RefW, 0);
          if (Radix == 2 || Radix == 8 || Radix == 16)
            refConsumeShift(Rem, V, Radix);
          else
            refConsume(Rem, V, Radix);
          Sink += V.getNumWords();
        }
      }
      auto End = std::chrono::steady_clock::now();
      return std::chrono::duration<double, std::nano>(End - Start).count() /
             Iterations;
    };
    double Cpp = 0;
    double Rust = 0;
    if (Backend != BenchBackend::Rust)
      Cpp = Run(false);
    if (Backend != BenchBackend::Cpp)
      Rust = Run(true);
    if (Backend == BenchBackend::Both)
      std::printf("benchmark parse r=%u W=%u: c++ %.2f ns rust %.2f ns "
                  "speedup %.2fx\n",
                  Radix, W, Cpp, Rust, Cpp / Rust);
    else if (Backend == BenchBackend::Cpp)
      std::printf("benchmark parse r=%u W=%u: c++ %.2f ns\n", Radix, W, Cpp);
    else
      std::printf("benchmark parse r=%u W=%u: rust %.2f ns\n", Radix, W, Rust);
  };
  for (unsigned Radix : {2u, 8u, 16u})
    RunRadix(Radix, 262144);
  for (unsigned Radix : {10u, 36u})
    RunRadix(Radix, 65536);
}

int main(int argc, char **argv) {
  bool NoChecks = false;
  bool WideOnly = false;
  bool DecimalOnly = false;
  bool ParseOnly = false;
  BenchBackend Backend = BenchBackend::Both;
  unsigned WideRounds = 0;
  unsigned WideRadix = 0;
  for (int I = 1; I != argc; ++I) {
    StringRef Arg(argv[I]);
    if (Arg == "--no-checks") {
      NoChecks = true;
    } else if (Arg == "--bench=wide") {
      WideOnly = true;
    } else if (Arg == "--bench=decimal") {
      DecimalOnly = true;
    } else if (Arg == "--bench=parse") {
      ParseOnly = true;
    } else if (Arg == "--bench-backend=cpp") {
      Backend = BenchBackend::Cpp;
    } else if (Arg == "--bench-backend=rust") {
      Backend = BenchBackend::Rust;
    } else if (Arg.consume_front("--wide-rounds=")) {
      if (Arg.getAsInteger(10, WideRounds)) {
        std::fprintf(stderr, "invalid --wide-rounds\n");
        return 2;
      }
    } else if (Arg.consume_front("--wide-radix=")) {
      if (Arg.getAsInteger(10, WideRadix) ||
          (WideRadix != 0 && WideRadix != 2 && WideRadix != 8 && WideRadix != 16)) {
        std::fprintf(stderr, "invalid --wide-radix\n");
        return 2;
      }
    } else {
      std::fprintf(stderr, "unknown option: %s\n", argv[I]);
      return 2;
    }
  }
  std::mt19937_64 Rng(0xa91u);
  size_t Checks = 0;
  size_t Failures = 0;
  const char *Base36Digits = "0123456789abcdefghijklmnopqrstuvwxyz";
  if (!NoChecks) {
  std::vector<unsigned> Widths = {65, 66, 96, 127, 128, 129, 191, 256,
                                  257, 384, 511, 512, 1024, 2048, 4096,
                                  8192, 16384, 32768, 65536, 131072, 262144};
  for (unsigned W : Widths) {
    unsigned N = APInt::getNumWords(W);
    unsigned Count = W >= 65536 ? 1 : (W >= 32768 ? 2 : 200);
    for (unsigned I = 0; I != Count; ++I) {
      std::vector<uint64_t> Words(N);
      for (auto &Word : Words)
        Word = Rng();
      APInt V(W, ArrayRef<uint64_t>(Words));
      check(V, false, false, Checks, Failures);
      check(V, false, true, Checks, Failures);
      check(V, true, false, Checks, Failures);
      check(V, true, true, Checks, Failures);
      check(V, false, false, Checks, Failures, 36, false);
      check(V, true, true, Checks, Failures, 36, true);
      check(V, false, false, Checks, Failures, 2, false);
      check(V, false, true, Checks, Failures, 2, false);
      check(V, false, false, Checks, Failures, 8, false);
      check(V, false, true, Checks, Failures, 8, false);
      check(V, true, false, Checks, Failures, 16, false);
      check(V, false, true, Checks, Failures, 16, true);
    }
  }
  for (unsigned Radix : {2u, 8u, 16u}) {
    std::string S = makeWideDigits(Rng, 262144, Radix);
    checkWideParse(StringRef(S), 262144, Radix, Checks, Failures);
  }
  for (unsigned Radix : {10u, 36u}) {
    std::string S = makeWideDigits(Rng, 65536, Radix);
    checkWideParse(StringRef(S), 65536, Radix, Checks, Failures);
  }
  {
    APInt V(65536, 1);
    V.setBit(65534);
    SmallVector<char, 64> Got;
    SmallVector<char, 64> Want;
    V.toString(Got, 10, false, false, false, false);
    refToString(V, Want, false, false, 10, false);
    ++Checks;
    if (Got != Want) {
      ++Failures;
      std::printf("FAIL max-width decimal boundary got=%zu want=%zu\n",
                  Got.size(), Want.size());
    }
  }
  for (unsigned I = 0; I != 1000; ++I) {
    unsigned Len = 1 + I % 300;
    std::string S;
    S.reserve(Len + 1);
    if (I % 7 == 0)
      S.push_back('0');
    for (unsigned J = 0; J != Len; ++J)
      S.push_back('0' + Rng() % 10);
    if (I % 5 == 0)
      S.push_back('x');
    checkParse(StringRef(S), Checks, Failures);
  }
  for (StringRef S : {"", "0", "0000", "123", "123abc", "abc", "-1", "+1"})
    checkParse(S, Checks, Failures);
  for (unsigned I = 0; I != 500; ++I) {
    unsigned Len = 1 + I % 300;
    std::string S;
    S.reserve(Len + 1);
    for (unsigned J = 0; J != Len; ++J)
      S.push_back(Base36Digits[Rng() % 36]);
    if (I % 5 == 0)
      S.push_back('!');
    checkParse(StringRef(S), Checks, Failures, 36);
  }
  for (StringRef S : {"", "0", "0000", "abcXYZ", "123abc", "ABC", "!", "-1"})
    checkParse(S, Checks, Failures, 36);
  const char *PowerDigits[] = {"01", "01234567", "0123456789abcdef"};
  for (unsigned Radix : {2u, 8u, 16u}) {
    const char *Alphabet = PowerDigits[Radix == 2 ? 0 : Radix == 8 ? 1 : 2];
    unsigned Base = Radix;
    for (unsigned I = 0; I != 200; ++I) {
      unsigned Len = 1 + I % 300;
      std::string S;
      S.reserve(Len + 1);
      for (unsigned J = 0; J != Len; ++J)
        S.push_back(Alphabet[Rng() % Base]);
      if (I % 5 == 0)
        S.push_back('!');
      checkParse(StringRef(S), Checks, Failures, Radix);
    }
  }

  for (unsigned Radix : {2u, 8u, 10u, 16u, 36u}) {
    const char *Alphabet = PowerDigits[Radix == 2 ? 0 : Radix == 8 ? 1 :
                                      Radix == 16 ? 2 : 0];
    for (unsigned I = 0; I != 100; ++I) {
      unsigned Len = 1 + I % 300;
      std::string S;
      S.reserve(Len);
      for (unsigned J = 0; J != Len; ++J) {
        unsigned D = Rng() % Radix;
        if (Radix == 10)
          S.push_back('0' + D);
        else if (Radix == 36)
          S.push_back(Base36Digits[D]);
        else
          S.push_back(Alphabet[D]);
      }
      checkFromString(StringRef(S), Radix, Checks, Failures);
    }
  }
  std::printf("apint corpus: %zu checks, %zu mismatches\n", Checks, Failures);
  }
  if (WideOnly) {
    runWideFormat(Rng, Backend, WideRounds, WideRadix);
    return Failures ? 1 : 0;
  }
  if (DecimalOnly) {
    runWideDecimal(Rng, Backend, WideRounds);
    return Failures ? 1 : 0;
  }
  if (ParseOnly) {
    runWideParse(Rng, Backend, WideRounds);
    return Failures ? 1 : 0;
  }

  auto RunN = [](bool Rust, const APInt &V, bool Separators, unsigned Radix,
                 bool Upper, unsigned Iterations) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (unsigned R = 0; R != Iterations; ++R) {
      SmallVector<char, 256> Str;
      if (Rust)
        V.toString(Str, Radix, false, false, Upper, Separators);
      else
        refToString(V, Str, false, Separators, Radix, Upper);
      Sink += Str.size();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           Iterations;
  };
  auto Run = [&](bool Rust, const APInt &V, bool Separators,
                 unsigned Radix = 10, bool Upper = false) {
    return RunN(Rust, V, Separators, Radix, Upper, 2000);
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
  auto RunParse = [](bool Rust, StringRef Input, unsigned Radix = 10) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 2000; ++R) {
      StringRef Rem = Input;
      APInt Result(64, 0);
      if (Rust)
        Rem.consumeInteger(Radix, Result);
      else
        refConsume(Rem, Result, Radix);
      Sink += Rem.size() + Result.getActiveBits();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           2000.0;
  };
  for (unsigned Len : {100u, 300u, 512u}) {
    std::string S;
    S.reserve(Len);
    for (unsigned I = 0; I != Len; ++I)
      S.push_back('0' + Rng() % 10);
    StringRef Input(S);
    double Cpp = RunParse(false, Input);
    double Rust = RunParse(true, Input);
    std::printf("benchmark parse len=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                Len, Cpp, Rust, Cpp / Rust);
  }
  for (unsigned W : {256u, 512u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    double Cpp = Run(false, V, false, 36, false);
    double Rust = Run(true, V, false, 36, false);
    std::printf("benchmark apint36 W=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  for (unsigned Len : {100u, 300u, 512u}) {
    std::string S;
    S.reserve(Len);
    for (unsigned I = 0; I != Len; ++I)
      S.push_back(Base36Digits[Rng() % 36]);
    StringRef Input(S);
    double Cpp = RunParse(false, Input, 36);
    double Rust = RunParse(true, Input, 36);
    std::printf("benchmark parse36 len=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                Len, Cpp, Rust, Cpp / Rust);
  }
  auto RunParsePower = [](bool Rust, StringRef Input, unsigned Radix) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 2000; ++R) {
      StringRef Rem = Input;
      APInt Result(64, 0);
      if (Rust)
        Rem.consumeInteger(Radix, Result);
      else
        refConsumeShift(Rem, Result, Radix);
      Sink += Rem.size() + Result.getActiveBits();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           2000.0;
  };
  const char *PowerAlphabet[] = {"01", "01234567", "0123456789abcdef"};
  for (unsigned Radix : {2u, 8u, 16u}) {
    const char *Alphabet = PowerAlphabet[Radix == 2 ? 0 : Radix == 8 ? 1 : 2];
    for (unsigned Len : {100u, 300u, 512u}) {
      std::string S;
      S.reserve(Len);
      for (unsigned I = 0; I != Len; ++I)
        S.push_back(Alphabet[Rng() % Radix]);
      StringRef Input(S);
      double Cpp = RunParsePower(false, Input, Radix);
      double Rust = RunParsePower(true, Input, Radix);
      std::printf("benchmark parsepow r=%u len=%u: c++ %.2f ns rust %.2f ns "
                  "speedup %.2fx\n",
                  Radix, Len, Cpp, Rust, Cpp / Rust);
    }
  }
  for (unsigned W : {1024u, 2048u, 4096u}) {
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
  auto RunFromString = [](bool Rust, StringRef Input, unsigned Radix,
                          unsigned W) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 1000; ++R) {
      if (Rust) {
        APInt V(W, Input, Radix);
        Sink += V.getActiveBits();
      } else {
        StringRef Rem = Input;
        APInt V(W, 0);
        refConsume(Rem, V, Radix);
        Sink += Rem.size() + V.getActiveBits();
      }
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           1000.0;
  };
  for (unsigned Radix : {10u, 36u, 16u}) {
    const char *Alphabet = Radix == 10 ? "0123456789" :
                           Radix == 36 ? Base36Digits :
                           "0123456789abcdef";
    for (unsigned Len : {100u, 300u, 512u}) {
      std::string S;
      S.reserve(Len);
      for (unsigned I = 0; I != Len; ++I)
        S.push_back(Alphabet[Rng() % Radix]);
      StringRef Input(S);
      double Cpp = RunFromString(false, Input, Radix, 4096);
      double Rust = RunFromString(true, Input, Radix, 4096);
      std::printf("benchmark fromString r=%u len=%u: c++ %.2f ns rust %.2f "
                  "ns speedup %.2fx\n",
                  Radix, Len, Cpp, Rust, Cpp / Rust);
    }
  }
  auto RunBinary = [](bool Rust, const APInt &V) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != 2000; ++R) {
      SmallVector<char, 4096> Str;
      if (Rust)
        V.toString(Str, 2, false, false, false, false);
      else
        refToStringShift(V, Str, false, false, 2, false);
      Sink += Str.size();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           2000.0;
  };
  for (unsigned W : {256u, 512u, 1024u, 4096u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    double Cpp = RunBinary(false, V);
    double Rust = RunBinary(true, V);
    std::printf("benchmark binary W=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  auto RunPowFormatN = [](bool Rust, const APInt &V, unsigned Radix,
                          bool Upper, unsigned Iterations) {
    volatile size_t Sink = 0;
    auto Start = std::chrono::steady_clock::now();
    for (unsigned R = 0; R != Iterations; ++R) {
      SmallVector<char, 4096> Str;
      if (Rust)
        V.toString(Str, Radix, false, false, Upper, false);
      else
        refToStringShift(V, Str, false, false, Radix, Upper);
      Sink += Str.size();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count() /
           Iterations;
  };
  auto RunPowFormat = [&](bool Rust, const APInt &V, unsigned Radix,
                          bool Upper) {
    return RunPowFormatN(Rust, V, Radix, Upper, 2000);
  };
  for (unsigned W : {256u, 512u, 1024u, 4096u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    for (unsigned Radix : {16u}) {
      double Cpp = RunPowFormat(false, V, Radix, false);
      double Rust = RunPowFormat(true, V, Radix, false);
      std::printf("benchmark powfmt r=%u W=%u: c++ %.2f ns rust %.2f ns "
                  "speedup %.2fx\n",
                  Radix, W, Cpp, Rust, Cpp / Rust);
    }
  }
  for (unsigned W : {8192u, 16384u, 32768u, 65536u, 131072u, 262144u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    unsigned Iterations = W >= 65536 ? 10 : 100;
    double Cpp = RunN(false, V, false, 10, false, Iterations);
    double Rust = RunN(true, V, false, 10, false, Iterations);
    std::printf("benchmark apint W=%u: c++ %.2f ns rust %.2f ns speedup "
                "%.2fx\n",
                W, Cpp, Rust, Cpp / Rust);
  }
  for (unsigned W : {8192u, 16384u, 32768u, 65536u, 131072u, 262144u}) {
    unsigned N = APInt::getNumWords(W);
    std::vector<uint64_t> Words(N);
    for (auto &Word : Words)
      Word = Rng();
    APInt V(W, ArrayRef<uint64_t>(Words));
    unsigned Iterations = W >= 65536 ? 1 : (W >= 32768 ? 5 : 20);
    for (unsigned Radix : {2u, 8u, 16u}) {
      double Cpp = RunPowFormatN(false, V, Radix, false, Iterations);
      double Rust = RunPowFormatN(true, V, Radix, false, Iterations);
      std::printf("benchmark powfmt r=%u W=%u: c++ %.2f ns rust %.2f ns "
                  "speedup %.2fx\n",
                  Radix, W, Cpp, Rust, Cpp / Rust);
    }
  }
  return Failures ? 1 : 0;
}
