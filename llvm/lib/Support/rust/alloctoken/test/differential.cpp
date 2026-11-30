//===-- differential.cpp - AllocToken Rust vs C++ ---------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/AllocToken.h"
#include "llvm/Support/SipHash.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using namespace llvm;

namespace {

uint64_t referenceHash(const AllocTokenMetadata &Metadata, uint64_t MaxTokens) {
  return getStableSipHash(Metadata.TypeName) % MaxTokens;
}

std::optional<uint64_t>
referenceToken(AllocTokenMode Mode, const AllocTokenMetadata &Metadata,
               uint64_t MaxTokens) {
  switch (Mode) {
  case AllocTokenMode::Increment:
  case AllocTokenMode::Random:
    return std::nullopt;
  case AllocTokenMode::TypeHash:
    return referenceHash(Metadata, MaxTokens);
  case AllocTokenMode::TypeHashPointerSplit: {
    if (MaxTokens == 1)
      return 0;
    const uint64_t HalfTokens = MaxTokens / 2;
    uint64_t Hash = referenceHash(Metadata, HalfTokens);
    if (Metadata.ContainsPointer)
      Hash += HalfTokens;
    return Hash;
  }
  }
  return std::nullopt;
}

bool check(const std::string &Name, bool ContainsPointer, uint64_t MaxTokens) {
  AllocTokenMetadata Metadata;
  Metadata.TypeName = Name;
  Metadata.ContainsPointer = ContainsPointer;
  for (AllocTokenMode Mode :
       {AllocTokenMode::Increment, AllocTokenMode::Random,
        AllocTokenMode::TypeHash, AllocTokenMode::TypeHashPointerSplit}) {
    if (referenceToken(Mode, Metadata, MaxTokens) !=
        getAllocToken(Mode, Metadata, MaxTokens)) {
      std::fprintf(stderr, "token mismatch for %s max=%llu\n", Name.c_str(),
                   static_cast<unsigned long long>(MaxTokens));
      return false;
    }
  }
  return true;
}

void benchmark() {
  std::vector<std::string> Names;
  for (unsigned I = 0; I != 1024; ++I)
    Names.push_back("llvm::Type" + std::to_string(I) + "::Impl");
  AllocTokenMetadata Metadata;
  volatile uint64_t Sink = 0;
  constexpr int Rounds = 2000;
  auto Run = [&](auto Fn) {
    auto Start = std::chrono::steady_clock::now();
    for (int R = 0; R != Rounds; ++R)
      for (const std::string &Name : Names) {
        Metadata.TypeName = Name;
        Metadata.ContainsPointer = (Name.size() & 1) != 0;
        Sink += Fn(AllocTokenMode::TypeHashPointerSplit, Metadata, 4096)
                    .value_or(0);
      }
    auto End = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(End - Start).count();
  };
  double Cpp = std::min(Run(referenceToken), Run(referenceToken));
  double Rust = std::min(Run(getAllocToken), Run(getAllocToken));
  double Ops = static_cast<double>(Rounds) * Names.size();
  std::printf("benchmark alloc_token: c++ %.2f ns rust %.2f ns speedup %.2fx\n",
              Cpp / Ops, Rust / Ops, Cpp / Rust);
}

} // namespace

int main() {
  const char *Names[] = {"", "i8", "llvm::Type", "llvm::FunctionType",
                         "std::vector<llvm::Value *>",
                         "llvm::detail::DenseMapPair<unsigned, Foo>"};
  const uint64_t Maxima[] = {1, 2, 3, 7, 16, 1000, 4096, ~0ULL};
  size_t Checks = 0;
  for (const char *Name : Names)
    for (bool ContainsPointer : {false, true})
      for (uint64_t MaxTokens : Maxima) {
        if (!check(Name, ContainsPointer, MaxTokens))
          return 1;
        Checks += 4;
      }
  if (getAllocTokenModeFromString("typehash") != AllocTokenMode::TypeHash ||
      getAllocTokenModeFromString("default") != DefaultAllocTokenMode ||
      getAllocTokenModeFromString("bogus").has_value() ||
      getAllocTokenModeAsString(AllocTokenMode::TypeHashPointerSplit) !=
          "typehashpointersplit")
    return 1;
  uint64_t State = 0x9e3779b97f4a7c15ULL;
  for (int I = 0; I != 20000; ++I) {
    State = State * 6364136223846793005ULL + 1442695040888963407ULL;
    std::string Name = "T" + std::to_string(State);
    for (uint64_t MaxTokens : {2ULL, 17ULL, 4096ULL}) {
      if (!check(Name, (State & 1) != 0, MaxTokens))
        return 1;
      Checks += 4;
    }
  }
  std::printf("corpus: %zu checks, 0 mismatches\n", Checks);
  benchmark();
  std::printf("OK: Rust AllocToken matches C++\n");
}
