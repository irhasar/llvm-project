//===-- stable.cpp - Golden tests for Rust line_iterator --------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/LineIterator.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace llvm;

namespace {

std::vector<std::string> lines(const std::string &Data, bool SkipBlanks = true,
                               char CommentMarker = '\0') {
  std::string Buffer = Data;
  Buffer.push_back('\0');
  MemoryBufferRef Ref(StringRef(Buffer.data(), Buffer.size() - 1), "test");
  std::vector<std::string> Out;
  for (line_iterator It(Ref, SkipBlanks, CommentMarker); !It.is_at_eof(); ++It)
    Out.emplace_back(*It);
  return Out;
}

bool check(const std::string &Data, std::vector<std::string> Expected,
           bool SkipBlanks = true, char CommentMarker = '\0') {
  auto Actual = lines(Data, SkipBlanks, CommentMarker);
  if (Actual != Expected) {
    std::fprintf(stderr, "line mismatch for %zu bytes\n", Data.size());
    return false;
  }
  return true;
}

} // namespace

int main() {
  if (!check("", {}) || !check("\n", {}) || !check("a\nb\n", {"a", "b"}) ||
      !check("a\r\nb\r\n", {"a", "b"}) || !check("a\n\nb\n", {"a", "b"}) ||
      !check("\n\na\n", {"a"}) ||
      !check("a\n\nb\n", {"a", "", "b"}, false) ||
      !check("#x\ny\n#z\nw\n", {"y", "w"}, true, '#') ||
      !check(" a\rb\nc", {" a\rb", "c"}) ||
      !check(std::string(1000, 'x') + "\n" + std::string(1000, 'y'),
             {std::string(1000, 'x'), std::string(1000, 'y')}))
    return 1;
  std::printf("stable OK\n");
  return 0;
}
