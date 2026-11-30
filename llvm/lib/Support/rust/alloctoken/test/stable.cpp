//===-- stable.cpp - Golden tests for Rust AllocToken ------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/AllocToken.h"

#include <cstdio>

using namespace llvm;

int main() {
  if (getAllocTokenModeFromString("increment") != AllocTokenMode::Increment ||
      getAllocTokenModeFromString("random") != AllocTokenMode::Random ||
      getAllocTokenModeFromString("typehash") != AllocTokenMode::TypeHash ||
      getAllocTokenModeFromString("typehashpointersplit") !=
          AllocTokenMode::TypeHashPointerSplit ||
      getAllocTokenModeFromString("default") != DefaultAllocTokenMode ||
      getAllocTokenModeFromString("bogus").has_value())
    return 1;
  if (getAllocTokenModeAsString(AllocTokenMode::TypeHash) != "typehash")
    return 1;
  AllocTokenMetadata Metadata;
  Metadata.TypeName = "llvm::Type";
  Metadata.ContainsPointer = false;
  auto A = getAllocToken(AllocTokenMode::TypeHash, Metadata, 1000);
  auto B = getAllocToken(AllocTokenMode::TypeHash, Metadata, 1000);
  if (!A || A != B || *A >= 1000)
    return 1;
  Metadata.ContainsPointer = true;
  auto C = getAllocToken(AllocTokenMode::TypeHashPointerSplit, Metadata, 1000);
  if (!C || *C < 500 || *C >= 1000)
    return 1;
  if (getAllocToken(AllocTokenMode::Increment, Metadata, 1000))
    return 1;
  std::printf("stable OK\n");
  return 0;
}
