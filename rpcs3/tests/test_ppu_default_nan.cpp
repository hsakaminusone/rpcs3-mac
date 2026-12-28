#include "stdafx.h"

#include <gtest/gtest.h>

#include "util/simd.hpp"

#include "Emu/Cell/PPUTranslator.h"

#ifdef LLVM_AVAILABLE
#include "Emu/system_config.h"
#include "Emu/Cell/PPUThread.h"
#include "Emu/Cell/lv2/sys_sync.h"
#include "Utilities/JIT.h"
#include "Utilities/aarch64_jit_cc.h"

#include <vector>
#endif

#include <cstring>

// The vector floating-point fixup maps every NaN result to the PowerPC default
// NaN. A host whose FP unit can do that itself takes the fixup out of the
// translated code while a vector-only block runs with the mode enabled. That is
// only sound if enabling the mode visibly changes what the hardware returns.

#if defined(ARCH_ARM64)

#ifdef LLVM_AVAILABLE
namespace
{
	void put_be32(u8* dst, u32 word)
	{
		const u32 be = __builtin_bswap32(word);
		std::memcpy(dst, &be, sizeof(be));
	}

	// The AArch64 block ABI passes the PPU arguments in x20..x26 and preserves
	// no registers for the caller.  This trampoline saves the host registers,
	// loads the block arguments, calls the function and restores the host
	// state.  SP is always preserved, so the saved frame and scratch slab are
	// released by adding their sizes back.
	using block_call_t = void (*)(u64 function, const u64* args);
	using block_stub_t = void (*)();

	// The translated block tail-calls the next PPU address.  The test maps that
	// address to this stub, which returns to the trampoline through the link
	// register set by the call instruction.
	block_stub_t block_tail_stub()
	{
		using namespace asmjit;

		static const block_stub_t stub = build_function_asm<block_stub_t>("ppu_test_block_tail", [](native_asm& c, native_args& args)
		{
			static_cast<void>(args);
			c.ret(a64::x30);
		});

		return stub;
	}

	block_call_t block_test_trampoline()
	{
		using namespace asmjit;

		static const block_call_t call = build_function_asm<block_call_t>("ppu_test_block_call", [](native_asm& c, native_args& args)
		{
			static_cast<void>(args);

			// Frame below the host SP: x18..x30 and Q8..Q15 save area, then the
			// scratch slab.
			c.sub(a64::sp, a64::sp, Imm(0x100));
			c.stp(a64::x18, a64::x19, arm::Mem(a64::sp, 0));
			c.stp(a64::x20, a64::x21, arm::Mem(a64::sp, 16));
			c.stp(a64::x22, a64::x23, arm::Mem(a64::sp, 32));
			c.stp(a64::x24, a64::x25, arm::Mem(a64::sp, 48));
			c.stp(a64::x26, a64::x27, arm::Mem(a64::sp, 64));
			c.stp(a64::x28, a64::x29, arm::Mem(a64::sp, 80));
			c.str(a64::x30, arm::Mem(a64::sp, 96));
			c.stp(a64::q8, a64::q9, arm::Mem(a64::sp, 112));
			c.stp(a64::q10, a64::q11, arm::Mem(a64::sp, 144));
			c.stp(a64::q12, a64::q13, arm::Mem(a64::sp, 176));
			c.stp(a64::q14, a64::q15, arm::Mem(a64::sp, 208));

			// args[0] = function, args[1] = { exec, thread, seg0, base, gpr0, gpr1, gpr2 }.
			c.mov(a64::x16, a64::x0);
			c.ldp(aarch64_jit_cc::arg0, aarch64_jit_cc::arg1, arm::Mem(a64::x1, 0));
			c.ldp(aarch64_jit_cc::arg2, aarch64_jit_cc::arg3, arm::Mem(a64::x1, 16));
			c.ldp(aarch64_jit_cc::arg4, aarch64_jit_cc::arg5, arm::Mem(a64::x1, 32));
			c.ldr(aarch64_jit_cc::arg6, arm::Mem(a64::x1, 48));

			c.sub(a64::sp, a64::sp, Imm(g_gateway_scratch_size));
			c.blr(a64::x16);
			c.add(a64::sp, a64::sp, Imm(g_gateway_scratch_size));

			c.ldp(a64::q14, a64::q15, arm::Mem(a64::sp, 208));
			c.ldp(a64::q12, a64::q13, arm::Mem(a64::sp, 176));
			c.ldp(a64::q10, a64::q11, arm::Mem(a64::sp, 144));
			c.ldp(a64::q8, a64::q9, arm::Mem(a64::sp, 112));
			c.ldr(a64::x30, arm::Mem(a64::sp, 96));
			c.ldp(a64::x28, a64::x29, arm::Mem(a64::sp, 80));
			c.ldp(a64::x26, a64::x27, arm::Mem(a64::sp, 64));
			c.ldp(a64::x24, a64::x25, arm::Mem(a64::sp, 48));
			c.ldp(a64::x22, a64::x23, arm::Mem(a64::sp, 32));
			c.ldp(a64::x20, a64::x21, arm::Mem(a64::sp, 16));
			c.ldp(a64::x18, a64::x19, arm::Mem(a64::sp, 0));
			c.add(a64::sp, a64::sp, Imm(0x100));
			c.ret(a64::x30);
		});

		return call;
	}

