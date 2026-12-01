//===-- stable.cpp - StringRef case conversion golden test ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringRef.h"
#include <cstdio>
#include <string>

using namespace llvm;

static bool check(StringRef Input, StringRef Lower, StringRef Upper) {
  if (Input.lower() != Lower || Input.upper() != Upper) {
    std::printf("FAIL: input size %zu\n", Input.size());
    return false;
  }
  return true;
}

int main() {
  bool OK = true;
  OK &= check("", "", "");
  OK &= check("Hello, World! 123 {abcXYZ}", "hello, world! 123 {abcxyz}",
              "HELLO, WORLD! 123 {ABCXYZ}");
  OK &= check("ABC", "abc", "ABC");
  OK &= check("abc", "abc", "ABC");
  OK &= check("@[`{", "@[`{", "@[`{");
  OK &= check(StringRef("\0A\0z\0", 5), StringRef("\0a\0z\0", 5),
              StringRef("\0A\0Z\0", 5));
  OK &= StringRef("abc ,;xyz").find_first_of(" ,;") == 3;
  OK &= StringRef("abc ,;xyz").find_first_of(" ,;", 4) == 4;
  OK &= StringRef("abc ,;xyz").find_first_of("z") == 8;
  OK &= StringRef("abc").find_first_of(" ,;") == StringRef::npos;
  OK &= StringRef("abc").find_first_of("") == StringRef::npos;
  OK &= StringRef("  abc  ").find_first_not_of(' ') == 2;
  OK &= StringRef("  abc  ").find_first_not_of(" ") == 2;
  OK &= StringRef("  abc  ").find_last_not_of(' ') == 4;
  OK &= StringRef("  abc  ").find_last_not_of(" ") == 4;
  OK &= StringRef("  abc  ").find_last_of(' ') == 6;
  OK &= StringRef("  abc  ").find_last_of(" ") == 6;
  OK &= StringRef("  abc  ").find_last_of(" ", 4) == 1;
  OK &= StringRef("  abc  ").find_last_not_of(" ", 4) == 3;
  OK &= StringRef("    ").find_first_not_of(" ") == StringRef::npos;
  OK &= StringRef("    ").find_last_not_of(" ") == StringRef::npos;
  OK &= StringRef("abc").find_first_not_of("") == 0;
  OK &= StringRef("abc").find_last_not_of("") == 2;
  OK &= StringRef("abc").find_last_of("") == StringRef::npos;
  OK &= StringRef("").edit_distance("abc") == 3;
  OK &= StringRef("kitten").edit_distance("sitting") == 3;
  OK &= StringRef("abc").edit_distance("adc", false) == 2;
  OK &= StringRef("ABC").edit_distance_insensitive("abc") == 0;
  OK &= StringRef("abc").edit_distance("axy", true, 1) == 2;
  OK &= StringRef("abc").edit_distance("abc") == 0;
  OK &= StringRef(std::string(65, 'a')).edit_distance(std::string(65, 'b')) ==
        65;
  OK &= StringRef(std::string(65, 'a')).edit_distance(
             std::string(65, 'b'), false) == 130;
  OK &= StringRef("abcabc").find("bc") == 1;
  OK &= StringRef("abcabc").find("bc", 2) == 4;
  OK &= StringRef("abc").find("") == 0;
  OK &= StringRef("abc").find("", 3) == 3;
  OK &= StringRef("abc").find("", 4) == StringRef::npos;
  OK &= StringRef("abc").find("z") == StringRef::npos;
  OK &= StringRef(std::string(64, 'a') + "zq").find("zq") == 64;
  OK &= StringRef("AbC").find_insensitive('a') == 0;
  OK &= StringRef("AbC").find_insensitive('z') == StringRef::npos;
  OK &= StringRef("AbC").find_insensitive("bc", 1) == 1;
  OK &= StringRef("AbC").find_insensitive("zz") == StringRef::npos;
  OK &= StringRef("AbC").find_insensitive("", 4) == 4;
  OK &= StringRef("AbC").rfind_insensitive('b') == 1;
  OK &= StringRef("AbC").rfind_insensitive("BC") == 1;
  OK &= StringRef("AbC").rfind_insensitive("zz") == StringRef::npos;
  OK &= StringRef("AbC").rfind_insensitive("") == 3;
  OK &= StringRef("AbC").compare_insensitive("aBc") == 0;
  OK &= StringRef("abc").compare_insensitive("abd") == -1;
  OK &= StringRef("abd").compare_insensitive("abc") == 1;
  OK &= StringRef("ab").compare_insensitive("ABC") == -1;
  OK &= StringRef("abc").compare_insensitive("AB") == 1;
  OK &= StringRef("AbC").starts_with_insensitive("aB");
  OK &= !StringRef("AbC").starts_with_insensitive("aBd");
  OK &= StringRef("AbC").ends_with_insensitive("bC");
  OK &= !StringRef("AbC").ends_with_insensitive("bD");
  OK &= StringRef("AbC").starts_with_insensitive("");
  OK &= StringRef("AbC").ends_with_insensitive("");
  OK &= StringRef("abcabc").rfind("bc") == 4;
  OK &= StringRef("abcabc").rfind("abc") == 3;
  OK &= StringRef("abcabc").rfind("") == 6;
  OK &= StringRef("abcabc").rfind("z") == StringRef::npos;
  OK &= StringRef("abcabc").rfind("abcd") == StringRef::npos;
  OK &= StringRef("abc10").compare_numeric("abc2") > 0;
  OK &= StringRef("abc2").compare_numeric("abc10") < 0;
  OK &= StringRef("abc10").compare_numeric("abc10") == 0;
  OK &= StringRef("a999").compare_numeric("a1000") < 0;
  OK &= StringRef("a1").compare_numeric("a1b") < 0;
  OK &= StringRef("a01").compare_numeric("a1") > 0;
  OK &= StringRef("ababab").count("ab") == 3;
  OK &= StringRef("aaaa").count("aa") == 2;
  OK &= StringRef("abc").count("") == 0;
  OK &= StringRef("abc").count("z") == 0;
  OK &= StringRef("abc").count("abcd") == 0;
  {
    unsigned long long U = 0;
    OK &= !getAsUnsignedInteger("0x2a", 0, U) && U == 42;
    OK &= getAsUnsignedInteger("42x", 10, U);
    StringRef Rest("42x");
    OK &= !consumeUnsignedInteger(Rest, 10, U) && U == 42 && Rest == "x";
    long long I = 0;
    OK &= !getAsSignedInteger("-42", 10, I) && I == -42;
    StringRef Prefix("0b101");
    OK &= getAutoSenseRadix(Prefix) == 2 && Prefix == "101";
  }
  if (!OK)
    return 1;
  std::printf("stable OK\n");
  return 0;
}
