/*
 * Copyright 2019-2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */

#include <string.h>

#include <debugger.h>
#include <interrupts.h>
#include <smp.h>
#include <thread.h>
#include <user_debugger.h>
#include <arch/user_debugger.h>

#include "arm_registers.h"


//#define TRACE_ARCH_USER_DEBUGGER
#ifdef TRACE_ARCH_USER_DEBUGGER
#	define TRACE(x...) dprintf(x)
#else
#	define TRACE(x...) ;
#endif


// brk #ARM64_BREAKPOINT_IMMEDIATE, little endian
#define BRK_INSTRUCTION (0xd4200000 | (ARM64_BREAKPOINT_IMMEDIATE << 5))
const uint8 kArm64SoftwareBreakpoint[4] = {
	BRK_INSTRUCTION & 0xff, (BRK_INSTRUCTION >> 8) & 0xff,
	(BRK_INSTRUCTION >> 16) & 0xff, BRK_INSTRUCTION >> 24
};

#define MDSCR_SS	(1 << 0)
	// software step enable

static bool sCpuSingleStepping[SMP_MAX_CPUS];


static iframe*
arm64_get_user_iframe(Thread* thread)
{
	iframe_stack* iframes = &thread->arch_info.iframes;

	// walk outwards from the innermost frame, skipping any kernel frames
	for (int32 i = iframes->index - 1; i >= 0; i--) {
		iframe* frame = iframes->frames[i];
		if ((frame->spsr & PSR_M_MASK) == PSR_M_EL0t)
			return frame;
	}

	return NULL;
}


static bool
thread_wants_single_step(Thread* thread)
{
	return (thread->flags & THREAD_FLAGS_SINGLE_STEP) != 0
		|| thread->debug_info.arch_info.step_over_address != 0;
}


void
arch_clear_team_debug_info(struct arch_team_debug_info *info)
{
	info->dummy = 0;
}


void
arch_destroy_team_debug_info(struct arch_team_debug_info *info)
{
	arch_clear_team_debug_info(info);
}


void
arch_clear_thread_debug_info(struct arch_thread_debug_info *info)
{
	info->step_over_address = 0;
}


void
arch_destroy_thread_debug_info(struct arch_thread_debug_info *info)
{
	arch_clear_thread_debug_info(info);
}


/*!	Arms (or disarms) single-stepping of the current thread's userland
	frame, according to THREAD_FLAGS_SINGLE_STEP. The CPU side (MDSCR_EL1)
	follows when the thread returns to userland.
*/
void
arch_update_thread_single_step()
{
	Thread* thread = thread_get_current_thread();
	iframe* frame = arm64_get_user_iframe(thread);
	if (frame == NULL)
		return;

	// PSTATE.SS set on return: execute one instruction, then trap
	if (thread_wants_single_step(thread))
		frame->spsr |= PSR_SS;
	else
		frame->spsr &= ~(uint64)PSR_SS;
}


void
arch_step_over_software_breakpoint(addr_t address)
{
	Thread* thread = thread_get_current_thread();
	iframe* frame = arm64_get_user_iframe(thread);
	if (frame == NULL)
		return;

	TRACE("arm64: thread %" B_PRId32 " steps over breakpoint %#lx\n",
		thread->id, address);
	thread->debug_info.arch_info.step_over_address = address;
	frame->spsr |= PSR_SS;
}


static void
set_cpu_state(iframe* frame, const debug_cpu_state* cpuState)
{
	memcpy(frame->x, cpuState->x, sizeof(frame->x));
	frame->fp = cpuState->x[29];
	frame->lr = cpuState->lr;
	frame->sp = cpuState->sp;
	frame->elr = cpuState->elr;

	// only the condition flags may be changed
	const uint64 kFlags = 0xf0000000;
	frame->spsr = (frame->spsr & ~kFlags) | (cpuState->spsr & kFlags);

	memcpy(frame->fpu.regs, cpuState->fp_q, sizeof(frame->fpu.regs));
	frame->fpu.fpsr = cpuState->fpsr;
	frame->fpu.fpcr = cpuState->fpcr;
}


void
arch_set_debug_cpu_state(const debug_cpu_state *cpuState)
{
	if (iframe* frame = arm64_get_user_iframe(thread_get_current_thread()))
		set_cpu_state(frame, cpuState);
}


