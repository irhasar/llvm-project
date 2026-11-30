//===-- differential.cpp - StringExtras Rust vs C++ ----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace llvm;

namespace stringextras_test {
std::string referenceSnake(StringRef Input);
std::string referenceCamel(StringRef Input, bool CapitalizeFirst);
std::string shippedSnake(StringRef Input);
std::string shippedCamel(StringRef Input, bool CapitalizeFirst);
void referenceEscaped(StringRef Input, raw_ostream &Out);
void referenceHtml(StringRef Input, raw_ostream &Out);
void referenceLower(StringRef Input, raw_ostream &Out);
void referencePercent(StringRef Input, raw_ostream &Out);
std::pair<StringRef, StringRef> referenceGetToken(StringRef Input,
                                                  StringRef Delimiters);
void referenceSplit(StringRef Input, SmallVectorImpl<StringRef> &Out,
                    StringRef Delimiters);
} // namespace stringextras_test

namespace {

bool checkSnake(StringRef Input) {
  std::string Cpp = stringextras_test::referenceSnake(Input);
  std::string Rust = convertToSnakeFromCamelCase(Input);
  if (Cpp != Rust) {
    std::fprintf(stderr, "snake mismatch for '%.*s'\n",
                 static_cast<int>(Input.size()), Input.data());
    return false;
  }
  return true;
}

bool checkCamel(StringRef Input, bool CapitalizeFirst) {
  std::string Cpp = stringextras_test::referenceCamel(Input, CapitalizeFirst);
  std::string Rust = convertToCamelFromSnakeCase(Input, CapitalizeFirst);
  if (Cpp != Rust) {
    std::fprintf(stderr, "camel mismatch for '%.*s' capitalize=%d\n",
                 static_cast<int>(Input.size()), Input.data(),
                 CapitalizeFirst ? 1 : 0);
    return false;
  }
  return true;
}


bool checkPrint(StringRef Input) {
  std::string CppEscaped, RustEscaped;
  std::string CppHtml, RustHtml;
  std::string CppLower, RustLower;
  std::string CppPercent, RustPercent;
  {
    raw_string_ostream OS(CppEscaped);
    stringextras_test::referenceEscaped(Input, OS);
  }
  {
    raw_string_ostream OS(RustEscaped);
    printEscapedString(Input, OS);
  }
  {
    raw_string_ostream OS(CppHtml);
    stringextras_test::referenceHtml(Input, OS);
  }
  {
    raw_string_ostream OS(RustHtml);
    printHTMLEscaped(Input, OS);
  }
  {
    raw_string_ostream OS(CppLower);
    stringextras_test::referenceLower(Input, OS);
  }
  {
    raw_string_ostream OS(RustLower);
    printLowerCase(Input, OS);
  }
  {
    raw_string_ostream OS(CppPercent);
    stringextras_test::referencePercent(Input, OS);
  }
  {
    raw_string_ostream OS(RustPercent);
    printPercentEncoded(Input, OS);
  }
  if (CppEscaped != RustEscaped || CppHtml != RustHtml ||
      CppLower != RustLower || CppPercent != RustPercent) {
    std::fprintf(stderr, "print mismatch for %zu bytes\n", Input.size());
    return false;
  }
  return true;
}

bool checkTokenSplit(StringRef Input) {
  static const StringRef Delimiters[] = {StringRef(), StringRef(" "),
                                         StringRef(",;"), StringRef("\r\n"),
                                         StringRef("\0", 1)};
  for (StringRef Delims : Delimiters) {
    auto Cpp = stringextras_test::referenceGetToken(Input, Delims);
    auto Rust = getToken(Input, Delims);
    if (Cpp.first != Rust.first || Cpp.second != Rust.second) {
      std::fprintf(stderr, "getToken mismatch for %zu bytes\n", Input.size());
      return false;
    }

    SmallVector<StringRef, 16> CppTokens, RustTokens;
    stringextras_test::referenceSplit(Input, CppTokens, Delims);
    SplitString(Input, RustTokens, Delims);
    if (CppTokens.size() != RustTokens.size()) {
      std::fprintf(stderr, "split size mismatch for %zu bytes\n", Input.size());
      return false;
    }
    for (size_t I = 0; I != CppTokens.size(); ++I)
      if (CppTokens[I] != RustTokens[I]) {
        std::fprintf(stderr, "split token mismatch for %zu bytes\n",
                     Input.size());
        return false;
      }
  }
  return true;
}

void benchmark(const std::vector<std::string> &Corpus) {
  volatile size_t Sink = 0;
  constexpr int Rounds = 64;

  auto RunSnake = [&](auto Convert) {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R < Rounds; ++R)
      for (const std::string &Input : Corpus)
        Sink += Convert(StringRef(Input)).size();
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto RunCamel = [&](auto Convert) {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R < Rounds; ++R)
      for (const std::string &Input : Corpus)
        Sink += Convert(StringRef(Input), true).size();
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };

