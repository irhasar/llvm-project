//===-- differential.cpp - line_iterator Rust vs C++ ----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/LineIterator.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace llvm;

namespace {

bool isAtLineEnd(const char *P) {
  if (*P == '\n')
    return true;
  if (*P == '\r' && *(P + 1) == '\n')
    return true;
  return false;
}

bool skipIfAtLineEnd(const char *&P) {
  if (*P == '\n') {
    ++P;
    return true;
  }
  if (*P == '\r' && *(P + 1) == '\n') {
    P += 2;
    return true;
  }
  return false;
}

bool referenceAdvance(const char *&Pos, bool SkipBlanks, char CommentMarker,
                      unsigned &LineNumber, StringRef &Line) {
  if (skipIfAtLineEnd(Pos))
    ++LineNumber;
  if (!SkipBlanks && isAtLineEnd(Pos)) {
  } else if (CommentMarker == '\0') {
    while (skipIfAtLineEnd(Pos))
      ++LineNumber;
  } else {
    for (;;) {
      if (isAtLineEnd(Pos) && !SkipBlanks)
        break;
      if (*Pos == CommentMarker)
        do {
          ++Pos;
        } while (*Pos != '\0' && !isAtLineEnd(Pos));
      if (!skipIfAtLineEnd(Pos))
        break;
      ++LineNumber;
    }
  }

  if (*Pos == '\0')
    return false;

  size_t Length = 0;
  while (Pos[Length] != '\0' && !isAtLineEnd(&Pos[Length]))
    ++Length;
  Line = StringRef(Pos, Length);
  Pos += Length;
  return true;
}

std::vector<std::string> referenceLines(const std::string &Data, bool SkipBlanks,
                                        char CommentMarker) {
  std::vector<std::string> Out;
  if (Data.empty())
    return Out;
  const char *Pos = Data.data();
  unsigned LineNumber = 1;
  StringRef Line;
  if (SkipBlanks || !isAtLineEnd(Pos)) {
    if (!referenceAdvance(Pos, SkipBlanks, CommentMarker, LineNumber, Line))
      return Out;
  }
  Out.emplace_back(Line);
  while (referenceAdvance(Pos, SkipBlanks, CommentMarker, LineNumber, Line))
    Out.emplace_back(Line);
  return Out;
}

std::vector<std::string> rustLines(const std::string &Data, bool SkipBlanks,
                                   char CommentMarker) {
  std::vector<std::string> Out;
  if (Data.empty())
    return Out;
  std::string Buffer = Data;
  Buffer.push_back('\0');
  MemoryBufferRef Ref(StringRef(Buffer.data(), Buffer.size() - 1), "test");
  for (line_iterator It(Ref, SkipBlanks, CommentMarker); !It.is_at_eof(); ++It)
    Out.emplace_back(*It);
  return Out;
}

bool check(const std::string &Data, bool SkipBlanks, char CommentMarker) {
  auto Cpp = referenceLines(Data, SkipBlanks, CommentMarker);
  auto Rust = rustLines(Data, SkipBlanks, CommentMarker);
  if (Cpp != Rust) {
    std::fprintf(stderr, "line mismatch for %zu bytes skip=%d comment=%d\n",
                 Data.size(), SkipBlanks ? 1 : 0, CommentMarker);
    return false;
  }
  return true;
}

std::string makeText(size_t Lines, size_t Width, bool CRLF) {
  std::string Out;
  Out.reserve(Lines * (Width + 2));
  for (size_t I = 0; I != Lines; ++I) {
    Out.append(Width, 'a' + static_cast<char>(I % 26));
    if (CRLF)
      Out.push_back('\r');
    Out.push_back('\n');
  }
  return Out;
}

void benchmark(const std::string &Data) {
  volatile size_t Sink = 0;
  constexpr int Rounds = 32;

  auto RunReference = [&]() {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != Rounds; ++R) {
      auto Lines = referenceLines(Data, true, '\0');
      for (const std::string &Line : Lines)
        Sink += Line.size();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  auto RunRust = [&]() {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != Rounds; ++R) {
      auto Lines = rustLines(Data, true, '\0');
      for (const std::string &Line : Lines)
        Sink += Line.size();
    }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };

  double Cpp = std::min(RunReference(), RunReference());
  double Rust = std::min(RunRust(), RunRust());
  std::printf("benchmark lines: c++ %.2f ns rust %.2f ns speedup %.2fx\n", Cpp,
              Rust, Cpp / Rust);
}

} // namespace

int main() {
  const std::string Cases[] = {
      "",          "\n",          "\r\n",        "a",        "a\n",
      "a\r\nb",    "a\n\nb\n",    "#x\ny\n",     "  #x\n y\n", "a\rb\n",
      "a\r\r\nb",  "\n\n\n",      "last",        "last\n",    "\r",
      "\r\n\r\n",  "#\n#\nz\n",   " a\n\tb\n",   "a\n#b\nc\n"};

  size_t Checks = 0;
  for (const std::string &Data : Cases)
    for (bool SkipBlanks : {false, true})
      for (char Comment : {'\0', '#'}) {
        if (!check(Data, SkipBlanks, Comment))
          return 1;
        ++Checks;
      }

  uint64_t State = 0x9e3779b97f4a7c15ULL;
  for (unsigned I = 0; I != 20000; ++I) {
    State = State * 6364136223846793005ULL + 1442695040888963407ULL;
    unsigned Len = static_cast<unsigned>(State >> 59);
    std::string Data;
    Data.reserve(Len);
    for (unsigned J = 0; J != Len; ++J) {
      State = State * 6364136223846793005ULL + 1442695040888963407ULL;
      static const char Alphabet[] = "abc #\n\r\t0123";
      Data.push_back(Alphabet[(State >> 56) % (sizeof(Alphabet) - 1)]);
    }
    for (bool SkipBlanks : {false, true})
      for (char Comment : {'\0', '#'}) {
        if (!check(Data, SkipBlanks, Comment))
          return 1;
        ++Checks;
      }
  }

  std::printf("corpus: %zu cases, 0 mismatches\n", Checks);
  benchmark(makeText(20000, 80, false));
  benchmark(makeText(4000, 4096, true));
  std::printf("OK: Rust line_iterator matches C++\n");
}
