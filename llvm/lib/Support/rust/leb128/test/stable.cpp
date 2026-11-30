//===-- stable.cpp - Golden tests for Rust LEB128 sizes ---------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/LEB128.h"

#include <cstdio>

using namespace llvm;

int main() {
  if (getULEB128Size(0) != 1 || getULEB128Size(0x7f) != 1 ||
      getULEB128Size(0x80) != 2 || getULEB128Size(0x3fff) != 2 ||
      getULEB128Size(0x4000) != 3 || getULEB128Size(~0ULL) != 10)
    return 1;
  if (getSLEB128Size(0) != 1 || getSLEB128Size(63) != 1 ||
      getSLEB128Size(64) != 2 || getSLEB128Size(-64) != 1 ||
      getSLEB128Size(-65) != 2 || getSLEB128Size(INT64_MIN) != 10 ||
      getSLEB128Size(INT64_MAX) != 10)
    return 1;
  std::printf("stable OK\n");
  return 0;
}
