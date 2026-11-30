//===-- StringRef.cpp - Lightweight String References ---------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/edit_distance.h"
#include "llvm/Support/Error.h"
#include <bitset>

using namespace llvm;

#if defined(LLVM_RUST_STRINGREF) && (defined(__GNUC__) || defined(__clang__))
// Checked Rust builds can retain core panic routines that reference this
// symbol even though panic=abort never unwinds through the C++ wrapper.
extern "C" __attribute__((weak)) void rust_eh_personality() {}
#endif

#ifdef LLVM_RUST_STRINGREF
extern "C" {
size_t llvm_stringref_case_convert(const char *, size_t, char *, bool);
size_t llvm_stringref_find_first_of(const char *, size_t, const char *, size_t,
                                    size_t);
size_t llvm_stringref_find_first_not_of(const char *, size_t, const char *,
                                        size_t, size_t);
size_t llvm_stringref_find_last_of(const char *, size_t, const char *, size_t,
                                   size_t);
size_t llvm_stringref_find_last_not_of(const char *, size_t, const char *,
                                       size_t, size_t);
unsigned llvm_stringref_edit_distance(const char *, size_t, const char *, size_t,
                                      bool, bool, unsigned);
size_t llvm_stringref_find(const char *, size_t, const char *, size_t, size_t);
size_t llvm_stringref_find_insensitive_char(const char *, size_t, unsigned char,
                                            size_t);
size_t llvm_stringref_find_insensitive(const char *, size_t, const char *,
                                       size_t, size_t);
size_t llvm_stringref_rfind_insensitive_char(const char *, size_t, unsigned char,
                                             size_t);
size_t llvm_stringref_rfind_insensitive(const char *, size_t, const char *,
                                        size_t);
int llvm_stringref_compare_insensitive(const char *, size_t, const char *,
                                       size_t);
size_t llvm_stringref_rfind(const char *, size_t, const char *, size_t);
int llvm_stringref_compare_numeric(const char *, size_t, const char *, size_t);
size_t llvm_stringref_count(const char *, size_t, const char *, size_t);
bool llvm_stringref_get_as_double_fast(const char *, size_t, double *);
unsigned llvm_stringref_autosense(const char **, size_t *);
bool llvm_stringref_consume_unsigned(const char **, size_t *, unsigned,
                                     unsigned long long *);
bool llvm_stringref_consume_signed(const char **, size_t *, unsigned,
                                   long long *);
}

#if defined(LLVM_RUST_APINT)
extern "C" size_t llvm_stringref_consume_integer_radix(const char *, size_t,
                                                      unsigned, uint64_t *,
                                                      size_t);
#endif
#endif

#ifndef LLVM_RUST_STRINGREF
// strncasecmp() is not available on non-POSIX systems, so define an
// alternative function here.
static int ascii_strncasecmp(StringRef LHS, StringRef RHS) {
  for (auto [LC, RC] : zip_equal(LHS, RHS)) {
    unsigned char LHC = toLower(LC);
    unsigned char RHC = toLower(RC);
    if (LHC != RHC)
      return LHC < RHC ? -1 : 1;
  }
  return 0;
}
#endif

int StringRef::compare_insensitive(StringRef RHS) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_compare_insensitive(data(), size(), RHS.data(),
                                            RHS.size());
#else
  size_t Min = std::min(size(), RHS.size());
  if (int Res = ascii_strncasecmp(take_front(Min), RHS.take_front(Min)))
    return Res;
  if (size() == RHS.size())
    return 0;
  return size() < RHS.size() ? -1 : 1;
#endif
}

bool StringRef::starts_with_insensitive(StringRef Prefix) const {
#ifdef LLVM_RUST_STRINGREF
  return size() >= Prefix.size() &&
         llvm_stringref_compare_insensitive(data(), Prefix.size(),
                                            Prefix.data(), Prefix.size()) == 0;
#else
  return size() >= Prefix.size() &&
         ascii_strncasecmp(take_front(Prefix.size()), Prefix) == 0;
#endif
}