  auto CppSnake = std::min(RunSnake([](StringRef S) {
                    return stringextras_test::shippedSnake(S);
                  }),
                  RunSnake([](StringRef S) {
                    return stringextras_test::shippedSnake(S);
                  }));
  auto RustSnake = std::min(RunSnake([](StringRef S) {
                     return convertToSnakeFromCamelCase(S);
                   }),
                   RunSnake([](StringRef S) {
                     return convertToSnakeFromCamelCase(S);
                   }));
  auto CppCamel = std::min(RunCamel([](StringRef S, bool C) {
                    return stringextras_test::shippedCamel(S, C);
                  }),
                  RunCamel([](StringRef S, bool C) {
                    return stringextras_test::shippedCamel(S, C);
                  }));
  auto RustCamel = std::min(RunCamel([](StringRef S, bool C) {
                     return convertToCamelFromSnakeCase(S, C);
                   }),
                   RunCamel([](StringRef S, bool C) {
                     return convertToCamelFromSnakeCase(S, C);
                   }));

  double Count = static_cast<double>(Rounds) * Corpus.size();
  CppSnake /= Count;
  RustSnake /= Count;
  CppCamel /= Count;
  RustCamel /= Count;
  std::printf("benchmark snake: c++ %.2f ns rust %.2f ns speedup %.2fx\n",
              CppSnake, RustSnake, CppSnake / RustSnake);
  std::printf("benchmark camel: c++ %.2f ns rust %.2f ns speedup %.2fx\n",
              CppCamel, RustCamel, CppCamel / RustCamel);

