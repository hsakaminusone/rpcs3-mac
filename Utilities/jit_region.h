#pragma once

#include "util/types.hpp"

// One MAP_JIT reservation for every JIT allocation in the process (C7-1).
//
// A hardened runtime with the JIT entitlement allows only one MAP_JIT region.
// The asmjit runtime and every LLVM module therefore take their blocks from
// this loader instead of reserving a region of their own.  Blocks are handed
// back to the loader on module unload and reused in place.
namespace jit_region
{
	// The asmjit runtime needs 1 GiB of code and 1 GiB of data, at a fixed
	// offset of 0x40000000 between the two.
	inline constexpr usz runtime_bytes = 0x8000'0000;

	// Global runtime for small one-off helpers.
	inline constexpr usz global_runtime_bytes = 16 * 1024 * 1024;

	// One LLVM module: 256 MiB of code, 256 MiB of data and a gap that keeps
	// two live modules from sharing an address range.
	inline constexpr usz module_block_bytes = 0x3000'0000;
	inline constexpr usz module_block_count = 32;

	inline constexpr usz block_alignment = 0x10000;

	// Reserve a block of `size` bytes from the one shared region.  Returns null
	// when the region has no room left.  The block is not committed; the caller
	// commits the pages it uses with its own protection.  Pages already
	// published as writable and executable stay published on reuse; the
	// commit helper handles a range that mixes published and reserved pages.
	u8* reserve_block(usz size, usz alignment = block_alignment);

	// Return a block to the free list.  The caller has stopped using it; the
	// next owner commits the pages it needs before writing to them.
	void release_block(u8* base, usz size);

	// Diagnostics and tests.
	usz reserved_bytes();
	usz used_bytes();
	u32 reservation_count();
	u8* base();
}