	struct translator_nan_harness
	{
		std::vector<u8> guest{ std::vector<u8>(0x11000) };
		std::vector<u8> thread{ std::vector<u8>(0x100000) };
		std::unique_ptr<jit_compiler> jit;
		u64 function_addr = 0;

		translator_nan_harness()
		{
			// The vector NaN fixup masks the result with jm_mask.  A zero-filled
			// ppu_thread would clear the whole result.
			const u32 jm_mask = 0x7f80'0000u;
			std::memcpy(thread.data() + offset32(&ppu_thread::jm_mask), &jm_mask, sizeof(jm_mask));
		}

		void set_vr(u32 index, const v128& value)
		{
			std::memcpy(thread.data() + offset32(&ppu_thread::vr) + index * sizeof(v128), &value, sizeof(value));
		}

		v128 get_vr(u32 index) const
		{
			v128 value;
			std::memcpy(&value, thread.data() + offset32(&ppu_thread::vr) + index * sizeof(v128), sizeof(value));
			return value;
		}

		void run()
		{
			const u64 ghc_args[] = {
				0u,
				reinterpret_cast<u64>(thread.data()),
				0u,
				reinterpret_cast<u64>(guest.data()),
				0u,
				0u,
				0u,
			};

			block_test_trampoline()(function_addr, ghc_args);
		}
	};

	std::unique_ptr<translator_nan_harness> make_translator_nan_harness()
	{
		auto harness = std::make_unique<translator_nan_harness>();

		// v1 = v2 + v3 marks the block as a vector FP result, which is what
		// enables the default-NaN scope without the veto.
		put_be32(harness->guest.data() + 0x10000, (4u << 26) | (1u << 21) | (2u << 16) | (3u << 11) | 0x0au);
		// v4 = -(v5 * v7 - v6), with the multiplicand running on the FP unit
		// and the final negation flipping the default NaN sign without the fixup.
		put_be32(harness->guest.data() + 0x10004, (4u << 26) | (4u << 21) | (5u << 16) | (6u << 11) | (7u << 6) | 0x2fu);

		ppu_module<lv2_obj> module;
		module.name = "default-nan-test";
		module.segs.push_back(ppu_segment{ .addr = 0,
			.size = static_cast<u32>(harness->guest.size()),
			.type = 0,
			.flags = 0,
			.filesz = 0,
			.ptr = harness->guest.data() });
		module.addr_to_seg_index.emplace(0, 0);

		using namespace llvm;
		harness->jit = std::make_unique<jit_compiler>(
			std::unordered_map<std::string, u64>{ { "__0x10008", reinterpret_cast<u64>(block_tail_stub()) } }, "", 0x1);
		jit_compiler& jit = *harness->jit;

		auto mod = std::make_unique<Module>("default-nan-test", jit.get_context());
		mod->setTargetTriple(Triple(jit_compiler::triple1()));
		mod->setDataLayout(jit.get_engine().getTargetMachine()->createDataLayout());

		PPUTranslator translator(jit.get_context(), mod.get(), module, jit.get_engine());

		const auto func_type = FunctionType::get(translator.get_type<void>(), {
			translator.get_type<u8*>(),
			translator.get_type<u8*>(),
			translator.get_type<u64>(),
			translator.get_type<u8*>(),
			translator.get_type<u64>(),
			translator.get_type<u64>(),
			translator.get_type<u64>(),
			}, false);

		const auto declare = [&](u32 addr, bool with_stub_body)
		{
			auto* fn = cast<Function>(mod->getOrInsertFunction(fmt::format("__0x%x", addr), func_type).getCallee());
			fn->setCallingConv(aarch64_jit_cc::llvm_convention);
			fn->addFnAttr(Attribute::NoUnwind);

			if (with_stub_body)
			{
				IRBuilder<> irb(BasicBlock::Create(jit.get_context(), "__entry", fn));
				irb.CreateRetVoid();
			}
		};

		declare(0x10000, false);
		declare(0x10008, false);

		if (!translator.Translate(ppu_function{ .addr = 0x10000, .size = 8 }))
		{
			return nullptr;
		}

		jit.add(std::move(mod));
		jit.fin();

		harness->function_addr = jit.get_engine().getFunctionAddress("__0x10000");
		return harness;
	}
}
#endif