static void
get_cpu_state(iframe* frame, debug_cpu_state* cpuState)
{
	// iframe stores x0-x28 in x[], with x29 (the frame pointer) separate
	memset(cpuState, 0, sizeof(*cpuState));
	memcpy(cpuState->x, frame->x, sizeof(frame->x));
	cpuState->x[29] = frame->fp;
	cpuState->lr = frame->lr;
	cpuState->sp = frame->sp;
	cpuState->elr = frame->elr;
	cpuState->spsr = frame->spsr;

	memcpy(cpuState->fp_q, frame->fpu.regs, sizeof(cpuState->fp_q));
	cpuState->fpsr = frame->fpu.fpsr;
	cpuState->fpcr = frame->fpu.fpcr;
}


void
arch_get_debug_cpu_state(debug_cpu_state *cpuState)
{
	if (iframe* frame = arm64_get_user_iframe(thread_get_current_thread()))
		get_cpu_state(frame, cpuState);
}


status_t
arch_get_thread_debug_cpu_state(Thread *thread, debug_cpu_state *cpuState)
{
	iframe* frame = arm64_get_user_iframe(thread);
	if (frame == NULL)
		return B_BAD_VALUE;

	get_cpu_state(frame, cpuState);
	return B_OK;
}


// There are no hardware break- or watchpoints (DEBUG_MAX_BREAKPOINTS and
// DEBUG_MAX_WATCHPOINTS are 0), the BreakpointManager uses software ones.

status_t
arch_set_breakpoint(void *address)
{
	return B_NOT_SUPPORTED;
}


status_t
arch_clear_breakpoint(void *address)
{
	return B_NOT_SUPPORTED;
}


status_t
arch_set_watchpoint(void *address, uint32 type, int32 length)
{
	return B_NOT_SUPPORTED;
}


status_t
arch_clear_watchpoint(void *address)
{
	return B_NOT_SUPPORTED;
}


bool
arch_has_breakpoints(struct arch_team_debug_info *info)
{
	return false;
}


/*!	A "brk" from userland; interrupts are disabled.
	Returns \c false, if this is a trap the program planted itself (like
	__builtin_trap()), which the caller turns into a SIGTRAP.
*/
bool
arm64_handle_breakpoint_exception(iframe* frame)
{
	uint32 immediate = frame->esr & 0xffff;
	switch (immediate) {
		case ARM64_BREAKPOINT_IMMEDIATE:
			// one of ours: report it at the breakpoint's address
			break;

		case ARM64_DEBUGTRAP_IMMEDIATE:
			// __builtin_debugtrap(): like int3 on x86, continuing goes on
			// with the next instruction
			frame->elr += 4;
			break;

		default:
			return false;
	}

	enable_interrupts();
	user_debug_breakpoint_hit(true);
	return true;
}


/*!	A software step exception from userland; interrupts are disabled.
*/
void
arm64_handle_single_step_exception(iframe* frame)
{
	Thread* thread = thread_get_current_thread();

	enable_interrupts();

	addr_t stepOverAddress = thread->debug_info.arch_info.step_over_address;
	if (stepOverAddress != 0) {
		thread->debug_info.arch_info.step_over_address = 0;
		user_debug_finish_breakpoint_step_over((void*)stepOverAddress);
	}

	if ((thread->flags & THREAD_FLAGS_SINGLE_STEP) != 0)
		user_debug_single_stepped();

	// Otherwise this was a step over a breakpoint only, or a stale MDSCR_EL1
	// from another thread: the kernel exit drops the step state.
}


/*!	Called right before returning to userland, with interrupts disabled.
	MDSCR_EL1.SS is per CPU; only set it while returning to a thread that
	is being single-stepped, or every thread would trap after its first
	instruction.
*/
void
arm64_update_debug_state_at_kernel_exit(iframe* frame)
{
	Thread* thread = thread_get_current_thread();
	bool step = thread_wants_single_step(thread);

	int32 cpu = smp_get_current_cpu();
	if (sCpuSingleStepping[cpu] != step) {
		uint64 mdscr = READ_SPECIALREG(MDSCR_EL1);
		if (step)
			mdscr |= MDSCR_SS;
		else
			mdscr &= ~(uint64)MDSCR_SS;
		WRITE_SPECIALREG(MDSCR_EL1, mdscr);
		asm volatile("isb" ::: "memory");
		sCpuSingleStepping[cpu] = step;
	}

	if (!step)
		frame->spsr &= ~(uint64)PSR_SS;
}