bool StringRef::ends_with_insensitive(StringRef Suffix) const {
#ifdef LLVM_RUST_STRINGREF
  return size() >= Suffix.size() &&
         llvm_stringref_compare_insensitive(data() + size() - Suffix.size(),
                                            Suffix.size(), Suffix.data(),
                                            Suffix.size()) == 0;
#else
  return size() >= Suffix.size() &&
         ascii_strncasecmp(take_back(Suffix.size()), Suffix) == 0;
#endif
}

size_t StringRef::find_insensitive(char C, size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_insensitive_char(data(), size(),
                                              (unsigned char)C, From);
#else
  char L = toLower(C);
  return find_if([L](char D) { return toLower(D) == L; }, From);
#endif
}

/// compare_numeric - Compare strings, handle embedded numbers.
int StringRef::compare_numeric(StringRef RHS) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_compare_numeric(data(), size(), RHS.data(),
                                        RHS.size());
#else
  for (size_t I = 0, E = std::min(size(), RHS.size()); I != E; ++I) {
    // Check for sequences of digits.
    if (isDigit(data()[I]) && isDigit(RHS.data()[I])) {
      // The longer sequence of numbers is considered larger.
      // This doesn't really handle prefixed zeros well.
      size_t J;
      for (J = I + 1; J != E + 1; ++J) {
        bool ld = J < size() && isDigit(data()[J]);
        bool rd = J < RHS.size() && isDigit(RHS.data()[J]);
        if (ld != rd)
          return rd ? -1 : 1;
        if (!rd)
          break;
      }
      // The two number sequences have the same length (J-I), just memcmp them.
      if (int Res = compareMemory(data() + I, RHS.data() + I, J - I))
        return Res < 0 ? -1 : 1;
      // Identical number sequences, continue search after the numbers.
      I = J - 1;
      continue;
    }
    if (data()[I] != RHS.data()[I])
      return (unsigned char)data()[I] < (unsigned char)RHS.data()[I] ? -1 : 1;
  }
  if (size() == RHS.size())
    return 0;
  return size() < RHS.size() ? -1 : 1;
#endif
}

// Compute the edit distance between the two given strings.
unsigned StringRef::edit_distance(llvm::StringRef Other,
                                  bool AllowReplacements,
                                  unsigned MaxEditDistance) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_edit_distance(
      data(), size(), Other.data(), Other.size(), AllowReplacements, false,
      MaxEditDistance);
#else
  return llvm::ComputeEditDistance(ArrayRef(data(), size()),
                                   ArrayRef(Other.data(), Other.size()),
                                   AllowReplacements, MaxEditDistance);
#endif
}

unsigned llvm::StringRef::edit_distance_insensitive(
    StringRef Other, bool AllowReplacements, unsigned MaxEditDistance) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_edit_distance(
      data(), size(), Other.data(), Other.size(), AllowReplacements, true,
      MaxEditDistance);
#else
  return llvm::ComputeMappedEditDistance(
      ArrayRef(data(), size()), ArrayRef(Other.data(), Other.size()),
      llvm::toLower, AllowReplacements, MaxEditDistance);
#endif
}

//===----------------------------------------------------------------------===//
// String Operations
//===----------------------------------------------------------------------===//

std::string StringRef::lower() const {
#ifdef LLVM_RUST_STRINGREF
  std::string Result(size(), '\0');
  llvm_stringref_case_convert(data(), size(), Result.data(), false);
  return Result;
#else
  return std::string(map_iterator(begin(), toLower),
                     map_iterator(end(), toLower));
#endif
}

std::string StringRef::upper() const {
#ifdef LLVM_RUST_STRINGREF
  std::string Result(size(), '\0');
  llvm_stringref_case_convert(data(), size(), Result.data(), true);
  return Result;
#else
  return std::string(map_iterator(begin(), toUpper),
                     map_iterator(end(), toUpper));
#endif
}

//===----------------------------------------------------------------------===//
// String Searching
//===----------------------------------------------------------------------===//


