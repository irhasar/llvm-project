//===-- stable.cpp - signed division magic golden vectors --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/APInt.h"
#include "llvm/Support/DivisionByConstantInfo.h"

#include <cstdio>

using namespace llvm;

int main() {
  bool OK = true;
  {
    auto Info = SignedDivisionByConstantInfo::get(APInt(32, 3));
    OK &= Info.Magic == APInt(32, 0x55555556) && Info.ShiftAmount == 0;
  }
  {
    auto Info = SignedDivisionByConstantInfo::get(APInt(32, 7));
    OK &= Info.Magic == APInt(32, 0x92492493) && Info.ShiftAmount == 2;
  }
  {
    auto Info = SignedDivisionByConstantInfo::get(APInt(64, 3));
    OK &= Info.Magic == APInt(64, 0x5555555555555556ULL) &&
          Info.ShiftAmount == 0;
  }
  {
    auto Info = UnsignedDivisionByConstantInfo::get(APInt(32, 3));
    OK &= Info.Magic == APInt(32, 0xAAAAAAAB) && Info.PostShift == 1 &&
          !Info.IsAdd && !Info.Widen;
  }
  {
    auto Info = UnsignedDivisionByConstantInfo::get(APInt(32, 7));
    OK &= Info.Magic == APInt(32, 0x24924925) && Info.PostShift == 2 &&
          Info.IsAdd && !Info.Widen;
  }
  {
    auto Info = UnsignedDivisionByConstantInfo::get(APInt(32, 7), 0, true, true);
    OK &= Info.Magic.getBitWidth() == 64 && Info.Widen && !Info.IsAdd &&
          Info.PostShift == 0;
  }
  std::puts(OK ? "stable OK" : "stable FAILED");
  return OK ? 0 : 1;
}
