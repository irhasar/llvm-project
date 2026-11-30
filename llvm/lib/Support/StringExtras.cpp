//===-- StringExtras.cpp - Implement the StringExtras header --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the StringExtras.h header
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/raw_ostream.h"
#include <cctype>

using namespace llvm;

#if defined(LLVM_RUST_STRINGEXTRAS)
extern "C" size_t llvm_stringextras_print_escaped(const uint8_t *Src,
                                                  size_t SrcLen,
                                                  uint8_t *Dst);
extern "C" size_t llvm_stringextras_print_html(const uint8_t *Src,
                                               size_t SrcLen, uint8_t *Dst);
extern "C" size_t llvm_stringextras_print_lower(const uint8_t *Src,
                                                size_t SrcLen, uint8_t *Dst);
extern "C" size_t llvm_stringextras_print_percent(const uint8_t *Src,
                                                  size_t SrcLen,
                                                  uint8_t *Dst);
extern "C" void llvm_stringextras_get_token(const uint8_t *Src, size_t SrcLen,
                                            const uint8_t *Delims,
                                            size_t DelimsLen,
                                            size_t *TokenStart,
                                            size_t *TokenLen,
                                            size_t *TailStart);
extern "C" size_t llvm_stringextras_split(const uint8_t *Src, size_t SrcLen,
                                          const uint8_t *Delims,
                                          size_t DelimsLen, size_t *Out,
                                          size_t OutCap);

#if defined(__GNUC__) || defined(__clang__)
// Rust core can reference this personality symbol even with panic=abort.
// Define it in the printer object too, so a printer-only consumer does not
// depend on the case-conversion object being pulled out of the archive.
extern "C" __attribute__((weak)) void rust_eh_personality() {}
#endif

namespace {
template <size_t Expansion>
void writeRustPrint(StringRef S, raw_ostream &Out,
                    size_t (*Print)(const uint8_t *, size_t, uint8_t *)) {
  constexpr size_t ChunkSize = 4096;
  SmallVector<char, 256> Buffer;
  for (size_t Offset = 0; Offset != S.size();) {
    size_t N = S.size() - Offset;
    if (N > ChunkSize)
      N = ChunkSize;
    Buffer.resize_for_overwrite(N * Expansion);
    size_t Len = Print(reinterpret_cast<const uint8_t *>(S.data() + Offset), N,
                       reinterpret_cast<uint8_t *>(Buffer.data()));
    if (Len)
      Out.write(Buffer.data(), Len);
    Offset += N;
  }
}
} // namespace
#endif

/// getToken - This function extracts one token from source, ignoring any
/// leading characters that appear in the Delimiters string, and ending the
/// token at any of the characters that appear in the Delimiters string.  If
/// there are no tokens in the source string, an empty string is returned.
/// The function returns a pair containing the extracted token and the
/// remaining tail string.
std::pair<StringRef, StringRef> llvm::getToken(StringRef Source,
                                               StringRef Delimiters) {
#if defined(LLVM_RUST_STRINGEXTRAS)
  size_t Start, Len, Tail;
  llvm_stringextras_get_token(
      reinterpret_cast<const uint8_t *>(Source.data()), Source.size(),
      reinterpret_cast<const uint8_t *>(Delimiters.data()), Delimiters.size(),
      &Start, &Len, &Tail);
  return {Source.substr(Start, Len), Source.substr(Tail)};
#else
  // Figure out where the token starts.
  StringRef::size_type Start = Source.find_first_not_of(Delimiters);

  // Find the next occurrence of the delimiter.
  StringRef::size_type End = Source.find_first_of(Delimiters, Start);

  return {Source.slice(Start, End), Source.substr(End)};
#endif
}

