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

[[gnu::noinline]] size_t ref_find_first_not_of(StringRef Hay, StringRef Chars,
                                               size_t From) {
  std::bitset<256> Bits;
  for (char C : Chars)
    Bits.set((unsigned char)C);
  for (size_t I = std::min(From, Hay.size()), E = Hay.size(); I != E; ++I)
    if (!Bits.test((unsigned char)Hay[I]))
      return I;
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_find_last_of(StringRef Hay, StringRef Chars,
                                          size_t From) {
  std::bitset<256> Bits;
  for (char C : Chars)
    Bits.set((unsigned char)C);
  for (size_t I = std::min(From, Hay.size()); I-- > 0;)
    if (Bits.test((unsigned char)Hay[I]))
      return I;
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_find_last_not_of(StringRef Hay, StringRef Chars,
                                              size_t From) {
  std::bitset<256> Bits;
  for (char C : Chars)
    Bits.set((unsigned char)C);
  for (size_t I = std::min(From, Hay.size()); I-- > 0;)
    if (!Bits.test((unsigned char)Hay[I]))
      return I;
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_find_first_not_of(StringRef Hay, char C,
                                               size_t From) {
  for (size_t I = std::min(From, Hay.size()), E = Hay.size(); I != E; ++I)
    if (Hay[I] != C)
      return I;
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_find_last_not_of(StringRef Hay, char C,
                                              size_t From) {
  for (size_t I = std::min(From, Hay.size()); I-- > 0;)
    if (Hay[I] != C)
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
      struct Case {
        const char *Name;
        size_t Got;
        size_t Want;
      } Cases[] = {
          {"find_first_of", Hay.find_first_of(Chars, From),
           ref_find_first_of(Hay, Chars, From)},
          {"find_first_not_of", Hay.find_first_not_of(Chars, From),
           ref_find_first_not_of(Hay, Chars, From)},
          {"find_last_of", Hay.find_last_of(Chars, From),
           ref_find_last_of(Hay, Chars, From)},
          {"find_last_not_of", Hay.find_last_not_of(Chars, From),
           ref_find_last_not_of(Hay, Chars, From)},
      };
      for (const Case &Case : Cases) {
        ++C.Checks;
        if (Case.Got != Case.Want) {
          ++C.Failures;
          if (C.Failures <= 10)
            std::printf("FAIL %s chars=%zu from %zu\n", Case.Name, Chars.size(),
                        From);
        }
      }
    }
  }

  for (char Char : {'a', 'A', '\0', static_cast<char>(0xff)}) {
    for (size_t From : {size_t(0), size_t(1), Hay.size() / 2, Hay.size(),
                        Hay.size() + 1}) {
      ++C.Checks;
      if (Hay.find_first_not_of(Char, From) !=
          ref_find_first_not_of(Hay, Char, From)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL find_first_not_of char from %zu\n", From);
      }
      ++C.Checks;
      if (Hay.find_last_not_of(Char, From) !=
          ref_find_last_not_of(Hay, Char, From)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL find_last_not_of char from %zu\n", From);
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

  std::vector<std::string> FindCorpus;
  for (size_t Len : {4096, 65536}) {
    std::string S(Len, 'a');
    S[Len - 1] = ';';
    FindCorpus.push_back(std::move(S));
  }
  std::vector<std::string> TrimCorpus;
  for (size_t Len : {4096, 65536})
    TrimCorpus.emplace_back(Len, ' ');
  std::vector<std::string> ShortFirstCorpus;
  std::vector<std::string> ShortLastCorpus;
  std::vector<std::string> ShortLast64Corpus;
  std::vector<std::string> ShortLast64MissCorpus;
  std::vector<std::string> ShortLast63PrefixCorpus;
  std::vector<std::string> ShortLast32To63MissCorpus;
  {
    std::string Last(64, ' ');
    Last[63] = 'x';
    ShortLast64Corpus.push_back(std::move(Last));
    ShortLast64MissCorpus.emplace_back(64, ' ');
    std::string Prefix(64, ' ');
    Prefix[62] = 'x';
    ShortLast63PrefixCorpus.push_back(std::move(Prefix));
    for (size_t Len : {size_t(32), size_t(63)})
      ShortLast32To63MissCorpus.emplace_back(Len, ' ');
  }
  for (size_t Len : {1, 2, 4, 8, 16, 32, 64}) {
    std::string First(Len, ' ');
    First[Len > 1 ? 1 : 0] = 'x';
    ShortFirstCorpus.push_back(std::move(First));
    std::string Last(Len, ' ');
    Last[Len - 1] = 'x';
    ShortLastCorpus.push_back(std::move(Last));
  }
  auto TimeFind = [&](const std::vector<std::string> &Set, auto Fn,
                      StringRef Chars) {
    auto Start = std::chrono::steady_clock::now();
    unsigned long long Sink = 0;
    for (unsigned R = 0; R != Rounds; ++R)
      for (const std::string &S : Set) {
        size_t Pos = Fn(StringRef(S), Chars);
        if (Pos != StringRef::npos)
          Sink += Pos;
      }
    auto End = std::chrono::steady_clock::now();
    double Ns = std::chrono::duration<double, std::nano>(End - Start).count();
    std::printf("  sink=%llu\n", Sink);
    return Ns / (double(Rounds) * Set.size());
  };

  if constexpr (!HasRustBackend) {
    auto ReportFallback = [&](const char *Name, auto Fn) {
      double Ns = Time(Fn);
      std::printf("benchmark %s: c++ fallback %.2f ns\n", Name, Ns);
    };
    ReportFallback("lower", [](StringRef S) { return S.lower(); });
    ReportFallback("upper", [](StringRef S) { return S.upper(); });
    double FirstOf = TimeFind(FindCorpus,
        [](StringRef S, StringRef C) { return S.find_first_of(C, 0); },
        " ,;");
    std::printf("benchmark find_first_of: c++ fallback %.2f ns\n", FirstOf);
    double FirstNot = TimeFind(TrimCorpus,
        [](StringRef S, StringRef C) { return S.find_first_not_of(C); }, " ");
    std::printf("benchmark find_first_not_of: c++ fallback %.2f ns\n",
                FirstNot);
    double LastOf = TimeFind(TrimCorpus,
        [](StringRef S, StringRef C) { return S.find_last_of(C); }, "x");
    std::printf("benchmark find_last_of: c++ fallback %.2f ns\n", LastOf);
    double LastNot = TimeFind(TrimCorpus,
        [](StringRef S, StringRef C) { return S.find_last_not_of(C); }, " ");
    std::printf("benchmark find_last_not_of: c++ fallback %.2f ns\n",
                LastNot);
    double FirstOfEarly = TimeFind(ShortFirstCorpus,
        [](StringRef S, StringRef C) { return S.find_first_of(C, 0); }, "x");
    std::printf("benchmark find_first_of early: c++ fallback %.2f ns\n",
                FirstOfEarly);
    double FirstNotEarly = TimeFind(ShortFirstCorpus,
        [](StringRef S, StringRef C) { return S.find_first_not_of(C); }, " ");
    std::printf("benchmark find_first_not_of early: c++ fallback %.2f ns\n",
                FirstNotEarly);
    double LastOfEarly = TimeFind(ShortLastCorpus,
        [](StringRef S, StringRef C) { return S.find_last_of(C); }, "x");
    std::printf("benchmark find_last_of early: c++ fallback %.2f ns\n",
                LastOfEarly);
    double LastNotEarly = TimeFind(ShortLastCorpus,
        [](StringRef S, StringRef C) { return S.find_last_not_of(C); }, " ");
    std::printf("benchmark find_last_not_of early: c++ fallback %.2f ns\n",
                LastNotEarly);
    double LastOf64 = TimeFind(ShortLast64Corpus,
        [](StringRef S, StringRef C) { return S.find_last_of(C); }, "x");
    std::printf("benchmark find_last_of 64B early: c++ fallback %.2f ns\n",
                LastOf64);
    double LastNot64 = TimeFind(ShortLast64Corpus,
        [](StringRef S, StringRef C) { return S.find_last_not_of(C); }, " ");
    std::printf("benchmark find_last_not_of 64B early: c++ fallback %.2f ns\n",
                LastNot64);
    double LastOf64Miss = TimeFind(ShortLast64MissCorpus,
        [](StringRef S, StringRef C) { return S.find_last_of(C); }, "x");
    std::printf("benchmark find_last_of 64B miss: c++ fallback %.2f ns\n",
                LastOf64Miss);
    double LastNot64Miss = TimeFind(ShortLast64MissCorpus,
        [](StringRef S, StringRef C) { return S.find_last_not_of(C); }, " ");
    std::printf("benchmark find_last_not_of 64B miss: c++ fallback %.2f ns\n",
                LastNot64Miss);
    double LastOf63Prefix = TimeFind(ShortLast63PrefixCorpus,
        [](StringRef S, StringRef C) { return S.find_last_of(C, 63); }, "x");
    std::printf("benchmark find_last_of 63B prefix early: c++ fallback %.2f ns\n",
                LastOf63Prefix);
    double LastNot63Prefix = TimeFind(ShortLast63PrefixCorpus,
        [](StringRef S, StringRef C) { return S.find_last_not_of(C, 63); },
        " ");
    std::printf(
        "benchmark find_last_not_of 63B prefix early: c++ fallback %.2f ns\n",
        LastNot63Prefix);
    double LastOf32To63Miss = TimeFind(ShortLast32To63MissCorpus,
        [](StringRef S, StringRef C) { return S.find_last_of(C); }, "x");
    std::printf("benchmark find_last_of 32-63B miss: c++ fallback %.2f ns\n",
                LastOf32To63Miss);
    double LastNot32To63Miss = TimeFind(ShortLast32To63MissCorpus,
        [](StringRef S, StringRef C) { return S.find_last_not_of(C); }, " ");
    std::printf(
        "benchmark find_last_not_of 32-63B miss: c++ fallback %.2f ns\n",
        LastNot32To63Miss);
    double FirstNotChar = TimeFind(ShortFirstCorpus,
        [](StringRef S, StringRef) { return S.find_first_not_of(' '); }, " ");
    std::printf("benchmark find_first_not_of char: c++ fallback %.2f ns\n",
                FirstNotChar);
    double LastNotChar = TimeFind(ShortLastCorpus,
        [](StringRef S, StringRef) { return S.find_last_not_of(' '); }, " ");
    std::printf("benchmark find_last_not_of char: c++ fallback %.2f ns\n",
                LastNotChar);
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
  auto ReportFind = [&](const char *Name, auto Ref, auto Rust,
                        const std::vector<std::string> &Set, StringRef Chars) {
    double C = 0.0;
    double R = 0.0;
    if (Backend != BenchBackend::Rust) {
      C = TimeFind(Set, Ref, Chars);
      std::printf("benchmark %s: c++ %.2f ns\n", Name, C);
    }
    if (Backend != BenchBackend::Cpp) {
      R = TimeFind(Set, Rust, Chars);
      std::printf("benchmark %s: rust %.2f ns\n", Name, R);
    }
    if (Backend == BenchBackend::Both)
      std::printf("benchmark %s: speedup %.2fx\n", Name, C / R);
  };

  ReportFind("find_first_of",
             [](StringRef S, StringRef C) { return ref_find_first_of(S, C, 0); },
             [](StringRef S, StringRef C) { return S.find_first_of(C, 0); },
             FindCorpus, " ,;");
  ReportFind("find_first_not_of",
             [](StringRef S, StringRef C) {
               return ref_find_first_not_of(S, C, 0);
             },
             [](StringRef S, StringRef C) { return S.find_first_not_of(C); },
             TrimCorpus, " ");
  ReportFind("find_last_of",
             [](StringRef S, StringRef C) {
               return ref_find_last_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_of(C); },
             TrimCorpus, "x");
  ReportFind("find_last_not_of",
             [](StringRef S, StringRef C) {
               return ref_find_last_not_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_not_of(C); },
             TrimCorpus, " ");
  ReportFind("find_first_of early",
             [](StringRef S, StringRef C) { return ref_find_first_of(S, C, 0); },
             [](StringRef S, StringRef C) { return S.find_first_of(C, 0); },
             ShortFirstCorpus, "x");
  ReportFind("find_first_not_of early",
             [](StringRef S, StringRef C) {
               return ref_find_first_not_of(S, C, 0);
             },
             [](StringRef S, StringRef C) { return S.find_first_not_of(C); },
             ShortFirstCorpus, " ");
  ReportFind("find_last_of early",
             [](StringRef S, StringRef C) {
               return ref_find_last_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_of(C); },
             ShortLastCorpus, "x");
  ReportFind("find_last_not_of early",
             [](StringRef S, StringRef C) {
               return ref_find_last_not_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_not_of(C); },
             ShortLastCorpus, " ");
  ReportFind("find_last_of 64B early",
             [](StringRef S, StringRef C) {
               return ref_find_last_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_of(C); },
             ShortLast64Corpus, "x");
  ReportFind("find_last_not_of 64B early",
             [](StringRef S, StringRef C) {
               return ref_find_last_not_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_not_of(C); },
             ShortLast64Corpus, " ");
  ReportFind("find_last_of 64B miss",
             [](StringRef S, StringRef C) {
               return ref_find_last_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_of(C); },
             ShortLast64MissCorpus, "x");
  ReportFind("find_last_not_of 64B miss",
             [](StringRef S, StringRef C) {
               return ref_find_last_not_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_not_of(C); },
             ShortLast64MissCorpus, " ");
  ReportFind("find_last_of 63B prefix early",
             [](StringRef S, StringRef C) {
               return ref_find_last_of(S, C, 63);
             },
             [](StringRef S, StringRef C) { return S.find_last_of(C, 63); },
             ShortLast63PrefixCorpus, "x");
  ReportFind("find_last_not_of 63B prefix early",
             [](StringRef S, StringRef C) {
               return ref_find_last_not_of(S, C, 63);
             },
             [](StringRef S, StringRef C) {
               return S.find_last_not_of(C, 63);
             },
             ShortLast63PrefixCorpus, " ");
  ReportFind("find_last_of 32-63B miss",
             [](StringRef S, StringRef C) {
               return ref_find_last_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_of(C); },
             ShortLast32To63MissCorpus, "x");
  ReportFind("find_last_not_of 32-63B miss",
             [](StringRef S, StringRef C) {
               return ref_find_last_not_of(S, C, StringRef::npos);
             },
             [](StringRef S, StringRef C) { return S.find_last_not_of(C); },
             ShortLast32To63MissCorpus, " ");
  ReportFind("find_first_not_of char",
             [](StringRef S, StringRef) {
               return ref_find_first_not_of(S, ' ', 0);
             },
             [](StringRef S, StringRef) { return S.find_first_not_of(' '); },
             ShortFirstCorpus, " ");
  ReportFind("find_last_not_of char",
             [](StringRef S, StringRef) {
               return ref_find_last_not_of(S, ' ', StringRef::npos);
             },
             [](StringRef S, StringRef) { return S.find_last_not_of(' '); },
             ShortLastCorpus, " ");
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
