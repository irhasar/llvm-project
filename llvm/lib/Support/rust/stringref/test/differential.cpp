//===-- differential.cpp - StringRef case conversion Rust vs C++ -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace llvm;

namespace {

[[gnu::noinline]] size_t ref_find_first_of(StringRef Hay, StringRef Chars,
                                           size_t From) {
  std::bitset<256> Bits;
  for (char C : Chars)
    Bits.set((unsigned char)C);
  for (size_t I = std::min(From, Hay.size()), E = Hay.size(); I != E; ++I)
    if (Bits.test((unsigned char)Hay[I]))
      return I;
  return StringRef::npos;
}

[[gnu::noinline]] std::string cpp_lower(StringRef S) {
  return std::string(map_iterator(S.begin(), toLower),
                     map_iterator(S.end(), toLower));
}

[[gnu::noinline]] std::string cpp_upper(StringRef S) {
  return std::string(map_iterator(S.begin(), toUpper),
                     map_iterator(S.end(), toUpper));
}

[[gnu::noinline]] std::string ref_lower(StringRef S) {
  std::string Result(S);
  for (char &C : Result)
    if (C >= 'A' && C <= 'Z')
      C += 'a' - 'A';
  return Result;
}

[[gnu::noinline]] std::string ref_upper(StringRef S) {
  std::string Result(S);
  for (char &C : Result)
    if (C >= 'a' && C <= 'z')
      C -= 'a' - 'A';
  return Result;
}

struct Counts {
  unsigned long long Checks = 0;
  unsigned long long Failures = 0;
};

void check(Counts &C, const char *Name, StringRef Got, StringRef Want) {
  ++C.Checks;
  if (Got == Want)
    return;
  ++C.Failures;
  if (C.Failures <= 10)
    std::printf("FAIL %s: got %zu bytes want %zu bytes\n", Name, Got.size(),
                Want.size());
}

void testCase(Counts &C, StringRef Hay) {
  check(C, "lower", Hay.lower(), ref_lower(Hay));
  check(C, "upper", Hay.upper(), ref_upper(Hay));

  static const std::string HighBytes = [] {
    std::string S;
    for (int I = 128; I != 200; ++I)
      S.push_back(static_cast<char>(I));
    return S;
  }();
  for (StringRef Chars : {StringRef(), StringRef(" ,;"),
                          StringRef("0123456789"),
                          StringRef("abcdefghijklmnopqrstuvwxyz0123456789"),
                          StringRef("\0", 1), StringRef("\x80\xff", 2),
                          StringRef("\0\x80\xff;", 4),
                          StringRef(HighBytes)}) {
    for (size_t From : {size_t(0), size_t(1), Hay.size() / 2, Hay.size(),
                        Hay.size() + 1}) {
      ++C.Checks;
      if (Hay.find_first_of(Chars, From) !=
          ref_find_first_of(Hay, Chars, From)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL find_first_of chars=%zu from %zu\n", Chars.size(),
                      From);
      }
    }
  }
}

void runGolden(Counts &C) {
  testCase(C, StringRef());
  testCase(C, "Hello, World! 123 {abcXYZ}");
  testCase(C, "ABC");
  testCase(C, "abc");
  testCase(C, "@[`{");
  testCase(C, StringRef("\0A\0z\0", 5));
}

void runRandom(Counts &C) {
  std::mt19937_64 Rng(0xc0ffee1234);
  std::string Hay;
  for (unsigned Case = 0; Case != 5000; ++Case) {
    size_t Len = Case < 64 ? Case : Rng() % 8192;
    Hay.resize(Len);
    for (char &Byte : Hay)
      Byte = static_cast<char>(Rng() & 0xff);
    testCase(C, Hay);
  }
}

enum class BenchBackend { Both, Cpp, Rust };

#ifdef LLVM_RUST_STRINGREF
constexpr bool HasRustBackend = true;
#else
constexpr bool HasRustBackend = false;
#endif