  auto RunPrint = [&](auto Fn) {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R < Rounds; ++R)
      for (const std::string &Input : Corpus) {
        std::string Out;
        raw_string_ostream OS(Out);
        Fn(StringRef(Input), OS);
        Sink += OS.str().size();
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto RunPrintBoth = [&](auto Ref, auto Rust, const char *Name) {
    auto Cpp = std::min(RunPrint(Ref), RunPrint(Ref));
    auto RustNs = std::min(RunPrint(Rust), RunPrint(Rust));
    double N = static_cast<double>(Rounds) * Corpus.size();
    std::printf("benchmark %s: c++ %.2f ns rust %.2f ns speedup %.2fx\n",
                Name, Cpp / N, RustNs / N, Cpp / RustNs);
  };
  RunPrintBoth(stringextras_test::referenceEscaped, printEscapedString, "escaped");
  RunPrintBoth(stringextras_test::referenceHtml, printHTMLEscaped, "html");
  RunPrintBoth(stringextras_test::referenceLower, printLowerCase, "lower");
  RunPrintBoth(stringextras_test::referencePercent, printPercentEncoded,
               "percent");

  std::vector<std::string> PlainTokenCorpus;
  for (const std::string &Input : Corpus)
    if (Input.find_first_of(" ,;") == std::string::npos)
      PlainTokenCorpus.push_back(Input);

  std::vector<std::string> TokenCorpus;
  for (const std::string &Input : Corpus) {
    std::string Delimited;
    Delimited.reserve(Input.size() + Input.size() / 3 + 4);
    for (size_t I = 0; I != Input.size(); ++I) {
      if (I % 7 == 0)
        Delimited += " ,;";
      Delimited.push_back(Input[I]);
    }
    if (Delimited.empty())
      Delimited = " ,;";
    TokenCorpus.push_back(std::move(Delimited));
  }
  for (size_t Len : {64, 255, 256, 257, 4095, 4096, 4097, 8193}) {
    std::string Delimited;
    while (Delimited.size() < Len)
      Delimited += "alpha, beta;gamma ";
    Delimited.resize(Len);
    TokenCorpus.push_back(std::move(Delimited));
  }
  auto RunToken = [&](const std::vector<std::string> &Inputs, auto Fn) {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R < Rounds; ++R)
      for (const std::string &Input : Inputs) {
        auto Pair = Fn(StringRef(Input), StringRef(" ,;"));
        Sink += Pair.first.size() + Pair.second.size();
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto RunSplit = [&](const std::vector<std::string> &Inputs, auto Fn) {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R < Rounds; ++R)
      for (const std::string &Input : Inputs) {
        SmallVector<StringRef, 16> Tokens;
        Fn(StringRef(Input), Tokens, StringRef(" ,;"));
        Sink += Tokens.size();
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto ReportToken = [&](const char *Name,
                         const std::vector<std::string> &Inputs, auto Ref,
                         auto Rust) {
    auto Cpp = std::min(RunToken(Inputs, Ref), RunToken(Inputs, Ref));
    auto RustNs = std::min(RunToken(Inputs, Rust), RunToken(Inputs, Rust));
    double Count = static_cast<double>(Rounds) * Inputs.size();
    std::printf("benchmark %s: c++ %.2f ns rust %.2f ns speedup %.2fx\n", Name,
                Cpp / Count, RustNs / Count, Cpp / RustNs);
  };
  auto ReportSplit = [&](const char *Name,
                         const std::vector<std::string> &Inputs, auto Ref,
                         auto Rust) {
    auto Cpp = std::min(RunSplit(Inputs, Ref), RunSplit(Inputs, Ref));
    auto RustNs = std::min(RunSplit(Inputs, Rust), RunSplit(Inputs, Rust));
    double Count = static_cast<double>(Rounds) * Inputs.size();
    std::printf("benchmark %s: c++ %.2f ns rust %.2f ns speedup %.2fx\n", Name,
                Cpp / Count, RustNs / Count, Cpp / RustNs);
  };
  auto RefToken = [](StringRef S, StringRef D) {
    return stringextras_test::referenceGetToken(S, D);
  };
  auto RustToken = [](StringRef S, StringRef D) { return getToken(S, D); };
  auto RefSplit = [](StringRef S, auto &Out, StringRef D) {
    stringextras_test::referenceSplit(S, Out, D);
  };
  auto RustSplit = [](StringRef S, auto &Out, StringRef D) {
    SplitString(S, Out, D);
  };
  ReportToken("getToken plain", PlainTokenCorpus, RefToken, RustToken);
  ReportToken("getToken delimited", TokenCorpus, RefToken, RustToken);
  ReportSplit("split plain", PlainTokenCorpus, RefSplit, RustSplit);
  ReportSplit("split delimited", TokenCorpus, RefSplit, RustSplit);
}

} // namespace

int main() {
  std::vector<std::string> Corpus = {"",
                                     "A",
                                     "aB",
                                     "HTTPServer",
                                     "ABCDef",
                                     "foo123Bar",
                                     "already_snake",
                                     "XMLHTTPRequest",
                                     "a__b",
                                     "a_",
                                     "_foo",
                                     "foo_bar_baz",
                                     "OPName",
                                     "ABCDefGhijKLMnop"};

  for (size_t Len : {64, 65, 127, 128, 129, 257, 1024, 4095, 4096, 4097, 8193}) {
    std::string Camel;
    Camel.reserve(Len);
    for (size_t I = 0; I != Len; ++I)
      Camel.push_back((I % 5 == 0) ? '_' : ('a' + I % 26));
    Corpus.push_back(std::move(Camel));
    Corpus.push_back(std::string(Len, 'A'));
  }

  size_t Checks = 0;
  for (unsigned Byte = 0; Byte != 256; ++Byte) {
    std::string Input(1, static_cast<char>(Byte));
    if (!checkSnake(Input) || !checkCamel(Input, false) ||
        !checkCamel(Input, true) || !checkPrint(Input) ||
        !checkTokenSplit(Input))
      return 1;
    Checks += 5;
  }

  uint64_t State = 0x9e3779b97f4a7c15ULL;
  for (unsigned I = 0; I < 100000; ++I) {
    State = State * 6364136223846793005ULL + 1442695040888963407ULL;
    unsigned Len = static_cast<unsigned>(State >> 60);
    std::string Input;
    Input.reserve(Len);
    for (unsigned J = 0; J < Len; ++J) {
      State = State * 6364136223846793005ULL + 1442695040888963407ULL;
      static const char Alphabet[] =
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
      Input.push_back(Alphabet[(State >> 56) % (sizeof(Alphabet) - 1)]);
    }
    Corpus.push_back(std::move(Input));
  }

  for (unsigned Byte = 0; Byte != 256; ++Byte) {
    std::string Input(32, static_cast<char>(Byte));
    if (!checkPrint(Input))
      return 1;
    Checks += 1;
  }
  for (unsigned I = 0; I < 20000; ++I) {
    State = State * 6364136223846793005ULL + 1442695040888963407ULL;
    unsigned Len = static_cast<unsigned>(State >> 58);
    std::string Input;
    Input.reserve(Len);
    for (unsigned J = 0; J < Len; ++J) {
      State = State * 6364136223846793005ULL + 1442695040888963407ULL;
      Input.push_back(static_cast<char>(State >> 56));
    }
    if (!checkPrint(Input))
      return 1;
    Corpus.push_back(std::move(Input));
    Checks += 1;
  }

  // These inputs expand in the print helpers (up to 6x for HTML), so they
  // cross the 4 KiB wrapper chunk boundary with non-unit output bytes.
  static const char Expanding[] = {
      '\\', '"', '\n', '\t', '<', '>', '&', '\'', '%', ' ', 0x01, 0x7f,
      static_cast<char>(0x80), static_cast<char>(0xff)};
  for (size_t Len : {4095, 4096, 4097, 8193}) {
    std::string Expanded;
    Expanded.reserve(Len);
    for (size_t I = 0; I != Len; ++I)
      Expanded.push_back(Expanding[I % sizeof(Expanding)]);
    Corpus.push_back(std::move(Expanded));
  }

  for (const std::string &Input : Corpus) {
    if (!checkSnake(Input) || !checkCamel(Input, false) ||
        !checkCamel(Input, true) || !checkPrint(Input) ||
        !checkTokenSplit(Input))
      return 1;
    Checks += 5;
  }

  std::printf("corpus: %zu inputs, 0 mismatches\n", Checks);
  benchmark(Corpus);
  std::printf("OK: Rust StringExtras matches C++\n");
}
