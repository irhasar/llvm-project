//===-- differential.cpp - StringRef case conversion Rust vs C++ -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstdio>
#include <cstring>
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

[[gnu::noinline]] size_t ref_find(StringRef Hay, StringRef Needle, size_t From) {
  if (From > Hay.size())
    return StringRef::npos;
  if (Needle.empty())
    return From;
  if (Hay.size() - From < Needle.size())
    return StringRef::npos;
  const char *Start = Hay.data() + From;
  size_t Size = Hay.size() - From;
  const char *N = Needle.data();
  size_t NLen = Needle.size();
  if (NLen == 1) {
    const char *Ptr = (const char *)::memchr(Start, N[0], Size);
    return Ptr == nullptr ? StringRef::npos : Ptr - Hay.data();
  }
  const char *Stop = Start + (Size - NLen + 1);
  if (NLen == 2) {
    do {
      if (std::memcmp(Start, N, 2) == 0)
        return Start - Hay.data();
      ++Start;
    } while (Start < Stop);
    return StringRef::npos;
  }
  if (Size < 16 || NLen > 255) {
    do {
      if (std::memcmp(Start, N, NLen) == 0)
        return Start - Hay.data();
      ++Start;
    } while (Start < Stop);
    return StringRef::npos;
  }
  uint8_t BadCharSkip[256];
  std::memset(BadCharSkip, NLen, 256);
  for (unsigned I = 0; I != NLen - 1; ++I)
    BadCharSkip[(uint8_t)N[I]] = NLen - 1 - I;
  do {
    uint8_t Last = Start[NLen - 1];
    if (Last == (uint8_t)N[NLen - 1] &&
        std::memcmp(Start, N, NLen - 1) == 0)
      return Start - Hay.data();
    Start += BadCharSkip[Last];
  } while (Start < Stop);
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_find_insensitive_char(StringRef Hay, char C,
                                                   size_t From) {
  char L = toLower(C);
  for (size_t I = std::min(From, Hay.size()); I != Hay.size(); ++I)
    if (toLower(Hay[I]) == L)
      return I;
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_find_insensitive(StringRef Hay, StringRef Needle,
                                              size_t From) {
  StringRef This = Hay.substr(From);
  while (This.size() >= Needle.size()) {
    if (This.starts_with_insensitive(Needle))
      return From;
    This = This.drop_front();
    ++From;
  }
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_rfind_insensitive_char(StringRef Hay, char C,
                                                    size_t From) {
  From = std::min(From, Hay.size());
  size_t I = From;
  while (I != 0) {
    --I;
    if (toLower(Hay[I]) == toLower(C))
      return I;
  }
  return StringRef::npos;
}

[[gnu::noinline]] size_t ref_rfind_insensitive(StringRef Hay,
                                               StringRef Needle) {
  size_t N = Needle.size();
  if (N > Hay.size())
    return StringRef::npos;
  for (size_t I = Hay.size() - N + 1, E = 0; I != E;) {
    --I;
    if (Hay.substr(I, N).equals_insensitive(Needle))
      return I;
  }
  return StringRef::npos;
}

[[gnu::noinline]] int ref_compare_insensitive(StringRef A, StringRef B) {
  size_t N = std::min(A.size(), B.size());
  for (size_t I = 0; I != N; ++I) {
    unsigned char L = toLower(A[I]);
    unsigned char R = toLower(B[I]);
    if (L != R)
      return L < R ? -1 : 1;
  }
  if (A.size() == B.size())
    return 0;
  return A.size() < B.size() ? -1 : 1;
}

[[gnu::noinline]] bool ref_starts_with_insensitive(StringRef Hay,
                                                   StringRef Prefix) {
  return Hay.size() >= Prefix.size() &&
         ref_compare_insensitive(Hay.take_front(Prefix.size()), Prefix) == 0;
}

[[gnu::noinline]] bool ref_ends_with_insensitive(StringRef Hay,
                                                 StringRef Suffix) {
  return Hay.size() >= Suffix.size() &&
         ref_compare_insensitive(Hay.take_back(Suffix.size()), Suffix) == 0;
}

[[gnu::noinline]] size_t ref_rfind(StringRef Hay, StringRef Needle) {
  return std::string_view(Hay.data(), Hay.size())
      .rfind(std::string_view(Needle.data(), Needle.size()));
}

[[gnu::noinline]] int ref_compare_numeric(StringRef A, StringRef B) {
  for (size_t I = 0, E = std::min(A.size(), B.size()); I != E; ++I) {
    if (isDigit(A[I]) && isDigit(B[I])) {
      size_t J;
      for (J = I + 1; J != E + 1; ++J) {
        bool LD = J < A.size() && isDigit(A[J]);
        bool RD = J < B.size() && isDigit(B[J]);
        if (LD != RD)
          return RD ? -1 : 1;
        if (!RD)
          break;
      }
      if (int Res = std::memcmp(A.data() + I, B.data() + I, J - I))
        return Res < 0 ? -1 : 1;
      I = J - 1;
      continue;
    }
    if (A[I] != B[I])
      return (unsigned char)A[I] < (unsigned char)B[I] ? -1 : 1;
  }
  if (A.size() == B.size())
    return 0;
  return A.size() < B.size() ? -1 : 1;
}

[[gnu::noinline]] size_t ref_count(StringRef Hay, StringRef Needle) {
  size_t Count = 0;
  size_t Pos = 0;
  size_t N = Needle.size();
  if (!N)
    return 0;
  while ((Pos = ref_find(Hay, Needle, Pos)) != StringRef::npos) {
    ++Count;
    Pos += N;
  }
  return Count;
}

[[gnu::noinline]] unsigned ref_autosense(StringRef &Str) {
  if (Str.empty())
    return 10;
  if (Str.consume_front_insensitive("0x"))
    return 16;
  if (Str.consume_front_insensitive("0b"))
    return 2;
  if (Str.consume_front("0o"))
    return 8;
  if (Str[0] == '0' && Str.size() > 1 && isDigit(Str[1])) {
    Str = Str.substr(1);
    return 8;
  }
  return 10;
}

[[gnu::noinline]] bool ref_consume_unsigned(StringRef &Str, unsigned Radix,
                                           unsigned long long &Result) {
  if (Radix == 0)
    Radix = ref_autosense(Str);
  if (Str.empty())
    return true;
  StringRef Str2 = Str;
  Result = 0;
  while (!Str2.empty()) {
    unsigned CharVal;
    if (Str2[0] >= '0' && Str2[0] <= '9')
      CharVal = Str2[0] - '0';
    else if (Str2[0] >= 'a' && Str2[0] <= 'z')
      CharVal = Str2[0] - 'a' + 10;
    else if (Str2[0] >= 'A' && Str2[0] <= 'Z')
      CharVal = Str2[0] - 'A' + 10;
    else
      break;
    if (CharVal >= Radix)
      break;
    unsigned long long Prev = Result;
    Result = Result * Radix + CharVal;
    if (Result / Radix < Prev)
      return true;
    Str2 = Str2.substr(1);
  }
  if (Str.size() == Str2.size())
    return true;
  Str = Str2;
  return false;
}

[[gnu::noinline]] bool ref_consume_signed(StringRef &Str, unsigned Radix,
                                         long long &Result) {
  unsigned long long ULLVal;
  if (!Str.starts_with("-")) {
    if (ref_consume_unsigned(Str, Radix, ULLVal) ||
        (long long)ULLVal < 0)
      return true;
    Result = ULLVal;
    return false;
  }
  StringRef Str2 = Str.drop_front(1);
  if (ref_consume_unsigned(Str2, Radix, ULLVal) ||
      (long long)-ULLVal > 0)
    return true;
  Str = Str2;
  Result = -ULLVal;
  return false;
}

[[gnu::noinline]] bool ref_get_unsigned(StringRef Str, unsigned Radix,
                                        unsigned long long &Result) {
  return ref_consume_unsigned(Str, Radix, Result) || !Str.empty();
}

[[gnu::noinline]] bool ref_get_signed(StringRef Str, unsigned Radix,
                                      long long &Result) {
  return ref_consume_signed(Str, Radix, Result) || !Str.empty();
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

[[gnu::noinline]] unsigned ref_edit_distance(StringRef A, StringRef B,
                                             bool AllowReplacements,
                                             bool Insensitive,
                                             unsigned MaxEditDistance) {
  size_t M = A.size();
  size_t N = B.size();
  if (MaxEditDistance) {
    size_t Diff = M > N ? M - N : N - M;
    if (Diff > MaxEditDistance)
      return MaxEditDistance + 1;
  }
  SmallVector<unsigned, 64> Row(N + 1);
  for (size_t I = 1; I <= N; ++I)
    Row[I] = I;
  for (size_t Y = 1; Y <= M; ++Y) {
    Row[0] = Y;
    unsigned BestThisRow = Y;
    unsigned Previous = Y - 1;
    char Cur = A[Y - 1];
    if (Insensitive)
      Cur = toLower(Cur);
    for (size_t X = 1; X <= N; ++X) {
      unsigned Old = Row[X];
      char Other = B[X - 1];
      if (Insensitive)
        Other = toLower(Other);
      if (AllowReplacements) {
        Row[X] = std::min(Previous + (Cur == Other ? 0u : 1u),
                          std::min(Row[X - 1], Row[X]) + 1);
      } else if (Cur == Other) {
        Row[X] = Previous;
      } else {
        Row[X] = std::min(Row[X - 1], Row[X]) + 1;
      }
      Previous = Old;
      BestThisRow = std::min(BestThisRow, Row[X]);
    }
    if (MaxEditDistance && BestThisRow > MaxEditDistance)
      return MaxEditDistance + 1;
  }
  return Row[N];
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

void testFind(Counts &C) {
  std::mt19937_64 Rng(0xf00d1234);
  for (unsigned Case = 0; Case != 3000; ++Case) {
    size_t HayLen = Case < 64 ? Case : Rng() % 8192;
    std::string Hay(HayLen, 'a');
    for (char &Byte : Hay)
      Byte = static_cast<char>(Rng() & 0xff);
    for (size_t NeedleLen : {size_t(0), size_t(1), size_t(2), size_t(3),
                             size_t(4), size_t(7), size_t(8), size_t(15),
                             size_t(16), size_t(31), size_t(32), size_t(63),
                             size_t(64), size_t(127), size_t(255),
                             size_t(256), size_t(1024)}) {
      std::string Needle;
      if (NeedleLen <= HayLen) {
        size_t Start = Rng() % (HayLen - NeedleLen + 1);
        Needle = Hay.substr(Start, NeedleLen);
        if ((Case & 3) == 0 && !Needle.empty())
          Needle.back() ^= 1;
      } else {
        Needle.assign(NeedleLen, 'z');
      }
      for (size_t From : {size_t(0), size_t(1), HayLen / 2, HayLen,
                          HayLen + 1}) {
        ++C.Checks;
        size_t Got = StringRef(Hay).find(Needle, From);
        size_t Want = ref_find(Hay, Needle, From);
        if (Got != Want) {
          ++C.Failures;
          if (C.Failures <= 10)
            std::printf("FAIL find hay=%zu needle=%zu from=%zu got=%zu "
                        "want=%zu\n",
                        HayLen, NeedleLen, From, Got, Want);
        }
      }
    }
  }
}

void testInsensitiveFind(Counts &C) {
  std::mt19937_64 Rng(0x1a2b3c4d);
  for (unsigned Case = 0; Case != 3000; ++Case) {
    size_t HayLen = Case < 64 ? Case : Rng() % 8192;
    std::string Hay(HayLen, 'a');
    for (char &Byte : Hay)
      Byte = static_cast<char>(Rng() & 0xff);
    for (char Ch : {'a', 'A', 'z', 'Z', '0', '\0',
                    static_cast<char>(0xff)}) {
      for (size_t From : {size_t(0), size_t(1), HayLen / 2, HayLen,
                          HayLen + 1, StringRef::npos}) {
        ++C.Checks;
        size_t Got = StringRef(Hay).find_insensitive(Ch, From);
        size_t Want = ref_find_insensitive_char(Hay, Ch, From);
        if (Got != Want) {
          ++C.Failures;
          if (C.Failures <= 10)
            std::printf("FAIL find_insensitive char from=%zu got=%zu want=%zu\n",
                        From, Got, Want);
        }
        ++C.Checks;
        Got = StringRef(Hay).rfind_insensitive(Ch, From);
        Want = ref_rfind_insensitive_char(Hay, Ch, From);
        if (Got != Want) {
          ++C.Failures;
          if (C.Failures <= 10)
            std::printf("FAIL rfind_insensitive char from=%zu got=%zu want=%zu\n",
                        From, Got, Want);
        }
      }
    }
    for (size_t NeedleLen : {size_t(0), size_t(1), size_t(2), size_t(3),
                             size_t(16), size_t(64), size_t(255),
                             size_t(1024)}) {
      std::string Needle;
      if (NeedleLen <= HayLen) {
        size_t Start = Rng() % (HayLen - NeedleLen + 1);
        Needle = Hay.substr(Start, NeedleLen);
        for (char &Byte : Needle)
          if ((Case & 1) != 0)
            Byte = static_cast<char>(toUpper(Byte));
      } else {
        Needle.assign(NeedleLen, 'Z');
      }
      for (size_t From : {size_t(0), size_t(1), HayLen / 2, HayLen,
                          HayLen + 1}) {
        ++C.Checks;
        size_t Got = StringRef(Hay).find_insensitive(Needle, From);
        size_t Want = ref_find_insensitive(Hay, Needle, From);
        if (Got != Want) {
          ++C.Failures;
          if (C.Failures <= 10)
            std::printf("FAIL find_insensitive hay=%zu needle=%zu from=%zu "
                        "got=%zu want=%zu\n",
                        HayLen, NeedleLen, From, Got, Want);
        }
      }
      ++C.Checks;
      size_t Got = StringRef(Hay).rfind_insensitive(Needle);
      size_t Want = ref_rfind_insensitive(Hay, Needle);
      if (Got != Want) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL rfind_insensitive hay=%zu needle=%zu got=%zu "
                      "want=%zu\n",
                      HayLen, NeedleLen, Got, Want);
      }
    }
  }
}

void testInsensitiveCompare(Counts &C) {
  std::mt19937_64 Rng(0xabcdef01);
  for (unsigned Case = 0; Case != 4000; ++Case) {
    size_t ALen = Case < 64 ? Case : Rng() % 8192;
    size_t BLen = Case < 64 ? Case : Rng() % 8192;
    std::string A(ALen, 'a');
    std::string B(BLen, 'a');
    for (char &Byte : A)
      Byte = static_cast<char>(Rng() & 0xff);
    for (char &Byte : B)
      Byte = static_cast<char>(Rng() & 0xff);
    if ((Case & 1) != 0)
      for (char &Byte : B)
        Byte = static_cast<char>(toUpper(Byte));

    ++C.Checks;
    int Got = StringRef(A).compare_insensitive(B);
    int Want = ref_compare_insensitive(A, B);
    if (Got != Want) {
      ++C.Failures;
      if (C.Failures <= 10)
        std::printf("FAIL compare_insensitive A=%zu B=%zu got=%d want=%d\n",
                    ALen, BLen, Got, Want);
    }

    StringRef Prefix = StringRef(B).take_front(std::min(BLen, ALen));
    StringRef Suffix = StringRef(B).take_back(std::min(BLen, ALen));
    ++C.Checks;
    if (StringRef(A).starts_with_insensitive(Prefix) !=
        ref_starts_with_insensitive(A, Prefix)) {
      ++C.Failures;
      if (C.Failures <= 10)
        std::printf("FAIL starts_with_insensitive A=%zu P=%zu\n", ALen,
                    Prefix.size());
    }
    ++C.Checks;
    if (StringRef(A).ends_with_insensitive(Suffix) !=
        ref_ends_with_insensitive(A, Suffix)) {
      ++C.Failures;
      if (C.Failures <= 10)
        std::printf("FAIL ends_with_insensitive A=%zu S=%zu\n", ALen,
                    Suffix.size());
    }

    if (!A.empty() && !B.empty()) {
      std::string Mut = B;
      Mut.back() ^= 1;
      ++C.Checks;
      if (StringRef(A).starts_with_insensitive(Mut) !=
          ref_starts_with_insensitive(A, Mut)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL starts mutation A=%zu M=%zu\n", ALen, Mut.size());
      }
      ++C.Checks;
      if (StringRef(A).ends_with_insensitive(Mut) !=
          ref_ends_with_insensitive(A, Mut)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL ends mutation A=%zu M=%zu\n", ALen, Mut.size());
      }
    }
  }
}

void testRfindString(Counts &C) {
  std::mt19937_64 Rng(0x2468ace0);
  for (unsigned Case = 0; Case != 3000; ++Case) {
    size_t HayLen = Case < 64 ? Case : Rng() % 8192;
    size_t NeedleLen = Case < 64 ? Case : Rng() % 300;
    std::string Hay(HayLen, 'a');
    std::string Needle(NeedleLen, 'a');
    for (char &Byte : Hay)
      Byte = static_cast<char>(Rng() & 0xff);
    for (char &Byte : Needle)
      Byte = static_cast<char>(Rng() & 0xff);
    if (!Needle.empty() && !Hay.empty() && (Case & 1) != 0) {
      size_t Start = Rng() % (Hay.size() - std::min(Hay.size(), Needle.size()) + 1);
      size_t Count = std::min(Needle.size(), Hay.size() - Start);
      std::memcpy(Hay.data() + Start, Needle.data(), Count);
    }
    ++C.Checks;
    size_t Got = StringRef(Hay).rfind(Needle);
    size_t Want = ref_rfind(Hay, Needle);
    if (Got != Want) {
      ++C.Failures;
      if (C.Failures <= 10)
        std::printf("FAIL rfind hay=%zu needle=%zu got=%zu want=%zu\n",
                    HayLen, NeedleLen, Got, Want);
    }
  }
}

void testCompareNumeric(Counts &C) {
  std::mt19937_64 Rng(0x0f1e2d3c);
  for (unsigned Case = 0; Case != 4000; ++Case) {
    size_t ALen = Case < 64 ? Case : Rng() % 8192;
    size_t BLen = Case < 64 ? Case : Rng() % 8192;
    std::string A(ALen, '0');
    std::string B(BLen, '0');
    for (char &Byte : A) {
      unsigned V = Rng() % 16;
      Byte = V < 10 ? static_cast<char>('0' + V) : "abcXYZ-_ "[V - 10];
    }
    for (char &Byte : B) {
      unsigned V = Rng() % 16;
      Byte = V < 10 ? static_cast<char>('0' + V) : "abcXYZ-_ "[V - 10];
    }
    if ((Case & 1) != 0 && !A.empty()) {
      size_t Run = 1 + Rng() % A.size();
      size_t Start = Rng() % (A.size() - Run + 1);
      for (size_t I = 0; I != Run; ++I)
        A[Start + I] = static_cast<char>('0' + Rng() % 10);
      if (B.size() >= Start + Run)
        B.replace(Start, Run, A, Start, Run);
    }
    ++C.Checks;
    int Got = StringRef(A).compare_numeric(B);
    int Want = ref_compare_numeric(A, B);
    if (Got != Want) {
      ++C.Failures;
      if (C.Failures <= 10)
        std::printf("FAIL compare_numeric A=%zu B=%zu got=%d want=%d\n", ALen,
                    BLen, Got, Want);
    }
  }
}

void testCount(Counts &C) {
  std::mt19937_64 Rng(0x13579bdf);
  for (unsigned Case = 0; Case != 3000; ++Case) {
    size_t HayLen = Case < 64 ? Case : Rng() % 8192;
    std::string Hay(HayLen, 'a');
    for (char &Byte : Hay)
      Byte = static_cast<char>(Rng() & 0xff);
    for (size_t NeedleLen : {size_t(0), size_t(1), size_t(2), size_t(3),
                             size_t(16), size_t(64), size_t(255)}) {
      std::string Needle;
      if (NeedleLen <= HayLen) {
        size_t Start = Rng() % (HayLen - NeedleLen + 1);
        Needle = Hay.substr(Start, NeedleLen);
      } else {
        Needle.assign(NeedleLen, 'z');
      }
      ++C.Checks;
      size_t Got = StringRef(Hay).count(Needle);
      size_t Want = ref_count(Hay, Needle);
      if (Got != Want) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL count hay=%zu needle=%zu got=%zu want=%zu\n",
                      HayLen, NeedleLen, Got, Want);
      }
    }
  }
}

void testParseInteger(Counts &C) {
  std::mt19937_64 Rng(0x0badf00d);
  const unsigned Radixes[] = {0, 2, 8, 10, 16, 36};
  for (unsigned Case = 0; Case != 4000; ++Case) {
    size_t Len = Case < 32 ? Case : Rng() % 256;
    std::string Input(Len, '0');
    for (char &Byte : Input) {
      unsigned V = Rng() % 20;
      Byte = V < 10 ? static_cast<char>('0' + V)
                    : "abcXYZ+-_ "[V - 10];
    }
    if ((Case & 3) == 0 && Len > 0)
      Input[0] = '-';
    if ((Case & 7) == 0)
      Input.insert(0, "0x");
    if ((Case & 15) == 0)
      Input.insert(0, "0b");
    for (unsigned Radix : Radixes) {
      StringRef RefA(Input), GotA(Input);
      unsigned long long RefU = 0, GotU = 0;
      bool RefFail = ref_consume_unsigned(RefA, Radix, RefU);
      bool GotFail = consumeUnsignedInteger(GotA, Radix, GotU);
      ++C.Checks;
      if (RefFail != GotFail || RefA != GotA || (!RefFail && RefU != GotU)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL consume_unsigned radix=%u len=%zu\n", Radix, Len);
      }

      StringRef RefS(Input), GotS(Input);
      long long RefI = 0, GotI = 0;
      bool RefSFail = ref_consume_signed(RefS, Radix, RefI);
      bool GotSFail = consumeSignedInteger(GotS, Radix, GotI);
      ++C.Checks;
      if (RefSFail != GotSFail || RefS != GotS || (!RefSFail && RefI != GotI)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL consume_signed radix=%u len=%zu\n", Radix, Len);
      }

      unsigned long long RefGU = 0, GotGU = 0;
      bool RefGFail = ref_get_unsigned(Input, Radix, RefGU);
      bool GotGFail = getAsUnsignedInteger(Input, Radix, GotGU);
      ++C.Checks;
      if (RefGFail != GotGFail || (!RefGFail && RefGU != GotGU)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL get_unsigned radix=%u len=%zu\n", Radix, Len);
      }

      long long RefGI = 0, GotGI = 0;
      bool RefGIFail = ref_get_signed(Input, Radix, RefGI);
      bool GotGIFail = getAsSignedInteger(Input, Radix, GotGI);
      ++C.Checks;
      if (RefGIFail != GotGIFail || (!RefGIFail && RefGI != GotGI)) {
        ++C.Failures;
        if (C.Failures <= 10)
          std::printf("FAIL get_signed radix=%u len=%zu\n", Radix, Len);
      }
    }
    StringRef RefR(Input), GotR(Input);
    unsigned RefRadix = ref_autosense(RefR);
    unsigned GotRadix = getAutoSenseRadix(GotR);
    ++C.Checks;
    if (RefRadix != GotRadix || RefR != GotR) {
      ++C.Failures;
      if (C.Failures <= 10)
        std::printf("FAIL autosense len=%zu\n", Len);
    }
  }
}

void testEditDistance(Counts &C) {
  std::mt19937_64 Rng(0x5eed1234);
  for (unsigned Case = 0; Case != 5000; ++Case) {
    std::string A(Rng() % 81, 'a');
    std::string B(Rng() % 81, 'a');
    for (char &Byte : A)
      Byte = "abcXYZ019 "[(Rng() % 10)];
    for (char &Byte : B)
      Byte = "abcXYZ019 "[(Rng() % 10)];
    for (bool Allow : {false, true}) {
      for (bool Insensitive : {false, true}) {
        for (unsigned Max : {0u, 1u, 2u, 4u, 8u, 16u, 32u}) {
          unsigned Got =
              Insensitive
                  ? StringRef(A).edit_distance_insensitive(B, Allow, Max)
                  : StringRef(A).edit_distance(B, Allow, Max);
          unsigned Want =
              ref_edit_distance(A, B, Allow, Insensitive, Max);
          ++C.Checks;
          if (Got != Want) {
            ++C.Failures;
            if (C.Failures <= 10)
              std::printf("FAIL edit_distance A=%zu B=%zu allow=%d ins=%d "
                          "max=%u got=%u want=%u\n",
                          A.size(), B.size(), Allow, Insensitive, Max, Got,
                          Want);
          }
        }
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

void benchmark(BenchBackend Backend, bool EditOnly, bool FindOnly, bool InsensitiveOnly, bool CompareOnly, bool RfindOnly, bool NumericOnly, bool CountOnly, bool ParseOnly) {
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
  std::vector<std::pair<std::string, std::string>> Edit8;
  std::vector<std::pair<std::string, std::string>> Edit16;
  std::vector<std::pair<std::string, std::string>> Edit32;
  std::vector<std::pair<std::string, std::string>> Edit64;
  for (size_t Len : {size_t(8), size_t(16), size_t(32), size_t(64)}) {
    auto &Set = Len == 8 ? Edit8 : Len == 16 ? Edit16 : Len == 32 ? Edit32 : Edit64;
    for (unsigned Variant = 0; Variant != 64; ++Variant) {
      std::string A(Len, 'a');
      std::string B(Len, 'a');
      for (size_t I = 0; I != Len; ++I) {
        A[I] = "abcXYZ019 "[(I + Variant) % 10];
        B[I] = "abcXYZ019 "[(I + Variant + (I % 7 == 0)) % 10];
      }
      Set.emplace_back(std::move(A), std::move(B));
    }
  }
  std::vector<std::string> FindMiss4K;
  std::vector<std::string> FindMiss64K;
  std::vector<std::string> FindHit64K;
  std::vector<std::string> FindHitNeedle64K;
  {
    FindMiss4K.emplace_back(4096, 'a');
    FindMiss64K.emplace_back(65536, 'a');
    std::string Hit(65536, 'a');
    Hit[65534] = 'z';
    Hit[65535] = 'q';
    FindHit64K.push_back(std::move(Hit));
    std::string LongNeedle(64, 'a');
    LongNeedle[0] = 'z';
    std::string LongHit(65536, 'a');
    std::memcpy(LongHit.data() + 65536 - 64, LongNeedle.data(), 64);
    FindHitNeedle64K.push_back(std::move(LongHit));
  }

  std::vector<std::string> InsCharMiss64K;
  std::vector<std::string> InsCharHit64K;
  std::vector<std::string> RInsCharHit64K;
  std::vector<std::string> Ins2Miss64K;
  std::vector<std::string> Ins2Hit64K;
  std::vector<std::string> Ins16Miss64K;
  std::vector<std::string> Ins16Hit64K;
  std::vector<std::string> RIns2Miss64K;
  std::vector<std::string> RIns2Hit64K;
  std::vector<std::string> RIns16Miss64K;
  std::vector<std::string> RIns16Hit64K;
  {
    InsCharMiss64K.emplace_back(65536, 'a');
    Ins2Miss64K.emplace_back(65536, 'a');
    Ins16Miss64K.emplace_back(65536, 'a');
    RIns2Miss64K.emplace_back(65536, 'a');
    RIns16Miss64K.emplace_back(65536, 'a');

    std::string Hit(65536, 'a');
    Hit[65535] = 'Z';
    InsCharHit64K.push_back(Hit);

    std::string First(65536, 'a');
    First[0] = 'Z';
    RInsCharHit64K.push_back(First);

    std::string Hit2(65536, 'a');
    Hit2[65534] = 'Z';
    Hit2[65535] = 'q';
    Ins2Hit64K.push_back(Hit2);

    std::string RFirst2(65536, 'a');
    RFirst2[0] = 'Z';
    RFirst2[1] = 'q';
    RIns2Hit64K.push_back(RFirst2);

    std::string Hit16(65536, 'a');
    std::memcpy(Hit16.data() + 65536 - 16, "Zaaaaaaaaaaaaaa", 16);
    Ins16Hit64K.push_back(Hit16);

    std::string RFirst16(65536, 'a');
    std::memcpy(RFirst16.data(), "Zaaaaaaaaaaaaaa", 16);
    RIns16Hit64K.push_back(RFirst16);
  }

  std::vector<std::string> Rfind2Miss64K;
  std::vector<std::string> Rfind16Miss64K;
  std::vector<std::string> Rfind2HitEnd64K;
  std::vector<std::string> Rfind16HitStart64K;
  {
    Rfind2Miss64K.emplace_back(65536, 'a');
    Rfind16Miss64K.emplace_back(65536, 'a');
    std::string Hit2(65536, 'a');
    Hit2[65534] = 'z';
    Hit2[65535] = 'q';
    Rfind2HitEnd64K.push_back(std::move(Hit2));
    std::string Hit16(65536, 'a');
    std::memcpy(Hit16.data(), "Zaaaaaaaaaaaaaa", 16);
    Rfind16HitStart64K.push_back(std::move(Hit16));
  }
  std::vector<std::string> NumCorpus;
  std::string NumEqual64K(65536, '1');
  std::string NumLast64K = NumEqual64K;
  NumLast64K[65535] = '2';
  std::string NumShort64K(65535, '1');
  NumCorpus.push_back(NumEqual64K);

  std::vector<std::string> Count2Miss64K;
  std::vector<std::string> Count2Hit64K;
  std::vector<std::string> Count16Miss64K;
  std::vector<std::string> Count16Hit64K;
  {
    Count2Miss64K.emplace_back(65536, 'a');
    Count16Miss64K.emplace_back(65536, 'a');
    std::string Hit2;
    Hit2.reserve(65536);
    for (size_t I = 0; I != 32768; ++I)
      Hit2 += "zq";
    Count2Hit64K.push_back(std::move(Hit2));
    std::string Hit16;
    Hit16.reserve(65536);
    for (size_t I = 0; I != 4096; ++I)
      Hit16 += "Zaaaaaaaaaaaaaa";
    Count16Hit64K.push_back(std::move(Hit16));
  }
  std::vector<std::string> ParseDecCorpus;
  std::vector<std::string> ParseHexCorpus;
  ParseDecCorpus.emplace_back(65536, '0');
  ParseHexCorpus.emplace_back(65536, '0');
  std::vector<std::string> CmpCorpus;
  std::string CmpAll(65536, 'a');
  std::string CmpLast(65536, 'a');
  CmpLast[65535] = 'B';
  CmpCorpus.push_back(CmpAll);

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
  auto TimeEdit = [&](const auto &Set, auto Fn, bool Allow, bool Insensitive,
                      unsigned Max) {
    auto Start = std::chrono::steady_clock::now();
    unsigned long long Sink = 0;
    for (unsigned R = 0; R != Rounds; ++R)
      for (const auto &Pair : Set)
        Sink += Fn(StringRef(Pair.first), StringRef(Pair.second), Allow,
                   Insensitive, Max);
    auto End = std::chrono::steady_clock::now();
    double Ns = std::chrono::duration<double, std::nano>(End - Start).count();
    std::printf("  sink=%llu\n", Sink);
    return Ns / (double(Rounds) * Set.size());
  };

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
    auto ReportEditFallback = [&](const char *Name, const auto &Set,
                                  bool Allow, bool Insensitive, unsigned Max) {
      double Ns = TimeEdit(Set, ref_edit_distance, Allow, Insensitive, Max);
      std::printf("benchmark %s: c++ fallback %.2f ns\n", Name, Ns);
    };
    ReportEditFallback("edit_distance 8B", Edit8, true, false, 0);
    ReportEditFallback("edit_distance 16B", Edit16, true, false, 0);
    ReportEditFallback("edit_distance 32B", Edit32, true, false, 0);
    ReportEditFallback("edit_distance 64B", Edit64, true, false, 0);
    ReportEditFallback("edit_distance no-replace 32B", Edit32, false, false, 0);
    ReportEditFallback("edit_distance insensitive 32B", Edit32, true, true, 0);
    ReportEditFallback("edit_distance max2 32B", Edit32, true, false, 2);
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

  auto ReportEdit = [&](const char *Name, const auto &Set, bool Allow,
                        bool Insensitive, unsigned Max) {
    double C = 0.0;
    double R = 0.0;
    if (Backend != BenchBackend::Rust) {
      C = TimeEdit(Set, ref_edit_distance, Allow, Insensitive, Max);
      std::printf("benchmark %s: c++ %.2f ns\n", Name, C);
    }
    if (Backend != BenchBackend::Cpp) {
      R = TimeEdit(Set, [](StringRef A, StringRef B, bool Allow, bool Insensitive,
                           unsigned Max) {
        return Insensitive ? A.edit_distance_insensitive(B, Allow, Max)
                           : A.edit_distance(B, Allow, Max);
      }, Allow, Insensitive, Max);
      std::printf("benchmark %s: rust %.2f ns\n", Name, R);
    }
    if (Backend == BenchBackend::Both)
      std::printf("benchmark %s: speedup %.2fx\n", Name, C / R);
  };

  auto ReportFindCore = [&](const char *Name,
                            const std::vector<std::string> &Set,
                            StringRef Needle) {
    ReportFind(
        Name, [](StringRef S, StringRef C) { return ref_find(S, C, 0); },
        [](StringRef S, StringRef C) { return S.find(C, 0); }, Set, Needle);
  };

  auto ReportInsChar = [&](const char *Name,
                           const std::vector<std::string> &Set, char Ch,
                           bool Reverse) {
    if (Reverse)
      ReportFind(
          Name, [Ch](StringRef S, StringRef) {
            return ref_rfind_insensitive_char(S, Ch, StringRef::npos);
          },
          [Ch](StringRef S, StringRef) {
            return S.rfind_insensitive(Ch, StringRef::npos);
          },
          Set, StringRef());
    else
      ReportFind(
          Name, [Ch](StringRef S, StringRef) {
            return ref_find_insensitive_char(S, Ch, 0);
          },
          [Ch](StringRef S, StringRef) {
            return S.find_insensitive(Ch, 0);
          },
          Set, StringRef());
  };

  auto ReportCmp = [&](const char *Name,
                       const std::vector<std::string> &Set, StringRef Other,
                       int Kind) {
    auto Ref = [Kind](StringRef S, StringRef C) -> size_t {
      if (Kind == 0)
        return static_cast<size_t>(ref_compare_insensitive(S, C) + 1);
      if (Kind == 1)
        return ref_starts_with_insensitive(S, C);
      return ref_ends_with_insensitive(S, C);
    };
    auto Rust = [Kind](StringRef S, StringRef C) -> size_t {
      if (Kind == 0)
        return static_cast<size_t>(S.compare_insensitive(C) + 1);
      if (Kind == 1)
        return S.starts_with_insensitive(C);
      return S.ends_with_insensitive(C);
    };
    ReportFind(Name, Ref, Rust, Set, Other);
  };

  auto ReportRfind = [&](const char *Name,
                          const std::vector<std::string> &Set,
                          StringRef Needle) {
    ReportFind(Name, [](StringRef S, StringRef C) { return ref_rfind(S, C); },
               [](StringRef S, StringRef C) { return S.rfind(C); }, Set,
               Needle);
  };

  auto ReportNumeric = [&](const char *Name,
                            const std::vector<std::string> &Set,
                            StringRef Other) {
    ReportFind(
        Name, [](StringRef S, StringRef C) {
          return static_cast<size_t>(ref_compare_numeric(S, C) + 1);
        },
        [](StringRef S, StringRef C) {
          return static_cast<size_t>(S.compare_numeric(C) + 1);
        },
        Set, Other);
  };

  auto ReportCount = [&](const char *Name,
                          const std::vector<std::string> &Set,
                          StringRef Needle) {
    ReportFind(
        Name, [](StringRef S, StringRef C) { return ref_count(S, C); },
        [](StringRef S, StringRef C) { return S.count(C); }, Set, Needle);
  };

  auto ReportParse = [&](const char *Name,
                           const std::vector<std::string> &Set,
                           unsigned Radix, bool Signed) {
    ReportFind(
        Name, [Radix, Signed](StringRef S, StringRef) {
          if (Signed) {
            long long Value = 0;
            return ref_get_signed(S, Radix, Value)
                       ? size_t(0)
                       : static_cast<size_t>(Value);
          }
          unsigned long long Value = 0;
          return ref_get_unsigned(S, Radix, Value)
                     ? size_t(0)
                     : static_cast<size_t>(Value);
        },
        [Radix, Signed](StringRef S, StringRef) {
          if (Signed) {
            long long Value = 0;
            return getAsSignedInteger(S, Radix, Value)
                       ? size_t(0)
                       : static_cast<size_t>(Value);
          }
          unsigned long long Value = 0;
          return getAsUnsignedInteger(S, Radix, Value)
                     ? size_t(0)
                     : static_cast<size_t>(Value);
        },
        Set, StringRef());
  };

  auto ReportInsString = [&](const char *Name,
                             const std::vector<std::string> &Set,
                             StringRef Needle, bool Reverse) {
    if (Reverse)
      ReportFind(
          Name, [](StringRef S, StringRef C) {
            return ref_rfind_insensitive(S, C);
          },
          [](StringRef S, StringRef C) { return S.rfind_insensitive(C); },
          Set, Needle);
    else
      ReportFind(
          Name, [](StringRef S, StringRef C) {
            return ref_find_insensitive(S, C, 0);
          },
          [](StringRef S, StringRef C) { return S.find_insensitive(C, 0); },
          Set, Needle);
  };

  if (ParseOnly) {
    ReportParse("parse unsigned dec zeros 64K", ParseDecCorpus, 10, false);
    ReportParse("parse unsigned hex zeros 64K", ParseHexCorpus, 16, false);
    ReportParse("parse signed dec zeros 64K", ParseDecCorpus, 10, true);
    return;
  }

  if (CountOnly) {
    ReportCount("count 2B miss 64K", Count2Miss64K, "zq");
    ReportCount("count 2B hit 64K", Count2Hit64K, "zq");
    ReportCount("count 16B miss 64K", Count16Miss64K, "Zaaaaaaaaaaaaaa");
    ReportCount("count 16B hit 64K", Count16Hit64K, "Zaaaaaaaaaaaaaa");
    return;
  }

  if (NumericOnly) {
    ReportNumeric("compare_numeric equal digits 64K", NumCorpus, NumEqual64K);
    ReportNumeric("compare_numeric diff last digit 64K", NumCorpus, NumLast64K);
    ReportNumeric("compare_numeric longer digits 64K", NumCorpus, NumShort64K);
    return;
  }

  if (RfindOnly) {
    ReportRfind("rfind 1B miss 64K", Rfind2Miss64K, "z");
    ReportRfind("rfind 2B miss 64K", Rfind2Miss64K, "zq");
    ReportRfind("rfind 16B miss 64K", Rfind16Miss64K, "Zaaaaaaaaaaaaaa");
    ReportRfind("rfind 2B hit end 64K", Rfind2HitEnd64K, "zq");
    ReportRfind("rfind 16B hit start 64K", Rfind16HitStart64K,
                "Zaaaaaaaaaaaaaa");
    return;
  }

  if (CompareOnly) {
    ReportCmp("compare_insensitive equal 64K", CmpCorpus, CmpAll, 0);
    ReportCmp("compare_insensitive diff last 64K", CmpCorpus, CmpLast, 0);
    ReportCmp("starts_with_insensitive 64K", CmpCorpus, CmpAll, 1);
    ReportCmp("starts_with_insensitive miss 64K", CmpCorpus, CmpLast, 1);
    ReportCmp("ends_with_insensitive 64K", CmpCorpus, CmpAll, 2);
    ReportCmp("ends_with_insensitive miss 64K", CmpCorpus, CmpLast, 2);
    return;
  }

  if (InsensitiveOnly) {
    ReportInsChar("find_insensitive char miss 64K", InsCharMiss64K, 'z',
                  false);
    ReportInsChar("find_insensitive char hit 64K", InsCharHit64K, 'z', false);
    ReportInsString("find_insensitive 2B miss 64K", Ins2Miss64K, "Zq", false);
    ReportInsString("find_insensitive 2B hit 64K", Ins2Hit64K, "Zq", false);
    ReportInsString("find_insensitive 16B miss 64K", Ins16Miss64K,
                    "Zaaaaaaaaaaaaaa", false);
    ReportInsString("find_insensitive 16B hit 64K", Ins16Hit64K,
                    "Zaaaaaaaaaaaaaa", false);
    ReportInsChar("rfind_insensitive char miss 64K", InsCharMiss64K, 'z', true);
    ReportInsChar("rfind_insensitive char hit 64K", RInsCharHit64K, 'z', true);
    ReportInsString("rfind_insensitive 2B miss 64K", RIns2Miss64K, "Zq", true);
    ReportInsString("rfind_insensitive 2B hit 64K", RIns2Hit64K, "Zq", true);
    ReportInsString("rfind_insensitive 16B miss 64K", RIns16Miss64K,
                    "Zaaaaaaaaaaaaaa", true);
    ReportInsString("rfind_insensitive 16B hit 64K", RIns16Hit64K,
                    "Zaaaaaaaaaaaaaa", true);
    return;
  }

  if (FindOnly) {
    ReportFindCore("find 1B miss 64K", FindMiss64K, "z");
    ReportFindCore("find 1B hit 64K", FindHit64K, "z");
    ReportFindCore("find 2B miss 64K", FindMiss64K, "zq");
    ReportFindCore("find 2B hit 64K", FindHit64K, "zq");
    ReportFindCore("find 16B miss 64K", FindMiss64K,
                   StringRef("zaaaaaaaaaaaaaaa"));
    ReportFindCore("find 16B hit 64K", FindHitNeedle64K,
                   StringRef("zaaaaaaaaaaaaaaa"));
    ReportFindCore("find 64B miss 64K", FindMiss64K,
                   StringRef("zaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
    ReportFindCore("find 64B hit 64K", FindHitNeedle64K,
                   StringRef("zaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
    ReportFindCore("find 2B miss 4K", FindMiss4K, "zq");
    return;
  }

  if (EditOnly) {
    ReportEdit("edit_distance 8B", Edit8, true, false, 0);
    ReportEdit("edit_distance 16B", Edit16, true, false, 0);
    ReportEdit("edit_distance 32B", Edit32, true, false, 0);
    ReportEdit("edit_distance 64B", Edit64, true, false, 0);
    ReportEdit("edit_distance no-replace 32B", Edit32, false, false, 0);
    ReportEdit("edit_distance insensitive 32B", Edit32, true, true, 0);
    ReportEdit("edit_distance max2 32B", Edit32, true, false, 2);
    return;
  }

  ReportEdit("edit_distance 8B", Edit8, true, false, 0);
  ReportEdit("edit_distance 16B", Edit16, true, false, 0);
  ReportEdit("edit_distance 32B", Edit32, true, false, 0);
  ReportEdit("edit_distance 64B", Edit64, true, false, 0);
  ReportEdit("edit_distance no-replace 32B", Edit32, false, false, 0);
  ReportEdit("edit_distance insensitive 32B", Edit32, true, true, 0);
  ReportEdit("edit_distance max2 32B", Edit32, true, false, 2);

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

  ReportFindCore("find 1B miss 64K", FindMiss64K, "z");
  ReportFindCore("find 1B hit 64K", FindHit64K, "z");
  ReportFindCore("find 2B miss 64K", FindMiss64K, "zq");
  ReportFindCore("find 2B hit 64K", FindHit64K, "zq");
  ReportFindCore("find 16B miss 64K", FindMiss64K,
                 StringRef("zaaaaaaaaaaaaaaa"));
  ReportFindCore("find 16B hit 64K", FindHitNeedle64K,
                 StringRef("zaaaaaaaaaaaaaaa"));
  ReportFindCore("find 64B miss 64K", FindMiss64K,
                 StringRef("zaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
  ReportFindCore("find 64B hit 64K", FindHitNeedle64K,
                 StringRef("zaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
  ReportFindCore("find 2B miss 4K", FindMiss4K, "zq");
  ReportInsChar("find_insensitive char miss 64K", InsCharMiss64K, 'z',
                false);
  ReportInsChar("find_insensitive char hit 64K", InsCharHit64K, 'z', false);
  ReportInsString("find_insensitive 2B miss 64K", Ins2Miss64K, "Zq", false);
  ReportInsString("find_insensitive 2B hit 64K", Ins2Hit64K, "Zq", false);
  ReportInsString("find_insensitive 16B miss 64K", Ins16Miss64K,
                  "Zaaaaaaaaaaaaaa", false);
  ReportInsString("find_insensitive 16B hit 64K", Ins16Hit64K,
                  "Zaaaaaaaaaaaaaa", false);
  ReportInsChar("rfind_insensitive char miss 64K", InsCharMiss64K, 'z', true);
  ReportInsChar("rfind_insensitive char hit 64K", RInsCharHit64K, 'z', true);
  ReportInsString("rfind_insensitive 2B miss 64K", RIns2Miss64K, "Zq", true);
  ReportInsString("rfind_insensitive 2B hit 64K", RIns2Hit64K, "Zq", true);
  ReportInsString("rfind_insensitive 16B miss 64K", RIns16Miss64K,
                  "Zaaaaaaaaaaaaaa", true);
  ReportInsString("rfind_insensitive 16B hit 64K", RIns16Hit64K,
                  "Zaaaaaaaaaaaaaa", true);
  ReportCmp("compare_insensitive equal 64K", CmpCorpus, CmpAll, 0);
  ReportCmp("compare_insensitive diff last 64K", CmpCorpus, CmpLast, 0);
  ReportCmp("starts_with_insensitive 64K", CmpCorpus, CmpAll, 1);
  ReportCmp("starts_with_insensitive miss 64K", CmpCorpus, CmpLast, 1);
  ReportCmp("ends_with_insensitive 64K", CmpCorpus, CmpAll, 2);
  ReportCmp("ends_with_insensitive miss 64K", CmpCorpus, CmpLast, 2);
  ReportRfind("rfind 1B miss 64K", Rfind2Miss64K, "z");
  ReportRfind("rfind 2B miss 64K", Rfind2Miss64K, "zq");
  ReportRfind("rfind 16B miss 64K", Rfind16Miss64K, "Zaaaaaaaaaaaaaa");
  ReportRfind("rfind 2B hit end 64K", Rfind2HitEnd64K, "zq");
  ReportRfind("rfind 16B hit start 64K", Rfind16HitStart64K,
              "Zaaaaaaaaaaaaaa");
  ReportNumeric("compare_numeric equal digits 64K", NumCorpus, NumEqual64K);
  ReportNumeric("compare_numeric diff last digit 64K", NumCorpus, NumLast64K);
  ReportNumeric("compare_numeric longer digits 64K", NumCorpus, NumShort64K);
  ReportCount("count 2B miss 64K", Count2Miss64K, "zq");
  ReportCount("count 2B hit 64K", Count2Hit64K, "zq");
  ReportCount("count 16B miss 64K", Count16Miss64K, "Zaaaaaaaaaaaaaa");
  ReportCount("count 16B hit 64K", Count16Hit64K, "Zaaaaaaaaaaaaaa");
  ReportParse("parse unsigned dec zeros 64K", ParseDecCorpus, 10, false);
  ReportParse("parse unsigned hex zeros 64K", ParseHexCorpus, 16, false);
  ReportParse("parse signed dec zeros 64K", ParseDecCorpus, 10, true);
}

} // namespace

int main(int Argc, char **Argv) {
  bool NoChecks = false;
  bool EditOnly = false;
  bool FindOnly = false;
  bool InsensitiveOnly = false;
  bool CompareOnly = false;
  bool RfindOnly = false;
  bool NumericOnly = false;
  bool CountOnly = false;
  bool ParseOnly = false;
  BenchBackend Backend = BenchBackend::Both;
  for (int I = 1; I != Argc; ++I) {
    StringRef Arg(Argv[I]);
    if (Arg == "--no-checks") {
      NoChecks = true;
    } else if (Arg == "--bench-backend=cpp") {
      Backend = BenchBackend::Cpp;
    } else if (Arg == "--bench-backend=rust") {
      Backend = BenchBackend::Rust;
    } else if (Arg == "--bench=edit") {
      EditOnly = true;
    } else if (Arg == "--bench=find") {
      FindOnly = true;
    } else if (Arg == "--bench=insensitive") {
      InsensitiveOnly = true;
    } else if (Arg == "--bench=compare") {
      CompareOnly = true;
    } else if (Arg == "--bench=rfind") {
      RfindOnly = true;
    } else if (Arg == "--bench=numeric") {
      NumericOnly = true;
    } else if (Arg == "--bench=count") {
      CountOnly = true;
    } else if (Arg == "--bench=parse") {
      ParseOnly = true;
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
    testFind(C);
    testInsensitiveFind(C);
    testInsensitiveCompare(C);
    testRfindString(C);
    testCompareNumeric(C);
    testCount(C);
    testParseInteger(C);
    testEditDistance(C);
    std::printf("corpus: %llu checks, %llu mismatches\n", C.Checks,
                C.Failures);
    if (C.Failures)
      return 1;
  }
  benchmark(Backend, EditOnly, FindOnly, InsensitiveOnly, CompareOnly, RfindOnly, NumericOnly, CountOnly, ParseOnly);
  if (!NoChecks)
    std::printf("OK: Rust StringRef case conversion matches C++\n");
  return 0;
}