void benchmark(BenchBackend Backend) {
  constexpr unsigned Rounds = 2000;
  std::vector<std::string> Corpus;
  for (size_t Len : {32, 64, 256, 1024, 4096}) {
    std::string S(Len, 'a');
    for (size_t I = 0; I < Len; I += 3)
      S[I] = 'A';
    for (size_t I = 7; I < Len; I += 17)
      S[I] = " ,;"[I % 4];
    Corpus.push_back(std::move(S));
  }

  auto Time = [&](auto Fn) {
    auto Start = std::chrono::steady_clock::now();
    unsigned long long Sink = 0;
    for (unsigned R = 0; R != Rounds; ++R)
      for (const std::string &S : Corpus)
        Sink += Fn(StringRef(S)).size();
    auto End = std::chrono::steady_clock::now();
    double Ns = std::chrono::duration<double, std::nano>(End - Start).count();
    std::printf("  sink=%llu\n", Sink);
    return Ns / (double(Rounds) * Corpus.size());
  };

  if constexpr (!HasRustBackend) {
    auto ReportFallback = [&](const char *Name, auto Fn) {
      double Ns = Time(Fn);
      std::printf("benchmark %s: c++ fallback %.2f ns\n", Name, Ns);
    };
    ReportFallback("lower", [](StringRef S) { return S.lower(); });
    ReportFallback("upper", [](StringRef S) { return S.upper(); });

    std::vector<std::string> FindCorpus;
    for (size_t Len : {4096, 65536}) {
      std::string S(Len, 'a');
      S[Len - 1] = ';';
      FindCorpus.push_back(std::move(S));
    }
    auto TimeFindFallback = [&](auto Fn) {
      auto Start = std::chrono::steady_clock::now();
      unsigned long long Sink = 0;
      for (unsigned R = 0; R != Rounds; ++R)
        for (const std::string &S : FindCorpus)
          Sink += Fn(StringRef(S), StringRef(" ,;"));
      auto End = std::chrono::steady_clock::now();
      double Ns = std::chrono::duration<double, std::nano>(End - Start).count();
      std::printf("  sink=%llu\n", Sink);
      return Ns / (double(Rounds) * FindCorpus.size());
    };
    double FindNs = TimeFindFallback(
        [](StringRef S, StringRef C) { return S.find_first_of(C, 0); });
    std::printf("benchmark find_first_of: c++ fallback %.2f ns\n", FindNs);
    return;
  }

  auto Report = [&](const char *Name, auto Ref, auto Rust) {
    double C = 0.0;
    double R = 0.0;
    if (Backend != BenchBackend::Rust) {
      C = Time(Ref);
      std::printf("benchmark %s: c++%s %.2f ns\n", Name,
                  HasRustBackend ? "" : " fallback", C);
    }
    if (HasRustBackend && Backend != BenchBackend::Cpp) {
      R = Time(Rust);
      std::printf("benchmark %s: rust %.2f ns\n", Name, R);
    }
    if (HasRustBackend && Backend == BenchBackend::Both)
      std::printf("benchmark %s: speedup %.2fx\n", Name, C / R);
  };

  Report("lower", [](StringRef S) { return cpp_lower(S); },
         [](StringRef S) { return S.lower(); });
  Report("upper", [](StringRef S) { return cpp_upper(S); },
         [](StringRef S) { return S.upper(); });
  std::vector<std::string> FindCorpus;
  for (size_t Len : {4096, 65536}) {
    std::string S(Len, 'a');
    S[Len - 1] = ';';
    FindCorpus.push_back(std::move(S));
  }
  auto TimeFind = [&](auto Fn) {
    auto Start = std::chrono::steady_clock::now();
    unsigned long long Sink = 0;
    for (unsigned R = 0; R != Rounds; ++R)
      for (const std::string &S : FindCorpus)
        Sink += Fn(StringRef(S), StringRef(" ,;"));
    auto End = std::chrono::steady_clock::now();
    double Ns = std::chrono::duration<double, std::nano>(End - Start).count();
    std::printf("  sink=%llu\n", Sink);
    return Ns / (double(Rounds) * FindCorpus.size());
  };
  double FindC = 0.0;
  double FindR = 0.0;
  if (Backend != BenchBackend::Rust) {
    FindC = TimeFind(
        [](StringRef S, StringRef C) { return ref_find_first_of(S, C, 0); });
    std::printf("benchmark find_first_of: c++%s %.2f ns\n",
                HasRustBackend ? "" : " fallback", FindC);
  }
  if (HasRustBackend && Backend != BenchBackend::Cpp) {
    FindR = TimeFind(
        [](StringRef S, StringRef C) { return S.find_first_of(C, 0); });
    std::printf("benchmark find_first_of: rust %.2f ns\n", FindR);
  }
  if (HasRustBackend && Backend == BenchBackend::Both)
    std::printf("benchmark find_first_of: speedup %.2fx\n", FindC / FindR);
}

} // namespace

int main(int Argc, char **Argv) {
  bool NoChecks = false;
  BenchBackend Backend = BenchBackend::Both;
  for (int I = 1; I != Argc; ++I) {
    StringRef Arg(Argv[I]);
    if (Arg == "--no-checks") {
      NoChecks = true;
    } else if (Arg == "--bench-backend=cpp") {
      Backend = BenchBackend::Cpp;
    } else if (Arg == "--bench-backend=rust") {
      Backend = BenchBackend::Rust;
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", Argv[I]);
      return 2;
    }
  }

  if (Backend == BenchBackend::Rust && !HasRustBackend) {
    std::fprintf(stderr, "Rust backend is not built\n");
    return 2;
  }

  Counts C;
  if (!NoChecks) {
    runGolden(C);
    runRandom(C);
    std::printf("corpus: %llu checks, %llu mismatches\n", C.Checks,
                C.Failures);
    if (C.Failures)
      return 1;
  }
  benchmark(Backend);
  if (!NoChecks)
    std::printf("OK: Rust StringRef case conversion matches C++\n");
  return 0;
}