/// SplitString - Split up the specified string according to the specified
/// delimiters, appending the result fragments to the output list.
void llvm::SplitString(StringRef Source,
                       SmallVectorImpl<StringRef> &OutFragments,
                       StringRef Delimiters) {
#if defined(LLVM_RUST_STRINGEXTRAS)
  SmallVector<size_t, 64> Ranges;
  Ranges.resize_for_overwrite((Source.size() + 1) * 2);
  size_t Count = llvm_stringextras_split(
      reinterpret_cast<const uint8_t *>(Source.data()), Source.size(),
      reinterpret_cast<const uint8_t *>(Delimiters.data()), Delimiters.size(),
      Ranges.data(), Ranges.size());
  if (Count == size_t(-1)) {
    std::pair<StringRef, StringRef> S = getToken(Source, Delimiters);
    while (!S.first.empty()) {
      OutFragments.push_back(S.first);
      S = getToken(S.second, Delimiters);
    }
    return;
  }
  for (size_t I = 0; I != Count; ++I)
    OutFragments.push_back(
        StringRef(Source.data() + Ranges[2 * I], Ranges[2 * I + 1]));
#else
  std::pair<StringRef, StringRef> S = getToken(Source, Delimiters);
  while (!S.first.empty()) {
    OutFragments.push_back(S.first);
    S = getToken(S.second, Delimiters);
  }
#endif
}

void llvm::printEscapedString(StringRef Name, raw_ostream &Out) {
#if defined(LLVM_RUST_STRINGEXTRAS)
  writeRustPrint<3>(Name, Out, llvm_stringextras_print_escaped);
#else
  for (unsigned char C : Name) {
    if (C == '\\')
      Out << '\\' << C;
    else if (isPrint(C) && C != '"')
      Out << C;
    else
      Out << '\\' << hexdigit(C >> 4) << hexdigit(C & 0x0F);
  }
#endif
}

void llvm::printHTMLEscaped(StringRef String, raw_ostream &Out) {
#if defined(LLVM_RUST_STRINGEXTRAS)
  writeRustPrint<6>(String, Out, llvm_stringextras_print_html);
#else
  for (char C : String) {
    if (C == '&')
      Out << "&amp;";
    else if (C == '<')
      Out << "&lt;";
    else if (C == '>')
      Out << "&gt;";
    else if (C == '\"')
      Out << "&quot;";
    else if (C == '\'')
      Out << "&apos;";
    else
      Out << C;
  }
#endif
}

void llvm::printLowerCase(StringRef String, raw_ostream &Out) {
#if defined(LLVM_RUST_STRINGEXTRAS)
  writeRustPrint<1>(String, Out, llvm_stringextras_print_lower);
#else
  for (const char C : String)
    Out << toLower(C);
#endif
}

void llvm::printPercentEncoded(StringRef String, raw_ostream &Out) {
#if defined(LLVM_RUST_STRINGEXTRAS)
  writeRustPrint<3>(String, Out, llvm_stringextras_print_percent);
#else
  for (unsigned char C : String) {
    if (isAlnum(C) || StringRef("-_.~").contains(C))
      Out << C;
    else
      Out << '%' << hexdigit(C >> 4) << hexdigit(C & 0x0F);
  }
#endif
}

#if !defined(LLVM_RUST_STRINGEXTRAS)

std::string llvm::convertToSnakeFromCamelCase(StringRef input) {
  if (input.empty())
    return "";

  std::string snakeCase;
  snakeCase.reserve(input.size());
  auto check = [&input](size_t j, function_ref<bool(int)> predicate) {
    return j < input.size() && predicate(input[j]);
  };
  for (size_t i = 0; i < input.size(); ++i) {
    snakeCase.push_back(tolower(input[i]));
    // Handles "runs" of capitals, such as in OPName -> op_name.
    if (check(i, isupper) && check(i + 1, isupper) && check(i + 2, islower))
      snakeCase.push_back('_');
    if ((check(i, islower) || check(i, isdigit)) && check(i + 1, isupper))
      snakeCase.push_back('_');
  }
  return snakeCase;
}

std::string llvm::convertToCamelFromSnakeCase(StringRef input,
                                              bool capitalizeFirst) {
  if (input.empty())
    return "";

  std::string output;
  output.reserve(input.size());

  // Push the first character, capatilizing if necessary.
  if (capitalizeFirst && std::islower(input.front()))
    output.push_back(llvm::toUpper(input.front()));
  else
    output.push_back(input.front());

  // Walk the input converting any `*_[a-z]` snake case into `*[A-Z]` camelCase.
  for (size_t pos = 1, e = input.size(); pos < e; ++pos) {
    if (input[pos] == '_' && pos != (e - 1) && std::islower(input[pos + 1]))
      output.push_back(llvm::toUpper(input[++pos]));
    else
      output.push_back(input[pos]);
  }
  return output;
}

#endif
