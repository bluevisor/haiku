/*
 * Copyright 2018, Jaroslaw Pelczar <jarek@jpelczar.com>
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_USER_DEBUGGER_H_
#define _KERNEL_ARCH_ARM64_ARCH_USER_DEBUGGER_H_


#include <SupportDefs.h>


struct arch_team_debug_info {
	int		dummy;
};


struct arch_thread_debug_info {
	addr_t	step_over_address;
		// a software breakpoint taken out for one instruction step
};


// User breakpoints are software only: "brk #ARM64_BREAKPOINT_IMMEDIATE".
// There is no resume flag as on x86, so to continue from one, the kernel
// takes it out, single-steps the thread over the original instruction and
// puts it back (DEBUG_SOFTWARE_BREAKPOINT_STEP_OVER).
#define ARM64_BREAKPOINT_IMMEDIATE			0x4842
#define ARM64_DEBUGTRAP_IMMEDIATE			0xf000
	// __builtin_debugtrap()

extern const uint8 kArm64SoftwareBreakpoint[4];

#define DEBUG_SOFTWARE_BREAKPOINT			kArm64SoftwareBreakpoint
#define DEBUG_SOFTWARE_BREAKPOINT_SIZE		4
#define DEBUG_SOFTWARE_BREAKPOINT_STEP_OVER	1


#ifdef __cplusplus
extern "C" {
#endif

struct iframe;

bool arm64_handle_breakpoint_exception(struct iframe* frame);
void arm64_handle_single_step_exception(struct iframe* frame);
void arm64_update_debug_state_at_kernel_exit(struct iframe* frame);
void arch_step_over_software_breakpoint(addr_t address);

#ifdef __cplusplus
}
#endif


#endif /* _KERNEL_ARCH_ARM64_ARCH_USER_DEBUGGER_H_ */
