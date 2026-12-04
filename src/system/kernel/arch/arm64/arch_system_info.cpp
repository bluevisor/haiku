/*
 * Copyright 2019-2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include <OS.h>

#include <arch/arm64/arch_cpu_type.h>
#include <arch/system_info.h>
#include <arch_cpu.h>
#include <boot/kernel_args.h>
#include <debug.h>
#include <interrupts.h>

#include "cpu.h"


static cpu_vendor sCPUVendor = B_CPU_VENDOR_UNKNOWN;
static uint64 sCPUFrequency = 0;


/*!	Estimates the clock speed of the CPU this runs on, for systems that offer
	no better source (a virtual machine on Apple silicon gives the guest
	neither the p-state registers nor a usable cycle counter, and QEMU's
	"virt" board has no frequency in its device tree or SMBIOS).

	A chain of additions in which each one needs the result of the one before
	takes one cycle per addition on every ARMv8 core, whatever its width, so
	counting how many get done in a stretch of the system timer gives the
	clock speed. The best of several short runs is used: an interrupt, a host
	that takes the virtual CPU away, or a core that has not left a low-power
	speed yet can only make a run slower.
*/
static uint64
measure_cpu_frequency()
{
	const uint64 timerFrequency = READ_SPECIALREG(CNTFRQ_EL0);
	if (timerFrequency == 0)
		return 0;

	const uint64 kAddsPerLoop = 32;
	const uint64 kLoops = 100000;
		// 3.2 million cycles: about a millisecond
	const int kRuns = 24;

	uint64 best = 0;
	for (int run = 0; run < kRuns; run++) {
		uint64 counter = 0;
		uint64 loops = kLoops;

		cpu_status state = disable_interrupts();
		asm volatile("isb");
		uint64 start = READ_SPECIALREG(CNTVCT_EL0);
		asm volatile(
			"1:\n"
			".rept 32\n"
			"add %[counter], %[counter], #1\n"
			".endr\n"
			"subs %[loops], %[loops], #1\n"
			"b.ne 1b\n"
			: [counter] "+r" (counter), [loops] "+r" (loops)
			:
			: "cc");
		asm volatile("isb");
		uint64 end = READ_SPECIALREG(CNTVCT_EL0);
		restore_interrupts(state);

		if (end <= start || counter != kAddsPerLoop * kLoops)
			continue;

		uint64 frequency = kAddsPerLoop * kLoops * timerFrequency / (end - start);
		if (frequency > best)
			best = frequency;
	}

	return best;
}


void
arch_fill_topology_node(cpu_topology_node_info* node, int32 cpu)
{
	switch (node->type) {
		case B_TOPOLOGY_ROOT:
			node->data.root.platform = B_CPU_ARM_64;
			break;
		case B_TOPOLOGY_PACKAGE:
			node->data.package.vendor = sCPUVendor;
			node->data.package.cache_line_size = CACHE_LINE_SIZE;
			break;
		case B_TOPOLOGY_CORE:
			node->data.core.model = static_cast<uint32>(gCPU[cpu].arch.midr);
			// TODO: This can be taken from SMBIOS Type 4, or the device tree depending on the
			// device. Until then: the speed measured at boot.
			node->data.core.default_frequency = sCPUFrequency;
			break;
		default:
			break;
	}
}


status_t
arch_system_info_init(struct kernel_args *args)
{
	cpu_ent* cpu = get_cpu_struct();

	// TODO: It *is* possible for the package vendors to be heterogeneous,
	//       (Tegra X2 has NVIDIA and ARM-designed cores on the same package)
	//       but as vendor field is set for the whole package currently,
	//       it would have to be reworked for it to be supported.
	switch (CPU_IMPL(cpu->arch.midr)) {
		case CPU_IMPL_ARM:
			sCPUVendor = B_CPU_VENDOR_ARM;
			break;
		case CPU_IMPL_BROADCOM:
			sCPUVendor = B_CPU_VENDOR_BROADCOM;
			break;
		case CPU_IMPL_CAVIUM:
			sCPUVendor = B_CPU_VENDOR_CAVIUM;
			break;
		case CPU_IMPL_DEC:
			sCPUVendor = B_CPU_VENDOR_DEC;
			break;
		case CPU_IMPL_FUJITSU:
			sCPUVendor = B_CPU_VENDOR_FUJITSU;
			break;
		case CPU_IMPL_HISILICON:
			sCPUVendor = B_CPU_VENDOR_HISILICON;
			break;
		case CPU_IMPL_INFINEON:
			sCPUVendor = B_CPU_VENDOR_INFINEON;
			break;
		case CPU_IMPL_FREESCALE:
			sCPUVendor = B_CPU_VENDOR_FREESCALE;
			break;
		case CPU_IMPL_NVIDIA:
			sCPUVendor = B_CPU_VENDOR_NVIDIA;
			break;
		case CPU_IMPL_APM:
			sCPUVendor = B_CPU_VENDOR_APM;
			break;
		case CPU_IMPL_QUALCOMM:
			sCPUVendor = B_CPU_VENDOR_QUALCOMM;
			break;
		case CPU_IMPL_MARVELL:
			sCPUVendor = B_CPU_VENDOR_MARVELL;
			break;
		case CPU_IMPL_APPLE:
			sCPUVendor = B_CPU_VENDOR_APPLE;
			break;
		case CPU_IMPL_INTEL:
			sCPUVendor = B_CPU_VENDOR_INTEL;
			break;
		case CPU_IMPL_AMPERE:
			sCPUVendor = B_CPU_VENDOR_AMPERE;
			break;
		case CPU_IMPL_MICROSOFT:
			sCPUVendor = B_CPU_VENDOR_MICROSOFT;
			break;
		default:
			break;
	}

	sCPUFrequency = measure_cpu_frequency();
	dprintf("CPU clock speed, measured: %" B_PRIu64 " MHz\n", sCPUFrequency / 1000000);

	return B_OK;
}


status_t
arch_get_frequency(uint64 *frequency, int32 cpu)
{
	// HACKME: This is a tricky one. There are a few options with wildly varying availability:
	// * ARMv8.4 Activity Monitors (AMEVCNTR0 counter)
	// * PMU cycle counter sampling
	// * on Apple M-series, p-state registers
	// * ACPI CPPC feedback counters
	// In QEMU, the only one that "works" is PMU, but it returns constant 1 GHz.
	// Until one of them is used: the speed measured at boot.

	*frequency = sCPUFrequency;
	return B_OK;
}