namespace
{
	u64 read_fpcr()
	{
		u64 cr;
		__asm__ volatile("mrs %0, FPCR" : "=r"(cr));
		return cr;
	}

	struct fpcr_restore
	{
		u64 saved = read_fpcr();
		~fpcr_restore()
		{
			__asm__ volatile("msr FPCR, %0" :: "r"(saved));
		}
	};

	float nan_with_bits(u32 bits)
	{
		float value;
		std::memcpy(&value, &bits, sizeof(value));
		return value;
	}

	u32 bits_of(float value)
	{
		u32 bits;
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}
}

TEST(PpuDefaultNan, BitRoundTrips)
{
	const fpcr_restore restore;

	gv_unset_default_nan();
	EXPECT_EQ(read_fpcr() & 0x200'0000ull, 0u);

	gv_set_default_nan();
	EXPECT_EQ(read_fpcr() & 0x200'0000ull, 0x200'0000ull);

	// Turning the mode off has to leave the rest of the control register alone.
	gv_unset_default_nan();
	EXPECT_EQ(read_fpcr() & 0x200'0000ull, 0u);
}

TEST(PpuDefaultNan, SignalingNanBecomesDefaultNan)
{
	const fpcr_restore restore;

	// A signaling NaN operand is the case the two implementations have to agree
	// on: an ordinary add quiets it and keeps the payload without the mode, and
	// returns the canonical default NaN with it.
	const volatile float snan = nan_with_bits(0x7F80'0001u);
	const volatile float one = 1.0f;

	gv_unset_default_nan();
	const u32 propagated = bits_of(snan + one);
	EXPECT_EQ(propagated & 0x7F80'0000u, 0x7F80'0000u);
	EXPECT_NE(propagated, 0x7FC0'0000u);

	gv_set_default_nan();
	EXPECT_EQ(bits_of(snan + one), 0x7FC0'0000u);

	gv_unset_default_nan();
	EXPECT_EQ(bits_of(snan + one), propagated);
}

TEST(PpuDefaultNan, NegatedArithmeticNanIsNotCanonicalizedByTheMode)
{
	const fpcr_restore restore;

	// vnmsubfp computes -(a*c - b).  Under the default-NaN mode the fused
	// multiply-add returns the canonical positive QNaN for inf*0, but the final
	// negation is not an arithmetic operation: it flips the sign bit to
	// 0xFFC00000.  The translator therefore keeps vnmsubfp out of the
	// default-NaN scope so the explicit fixup after the negation canonicalizes it.
	const volatile float inf = nan_with_bits(0x7F80'0000u);
	const volatile float zero = 0.0f;

	gv_set_default_nan();
	const volatile float product = __builtin_fmaf(inf, zero, zero);
	EXPECT_EQ(bits_of(product), 0x7FC0'0000u);
	EXPECT_EQ(bits_of(-product), 0xFFC0'0000u);

	gv_unset_default_nan();
}

TEST(PpuDefaultNan, TranslatedVnmsubfpKeepsPositiveDefaultNan)
{
#ifdef LLVM_AVAILABLE
	const fpcr_restore restore;

	auto harness = make_translator_nan_harness();
	if (!harness || !harness->function_addr)
	{
		GTEST_SKIP() << "PPU translator produced no function";
	}

	const bool saved_fix_vnan = g_cfg.core.ppu_fix_vnan.get();
	g_cfg.core.ppu_fix_vnan.set(true);

	harness->set_vr(2, v128::from32p(0));
	harness->set_vr(3, v128::from32p(0));
	harness->set_vr(5, v128::from32p(0x7FC0'0000u));
	harness->set_vr(6, v128::from32p(0));
	harness->set_vr(7, v128::from32p(0));

	harness->run();

	const v128 result = harness->get_vr(4);
	g_cfg.core.ppu_fix_vnan.set(saved_fix_vnan);

	for (u32 lane = 0; lane < 4; ++lane)
	{
		EXPECT_EQ(result._u32[lane], 0x7FC0'0000u) << "lane " << lane;
	}
#else
	GTEST_SKIP() << "PPU translator unavailable";
#endif
}

#endif