/// find - Search for the first string \arg Str in the string.
///
/// \return - The index of the first occurrence of \arg Str, or npos if not
/// found.
size_t StringRef::find(StringRef Str, size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find(data(), size(), Str.data(), Str.size(), From);
#else
  if (From > size())
    return npos;

  const char *Start = data() + From;
  size_t Size = size() - From;

  const char *Needle = Str.data();
  size_t N = Str.size();
  if (N == 0)
    return From;
  if (Size < N)
    return npos;
  if (N == 1) {
    const char *Ptr = (const char *)::memchr(Start, Needle[0], Size);
    return Ptr == nullptr ? npos : Ptr - data();
  }

  const char *Stop = Start + (Size - N + 1);

  if (N == 2) {
    // Provide a fast path for newline finding (CRLF case) in InclusionRewriter.
    // Not the most optimized strategy, but getting memcmp inlined should be
    // good enough.
    do {
      if (std::memcmp(Start, Needle, 2) == 0)
        return Start - data();
      ++Start;
    } while (Start < Stop);
    return npos;
  }

  // For short haystacks or unsupported needles fall back to the naive algorithm
  if (Size < 16 || N > 255) {
    do {
      if (std::memcmp(Start, Needle, N) == 0)
        return Start - data();
      ++Start;
    } while (Start < Stop);
    return npos;
  }

  // Build the bad char heuristic table, with uint8_t to reduce cache thrashing.
  uint8_t BadCharSkip[256];
  std::memset(BadCharSkip, N, 256);
  for (unsigned i = 0; i != N-1; ++i)
    BadCharSkip[(uint8_t)Str[i]] = N-1-i;

  do {
    uint8_t Last = Start[N - 1];
    if (LLVM_UNLIKELY(Last == (uint8_t)Needle[N - 1]))
      if (std::memcmp(Start, Needle, N - 1) == 0)
        return Start - data();

    // Otherwise skip the appropriate number of bytes.
    Start += BadCharSkip[Last];
  } while (Start < Stop);

  return npos;
#endif
}

size_t StringRef::find_insensitive(StringRef Str, size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_insensitive(data(), size(), Str.data(),
                                         Str.size(), From);
#else
  StringRef This = substr(From);
  while (This.size() >= Str.size()) {
    if (This.starts_with_insensitive(Str))
      return From;
    This = This.drop_front();
    ++From;
  }
  return npos;
#endif
}

size_t StringRef::rfind_insensitive(char C, size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_rfind_insensitive_char(data(), size(),
                                               (unsigned char)C, From);
#else
  From = std::min(From, size());
  size_t i = From;
  while (i != 0) {
    --i;
    if (toLower(data()[i]) == toLower(C))
      return i;
  }
  return npos;
#endif
}

/// rfind - Search for the last string \arg Str in the string.
///
/// \return - The index of the last occurrence of \arg Str, or npos if not
/// found.
size_t StringRef::rfind(StringRef Str) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_rfind(data(), size(), Str.data(), Str.size());
#else
  return std::string_view(*this).rfind(Str);
#endif
}

size_t StringRef::rfind_insensitive(StringRef Str) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_rfind_insensitive(data(), size(), Str.data(),
                                          Str.size());
#else
  size_t N = Str.size();
  if (N > size())
    return npos;
  for (size_t i = size() - N + 1, e = 0; i != e;) {
    --i;
    if (substr(i, N).equals_insensitive(Str))
      return i;
  }
  return npos;
#endif
}

/// find_first_of - Find the first character in the string that is in \arg
/// Chars, or npos if not found.
///
/// Note: O(size() + Chars.size())
StringRef::size_type StringRef::find_first_of(StringRef Chars,
                                              size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_first_of(data(), size(), Chars.data(),
                                      Chars.size(), From);
#else
  std::bitset<1 << CHAR_BIT> CharBits;
  for (char C : Chars)
    CharBits.set((unsigned char)C);

  for (size_type i = std::min(From, size()), e = size(); i != e; ++i)
    if (CharBits.test((unsigned char)data()[i]))
      return i;
  return npos;
#endif
}

/// find_first_not_of - Find the first character in the string that is not
/// \arg C or npos if not found.
StringRef::size_type StringRef::find_first_not_of(char C, size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_first_not_of(data(), size(), &C, 1, From);
#else
  return std::string_view(*this).find_first_not_of(C, From);
#endif
}

