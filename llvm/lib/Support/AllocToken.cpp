//===- AllocToken.cpp - Allocation Token Calculation ----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Definition of AllocToken modes and shared calculation of stateless token IDs.
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/AllocToken.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/SipHash.h"

using namespace llvm;

#if defined(LLVM_RUST_ALLOCTOKEN) && (defined(__GNUC__) || defined(__clang__))
// A debug-assertion Rust archive can retain core's panic routines, which
// reference this personality symbol even though panic=abort never unwinds
// through it. Keep a weak provider in this object so an allocation-token-only
// link succeeds; a real Rust runtime still wins over the weak definition.
extern "C" __attribute__((weak)) void rust_eh_personality() {}
#endif

#ifdef LLVM_RUST_ALLOCTOKEN
extern "C" int32_t llvm_alloctoken_mode_from_string(const uint8_t *Name,
                                                    size_t Len);
extern "C" uint8_t llvm_alloctoken_mode_as_string(uint32_t Mode,
                                                  const uint8_t **Name,
                                                  size_t *Len);
extern "C" uint8_t llvm_alloctoken_get(uint32_t Mode, const uint8_t *Name,
                                       size_t Len, uint8_t ContainsPointer,
                                       uint64_t MaxTokens, uint64_t *Out);
#endif

std::optional<AllocTokenMode>
llvm::getAllocTokenModeFromString(StringRef Name) {
#ifdef LLVM_RUST_ALLOCTOKEN
  int32_t Mode = llvm_alloctoken_mode_from_string(
      reinterpret_cast<const uint8_t *>(Name.data()), Name.size());
  if (Mode < 0)
    return std::nullopt;
  return static_cast<AllocTokenMode>(Mode);
#else
  return StringSwitch<std::optional<AllocTokenMode>>(Name)
      .Case("increment", AllocTokenMode::Increment)
      .Case("random", AllocTokenMode::Random)
      .Case("typehash", AllocTokenMode::TypeHash)
      .Case("typehashpointersplit", AllocTokenMode::TypeHashPointerSplit)
      .Case("default", DefaultAllocTokenMode)
      .Default(std::nullopt);
#endif
}

StringRef llvm::getAllocTokenModeAsString(AllocTokenMode Mode) {
#ifdef LLVM_RUST_ALLOCTOKEN
  const uint8_t *Name = nullptr;
  size_t Len = 0;
  if (!llvm_alloctoken_mode_as_string(static_cast<uint32_t>(Mode), &Name, &Len))
    llvm_unreachable("Unknown AllocTokenMode");
  return StringRef(reinterpret_cast<const char *>(Name), Len);
#else
  switch (Mode) {
  case AllocTokenMode::Increment:
    return "increment";
  case AllocTokenMode::Random:
    return "random";
  case AllocTokenMode::TypeHash:
    return "typehash";
  case AllocTokenMode::TypeHashPointerSplit:
    return "typehashpointersplit";
  }
  llvm_unreachable("Unknown AllocTokenMode");
#endif
}

#ifndef LLVM_RUST_ALLOCTOKEN
static uint64_t getStableHash(const AllocTokenMetadata &Metadata,
                              uint64_t MaxTokens) {
  return getStableSipHash(Metadata.TypeName) % MaxTokens;
}
#endif

std::optional<uint64_t> llvm::getAllocToken(AllocTokenMode Mode,
                                            const AllocTokenMetadata &Metadata,
                                            uint64_t MaxTokens) {
  assert(MaxTokens && "Must provide non-zero max tokens");

#ifdef LLVM_RUST_ALLOCTOKEN
  uint64_t Token = 0;
  if (!llvm_alloctoken_get(static_cast<uint32_t>(Mode),
                           reinterpret_cast<const uint8_t *>(
                               Metadata.TypeName.data()),
                           Metadata.TypeName.size(),
                           Metadata.ContainsPointer ? 1 : 0, MaxTokens,
                           &Token))
    return std::nullopt;
  return Token;
#else
  switch (Mode) {
  case AllocTokenMode::Increment:
  case AllocTokenMode::Random:
    // Stateful modes cannot be implemented as a pure function.
    return std::nullopt;

  case AllocTokenMode::TypeHash:
    return getStableHash(Metadata, MaxTokens);

  case AllocTokenMode::TypeHashPointerSplit: {
    if (MaxTokens == 1)
      return 0;
    const uint64_t HalfTokens = MaxTokens / 2;
    uint64_t Hash = getStableHash(Metadata, HalfTokens);
    if (Metadata.ContainsPointer)
      Hash += HalfTokens;
    return Hash;
  }
  }

  llvm_unreachable("");
#endif
}
