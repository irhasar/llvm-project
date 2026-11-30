//===-- reference.cpp - C++ StringExtras reference ---------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <string>

using namespace llvm;

namespace stringextras_test {

std::string referenceSnake(StringRef input) {
  if (input.empty())
    return "";

  std::string snakeCase;
  snakeCase.reserve(input.size());
  // LLVM's C-locale helpers are defined for every char value; <cctype> is not
  // defined for negative values other than EOF on signed-char targets.
  auto check = [&input](size_t j, function_ref<bool(char)> predicate) {
    return j < input.size() && predicate(input[j]);
  };
  for (size_t i = 0; i < input.size(); ++i) {
    snakeCase.push_back(toLower(input[i]));
    if (check(i, isUpper) && check(i + 1, isUpper) && check(i + 2, isLower))
      snakeCase.push_back('_');
    if ((check(i, isLower) || check(i, isDigit)) && check(i + 1, isUpper))
      snakeCase.push_back('_');
  }
  return snakeCase;
}

std::string shippedSnake(StringRef input) {
  if (input.empty())
    return "";

  std::string snakeCase;
  snakeCase.reserve(input.size());
  auto check = [&input](size_t j, int (*predicate)(int)) {
    return j < input.size() && predicate(input[j]);
  };
  for (size_t i = 0; i < input.size(); ++i) {
    snakeCase.push_back(std::tolower(input[i]));
    if (check(i, std::isupper) && check(i + 1, std::isupper) &&
        check(i + 2, std::islower))
      snakeCase.push_back('_');
    if ((check(i, std::islower) || check(i, std::isdigit)) &&
        check(i + 1, std::isupper))
      snakeCase.push_back('_');
  }
  return snakeCase;
}

std::string shippedCamel(StringRef input, bool capitalizeFirst) {
  if (input.empty())
    return "";

  std::string output;
  output.reserve(input.size());
  if (capitalizeFirst && std::islower(input.front()))
    output.push_back(toUpper(input.front()));
  else
    output.push_back(input.front());
  for (size_t pos = 1, e = input.size(); pos < e; ++pos) {
    if (input[pos] == '_' && pos != (e - 1) && std::islower(input[pos + 1]))
      output.push_back(toUpper(input[++pos]));
    else
      output.push_back(input[pos]);
  }
  return output;
}

std::string referenceCamel(StringRef input, bool capitalizeFirst) {
  if (input.empty())
    return "";

  std::string output;
  output.reserve(input.size());

  if (capitalizeFirst && isLower(input.front()))
    output.push_back(toUpper(input.front()));
  else
    output.push_back(input.front());

  for (size_t pos = 1, e = input.size(); pos < e; ++pos) {
    if (input[pos] == '_' && pos != (e - 1) && isLower(input[pos + 1]))
      output.push_back(toUpper(input[++pos]));
    else
      output.push_back(input[pos]);
  }
  return output;
}

void referenceEscaped(StringRef input, raw_ostream &Out) {
  for (unsigned char C : input) {
    if (C == '\\')
      Out << '\\' << C;
    else if (isPrint(C) && C != '"')
      Out << C;
    else
      Out << '\\' << hexdigit(C >> 4) << hexdigit(C & 0x0F);
  }
}

void referenceHtml(StringRef input, raw_ostream &Out) {
  for (char C : input) {
    if (C == '&')
      Out << "&amp;";
    else if (C == '<')
      Out << "&lt;";
    else if (C == '>')
      Out << "&gt;";
    else if (C == '"')
      Out << "&quot;";
    else if (C == '\'')
      Out << "&apos;";
    else
      Out << C;
  }
}

void referenceLower(StringRef input, raw_ostream &Out) {
  for (const char C : input)
    Out << toLower(C);
}

void referencePercent(StringRef input, raw_ostream &Out) {
  for (unsigned char C : input) {
    if (isAlnum(C) || StringRef("-_.~").contains(C))
      Out << C;
    else
      Out << '%' << hexdigit(C >> 4) << hexdigit(C & 0x0F);
  }
}

std::pair<StringRef, StringRef> referenceGetToken(StringRef Source,
                                                  StringRef Delimiters) {
  StringRef::size_type Start = Source.find_first_not_of(Delimiters);
  StringRef::size_type End = Source.find_first_of(Delimiters, Start);
  return {Source.slice(Start, End), Source.substr(End)};
}

void referenceSplit(StringRef Source, SmallVectorImpl<StringRef> &OutFragments,
                    StringRef Delimiters) {
  std::pair<StringRef, StringRef> S = referenceGetToken(Source, Delimiters);
  while (!S.first.empty()) {
    OutFragments.push_back(S.first);
    S = referenceGetToken(S.second, Delimiters);
  }
}

} // namespace stringextras_test