/// find_first_not_of - Find the first character in the string that is not
/// in the string \arg Chars, or npos if not found.
///
/// Note: O(size() + Chars.size())
StringRef::size_type StringRef::find_first_not_of(StringRef Chars,
                                                  size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_first_not_of(data(), size(), Chars.data(),
                                          Chars.size(), From);
#else
  std::bitset<1 << CHAR_BIT> CharBits;
  for (char C : Chars)
    CharBits.set((unsigned char)C);

  for (size_type i = std::min(From, size()), e = size(); i != e; ++i)
    if (!CharBits.test((unsigned char)data()[i]))
      return i;
  return npos;
#endif
}

/// find_last_of - Find the last character in the string that is in \arg C,
/// or npos if not found.
///
/// Note: O(size() + Chars.size())
StringRef::size_type StringRef::find_last_of(StringRef Chars,
                                             size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_last_of(data(), size(), Chars.data(),
                                     Chars.size(), From);
#else
  std::bitset<1 << CHAR_BIT> CharBits;
  for (char C : Chars)
    CharBits.set((unsigned char)C);

  for (size_type i = std::min(From, size()) - 1, e = -1; i != e; --i)
    if (CharBits.test((unsigned char)data()[i]))
      return i;
  return npos;
#endif
}

/// find_last_not_of - Find the last character in the string that is not
/// \arg C, or npos if not found.
StringRef::size_type StringRef::find_last_not_of(char C, size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_last_not_of(data(), size(), &C, 1, From);
#else
  for (size_type i = std::min(From, size()) - 1, e = -1; i != e; --i)
    if (data()[i] != C)
      return i;
  return npos;
#endif
}

/// find_last_not_of - Find the last character in the string that is not in
/// \arg Chars, or npos if not found.
///
/// Note: O(size() + Chars.size())
StringRef::size_type StringRef::find_last_not_of(StringRef Chars,
                                                 size_t From) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_find_last_not_of(data(), size(), Chars.data(),
                                         Chars.size(), From);
#else
  std::bitset<1 << CHAR_BIT> CharBits;
  for (char C : Chars)
    CharBits.set((unsigned char)C);

  for (size_type i = std::min(From, size()) - 1, e = -1; i != e; --i)
    if (!CharBits.test((unsigned char)data()[i]))
      return i;
  return npos;
#endif
}

void StringRef::split(SmallVectorImpl<StringRef> &A,
                      StringRef Separator, int MaxSplit,
                      bool KeepEmpty) const {
  StringRef S = *this;

  // Count down from MaxSplit. When MaxSplit is -1, this will just split
  // "forever". This doesn't support splitting more than 2^31 times
  // intentionally; if we ever want that we can make MaxSplit a 64-bit integer
  // but that seems unlikely to be useful.
  while (MaxSplit-- != 0) {
    size_t Idx = S.find(Separator);
    if (Idx == npos)
      break;

    // Push this split.
    if (KeepEmpty || Idx > 0)
      A.push_back(S.slice(0, Idx));

    // Jump forward.
    S = S.substr(Idx + Separator.size());
  }

  // Push the tail.
  if (KeepEmpty || !S.empty())
    A.push_back(S);
}

void StringRef::split(SmallVectorImpl<StringRef> &A, char Separator,
                      int MaxSplit, bool KeepEmpty) const {
  StringRef S = *this;

  // Count down from MaxSplit. When MaxSplit is -1, this will just split
  // "forever". This doesn't support splitting more than 2^31 times
  // intentionally; if we ever want that we can make MaxSplit a 64-bit integer
  // but that seems unlikely to be useful.
  while (MaxSplit-- != 0) {
    size_t Idx = S.find(Separator);
    if (Idx == npos)
      break;

    // Push this split.
    if (KeepEmpty || Idx > 0)
      A.push_back(S.slice(0, Idx));

    // Jump forward.
    S = S.substr(Idx + 1);
  }

  // Push the tail.
  if (KeepEmpty || !S.empty())
    A.push_back(S);
}

//===----------------------------------------------------------------------===//
// Helpful Algorithms
//===----------------------------------------------------------------------===//

