/*
 * Copyright 2019 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


#include <KernelExport.h>

#include <ACPI.h>
#include <arch/cpu.h>
#include <boot/kernel_args.h>
#include <commpage.h>
#include <elf.h>

#include "acpi.h"


#define PSCI_SYSTEM_OFF		0x84000008UL
#define PSCI_SYSTEM_RESET	0x84000009UL


extern "C" void _exception_vectors(void);


enum class PsciConduit {
	None,
	Smc,
	Hvc
};


static PsciConduit sPsciConduit = PsciConduit::None;


static void
arm64_psci_detect_conduit()
{
	acpi_module_info* acpi;
	if (get_module(B_ACPI_MODULE_NAME, (module_info**)&acpi) != B_OK)
		return;

	ACPI_TABLE_FADT* fadt;
	if (acpi->get_table(ACPI_SIG_FADT, 0, (void**)&fadt) == B_OK
		&& fadt->Header.Length >= offsetof(ACPI_TABLE_FADT, MinorRevision)
		&& (fadt->ArmBootFlags & ACPI_FADT_PSCI_COMPLIANT) != 0) {
		sPsciConduit = (fadt->ArmBootFlags & ACPI_FADT_PSCI_USE_HVC) != 0
			? PsciConduit::Hvc : PsciConduit::Smc;
		dprintf("arm64: PSCI shutdown/reboot via %s\n",
			sPsciConduit == PsciConduit::Hvc ? "hvc" : "smc");
	}

	put_module(B_ACPI_MODULE_NAME);
}


static uint64
arm64_psci_call(uint64 function)
{
	register uint64 x0 asm("x0") = function;
	if (sPsciConduit == PsciConduit::Hvc) {
		asm volatile("hvc #0" : "+r" (x0) : : "x1", "x2", "x3", "x4", "x5",
			"x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
			"x16", "x17", "memory");
	} else {
		asm volatile("smc #0" : "+r" (x0) : : "x1", "x2", "x3", "x4", "x5",
			"x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
			"x16", "x17", "memory");
	}
	return x0;
}


status_t
arch_cpu_preboot_init_percpu(kernel_args *args, int curr_cpu)
{
	WRITE_SPECIALREG(VBAR_EL1, _exception_vectors);
	return B_OK;
}


status_t
arch_cpu_init_percpu(kernel_args *args, int curr_cpu)
{
	uint64_t tcr = READ_SPECIALREG(TCR_EL1);
	uint64_t mmfr1 = READ_SPECIALREG(ID_AA64MMFR1_EL1);

	uint64_t hafdbs = ID_AA64MMFR1_HAFDBS(mmfr1);
	if (hafdbs == ID_AA64MMFR1_HAFDBS_AF) {
		tcr |= (1UL << 39);
	}
	if (hafdbs == ID_AA64MMFR1_HAFDBS_AF_DBS) {
		tcr |= (1UL << 40) | (1UL << 39);
	}

	WRITE_SPECIALREG(TCR_EL1, tcr);

	// Self-hosted debug for the user debugger: the OS lock is set at reset
	// and blocks software step exceptions; start with stepping off.
	WRITE_SPECIALREG(OSLAR_EL1, 0);
	WRITE_SPECIALREG(MDSCR_EL1, 0);
	asm volatile("isb" ::: "memory");

	gCPU[curr_cpu].arch.mpidr = READ_SPECIALREG(MPIDR_EL1);
	gCPU[curr_cpu].arch.midr = READ_SPECIALREG(MIDR_EL1);

	return 0;
}


status_t
arch_cpu_init(kernel_args *args)
{
	for (uint32 i = 0; i < args->num_cpus; i++) {
		cpu_ent* cpu = &gCPU[i];

		cpu->topology_id[CPU_TOPOLOGY_PACKAGE] = 0;
		cpu->topology_id[CPU_TOPOLOGY_CORE] = i;
		cpu->topology_id[CPU_TOPOLOGY_SMT] = 0;
	}
	return B_OK;
}


status_t
arch_cpu_init_post_vm(kernel_args *args)
{
	return B_OK;
}


status_t
arch_cpu_init_post_modules(kernel_args *args)
{
	// Look the conduit up now: the KDL reboot command cannot load modules.
	// TODO: also handle the /psci node when booted from a device tree.
	arm64_psci_detect_conduit();
	return B_OK;
}


status_t
arch_cpu_shutdown(bool reboot)
{
	if (sPsciConduit == PsciConduit::None)
		return B_NOT_SUPPORTED;

	// SYSTEM_OFF and SYSTEM_RESET only return on failure
	arm64_psci_call(reboot ? PSCI_SYSTEM_RESET : PSCI_SYSTEM_OFF);
	return B_ERROR;
}


void
arch_cpu_sync_icache(void *address, size_t len)
{
	uint64_t ctr_el0 = 0;
	asm volatile ("mrs\t%0, ctr_el0":"=r" (ctr_el0));

	uint64_t icache_line_size = 4 << (ctr_el0 & 0xF);
	uint64_t dcache_line_size = 4 << ((ctr_el0 >> 16) & 0xF);
	uint64_t addr = (uint64_t)address;
	uint64_t end = addr + len;

	for (uint64_t address_dcache = ROUNDDOWN(addr, dcache_line_size);
	     address_dcache < end; address_dcache += dcache_line_size) {
		asm volatile ("dc cvau, %0" : : "r"(address_dcache) : "memory");
	}

	asm("dsb ish");

	for (uint64_t address_icache = ROUNDDOWN(addr, icache_line_size);
         address_icache < end; address_icache += icache_line_size) {
		asm volatile ("ic ivau, %0" : : "r"(address_icache) : "memory");
	}
	asm("dsb ish");
	asm("isb");
}


void
arch_cpu_invalidate_tlb_range(intptr_t, addr_t start, addr_t end)
{
	arch_cpu_global_tlb_invalidate();
}


void
arch_cpu_invalidate_tlb_list(intptr_t, addr_t pages[], int num_pages)
{
	arch_cpu_global_tlb_invalidate();
}


void
arch_cpu_global_tlb_invalidate()
{
	asm(
		"dsb ishst\n"
		"tlbi vmalle1\n"
		"dsb ish\n"
		"isb\n"
	);
}


void
arch_cpu_user_tlb_invalidate(intptr_t)
{
	arch_cpu_global_tlb_invalidate();
}
