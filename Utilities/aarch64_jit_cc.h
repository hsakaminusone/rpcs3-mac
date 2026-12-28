#pragma once

// One definition of the AArch64 JIT calling convention and its register map.
// LLVM's preserve_none fits this kind of block code: tail calls are real
// branches, and a callee that calls C++ saves X29/X30 itself.
//
// The first nine integer arguments are X20..X28; later arguments use X0..X7.
// The return value is in X0.  x86-64 keeps LLVM's ghccc.
//
// Hand-written gateways, trampolines and stubs must use these names, not raw
// x19..x28.  The old ghccc map started at X19 and had no preserved link
// register.

#if defined(ARCH_ARM64)
#include <asmjit/a64.h>
#endif

#ifdef LLVM_AVAILABLE
#include "llvm/IR/CallingConv.h"
#endif

namespace aarch64_jit_cc
{
#if defined(ARCH_ARM64)
	// Argument slots 0..8.  Slot 9 and later use the C ABI X0..X7.
	inline constexpr auto arg0 = asmjit::a64::x20;
	inline constexpr auto arg1 = asmjit::a64::x21;
	inline constexpr auto arg2 = asmjit::a64::x22;
	inline constexpr auto arg3 = asmjit::a64::x23;
	inline constexpr auto arg4 = asmjit::a64::x24;
	inline constexpr auto arg5 = asmjit::a64::x25;
	inline constexpr auto arg6 = asmjit::a64::x26;
	inline constexpr auto arg7 = asmjit::a64::x27;
	inline constexpr auto arg8 = asmjit::a64::x28;

	// SPU block arguments.
	inline constexpr auto spu_thread = arg0;
	inline constexpr auto spu_ls = arg1;
	inline constexpr auto spu_pc = arg2;
	inline constexpr auto spu_first_vector = arg3;

	// PPU block arguments.
	inline constexpr auto ppu_exec = arg0;
	inline constexpr auto ppu_thread = arg1;
	inline constexpr auto ppu_seg0 = arg2;
	inline constexpr auto ppu_base = arg3;
	inline constexpr auto ppu_gpr0 = arg4;
	inline constexpr auto ppu_gpr1 = arg5;
	inline constexpr auto ppu_gpr2 = arg6;
#endif

#ifdef LLVM_AVAILABLE
#if defined(ARCH_ARM64)
	inline constexpr llvm::CallingConv::ID llvm_convention = llvm::CallingConv::PreserveNone;
#else
	inline constexpr llvm::CallingConv::ID llvm_convention = llvm::CallingConv::GHC;
#endif
#endif
}