/// count - Return the number of non-overlapped occurrences of \arg Str in
/// the string.
size_t StringRef::count(StringRef Str) const {
#ifdef LLVM_RUST_STRINGREF
  return llvm_stringref_count(data(), size(), Str.data(), Str.size());
#else
  size_t Count = 0;
  size_t Pos = 0;
  size_t N = Str.size();
  // TODO: For an empty `Str` we return 0 for legacy reasons. Consider changing
  //       this to `Length + 1` which is more in-line with the function
  //       description.
  if (!N)
    return 0;
  while ((Pos = find(Str, Pos)) != npos) {
    ++Count;
    Pos += N;
  }
  return Count;
#endif
}

unsigned llvm::getAutoSenseRadix(StringRef &Str) {
#ifdef LLVM_RUST_STRINGREF
  const char *Data = Str.data();
  size_t Len = Str.size();
  unsigned Radix = llvm_stringref_autosense(&Data, &Len);
  Str = StringRef(Data, Len);
  return Radix;
#else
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
#endif
}

bool llvm::consumeUnsignedInteger(StringRef &Str, unsigned Radix,
                                  unsigned long long &Result) {
#ifdef LLVM_RUST_STRINGREF
  const char *Data = Str.data();
  size_t Len = Str.size();
  bool Failed = llvm_stringref_consume_unsigned(&Data, &Len, Radix, &Result);
  Str = StringRef(Data, Len);
  return Failed;
#else
  // Autosense radix if not specified.
  if (Radix == 0)
    Radix = getAutoSenseRadix(Str);

  // Empty strings (after the radix autosense) are invalid.
  if (Str.empty()) return true;

  // Parse all the bytes of the string given this radix.  Watch for overflow.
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

    // If the parsed value is larger than the integer radix, we cannot
    // consume any more characters.
    if (CharVal >= Radix)
      break;

    // Add in this character.
    unsigned long long PrevResult = Result;
    Result = Result * Radix + CharVal;

    // Check for overflow by shifting back and seeing if bits were lost.
    if (Result / Radix < PrevResult)
      return true;

    Str2 = Str2.substr(1);
  }

  // We consider the operation a failure if no characters were consumed
  // successfully.
  if (Str.size() == Str2.size())
    return true;

  Str = Str2;
  return false;
#endif
}

bool llvm::consumeSignedInteger(StringRef &Str, unsigned Radix,
                                long long &Result) {
#ifdef LLVM_RUST_STRINGREF
  const char *Data = Str.data();
  size_t Len = Str.size();
  bool Failed = llvm_stringref_consume_signed(&Data, &Len, Radix, &Result);
  Str = StringRef(Data, Len);
  return Failed;
#else
  unsigned long long ULLVal;

  // Handle positive strings first.
  if (!Str.starts_with("-")) {
    if (consumeUnsignedInteger(Str, Radix, ULLVal) ||
        // Check for value so large it overflows a signed value.
        (long long)ULLVal < 0)
      return true;
    Result = ULLVal;
    return false;
  }

  // Get the positive part of the value.
  StringRef Str2 = Str.drop_front(1);
  if (consumeUnsignedInteger(Str2, Radix, ULLVal) ||
      // Reject values so large they'd overflow as negative signed, but allow
      // "-0".  This negates the unsigned so that the negative isn't undefined
      // on signed overflow.
      (long long)-ULLVal > 0)
    return true;

  Str = Str2;
  Result = -ULLVal;
  return false;
#endif
}

/// GetAsUnsignedInteger - Workhorse method that converts a integer character
/// sequence of radix up to 36 to an unsigned long long value.
bool llvm::getAsUnsignedInteger(StringRef Str, unsigned Radix,
                                unsigned long long &Result) {
  if (consumeUnsignedInteger(Str, Radix, Result))
    return true;

  // For getAsUnsignedInteger, we require the whole string to be consumed or
  // else we consider it a failure.
  return !Str.empty();
}

bool llvm::getAsSignedInteger(StringRef Str, unsigned Radix,
                              long long &Result) {
  if (consumeSignedInteger(Str, Radix, Result))
    return true;

  // For getAsSignedInteger, we require the whole string to be consumed or else
  // we consider it a failure.
  return !Str.empty();
}

bool StringRef::consumeInteger(unsigned Radix, APInt &Result) {
  StringRef Str = *this;

  // Autosense radix if not specified.
  if (Radix == 0)
    Radix = getAutoSenseRadix(Str);

  assert(Radix > 1 && Radix <= 36);

  // Empty strings (after the radix autosense) are invalid.
  if (Str.empty()) return true;

  // Skip leading zeroes.  This can be a significant improvement if
  // it means we don't need > 64 bits.
  Str = Str.ltrim('0');

  // If it was nothing but zeroes....
  if (Str.empty()) {
    Result = APInt(64, 0);
    *this = Str;
    return false;
  }

  // (Over-)estimate the required number of bits.
  unsigned Log2Radix = 0;
  while ((1U << Log2Radix) < Radix) Log2Radix++;
  bool IsPowerOf2Radix = ((1U << Log2Radix) == Radix);

  unsigned BitWidth = Log2Radix * Str.size();
  if (BitWidth < Result.getBitWidth())
    BitWidth = Result.getBitWidth(); // don't shrink the result
  else if (BitWidth > Result.getBitWidth())
    Result = Result.zext(BitWidth);

#if defined(LLVM_RUST_APINT)
  if (Radix == 2 || Radix == 8 || Radix == 10 || Radix == 16 ||
      Radix == 36) {
    SmallVector<uint64_t, 8> Words(Result.getNumWords());
    size_t Consumed = llvm_stringref_consume_integer_radix(
        Str.data(), Str.size(), Radix, Words.data(), Words.size());
    if (Consumed != 0) {
      Result = APInt(BitWidth, ArrayRef<uint64_t>(Words));
      Str = Str.substr(Consumed);
      *this = Str;
      return false;
    }
  }
#endif

  APInt RadixAP, CharAP; // unused unless !IsPowerOf2Radix
  if (!IsPowerOf2Radix) {
    // These must have the same bit-width as Result.
    RadixAP = APInt(BitWidth, Radix);
    CharAP = APInt(BitWidth, 0);
  }

  // Parse all the bytes of the string given this radix.
  Result = 0;
  while (!Str.empty()) {
    unsigned CharVal;
    if (Str[0] >= '0' && Str[0] <= '9')
      CharVal = Str[0]-'0';
    else if (Str[0] >= 'a' && Str[0] <= 'z')
      CharVal = Str[0]-'a'+10;
    else if (Str[0] >= 'A' && Str[0] <= 'Z')
      CharVal = Str[0]-'A'+10;
    else
      break;

    // If the parsed value is larger than the integer radix, the string is
    // invalid.
    if (CharVal >= Radix)
      break;

    // Add in this character.
    if (IsPowerOf2Radix) {
      Result <<= Log2Radix;
      Result |= CharVal;
    } else {
      Result *= RadixAP;
      CharAP = CharVal;
      Result += CharAP;
    }

    Str = Str.substr(1);
  }

  // We consider the operation a failure if no characters were consumed
  // successfully.
  if (size() == Str.size())
    return true;

  *this = Str;
  return false;
}

bool StringRef::getAsInteger(unsigned Radix, APInt &Result) const {
  StringRef Str = *this;
  if (Str.consumeInteger(Radix, Result))
    return true;

  // For getAsInteger, we require the whole string to be consumed or else we
  // consider it a failure.
  return !Str.empty();
}

bool StringRef::getAsDouble(double &Result, bool AllowInexact) const {
#if defined(LLVM_RUST_STRINGREF)
  double Fast;
  if (llvm_stringref_get_as_double_fast(data(), size(), &Fast)) {
    Result = Fast;
    return false;
  }
#endif
  APFloat F(0.0);
  auto StatusOrErr = F.convertFromString(*this, APFloat::rmNearestTiesToEven);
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

// Implementation of StringRef hashing.
hash_code llvm::hash_value(StringRef S) { return hash_combine_range(S); }

unsigned DenseMapInfo<StringRef, void>::getHashValue(StringRef Val) {
  return (unsigned)(hash_value(Val));
}
