/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "CpuStateArm64.h"

#include <new>

#include <string.h>

#include "Register.h"


CpuStateArm64::CpuStateArm64()
	:
	fSetRegisters()
{
	memset(fIntRegisters, 0, sizeof(fIntRegisters));
	memset(fSIMDRegisters, 0, sizeof(fSIMDRegisters));
}


CpuStateArm64::CpuStateArm64(const arm64_debug_cpu_state& state)
	:
	fSetRegisters()
{
	memset(fIntRegisters, 0, sizeof(fIntRegisters));
	memset(fSIMDRegisters, 0, sizeof(fSIMDRegisters));

	for (int32 i = 0; i < 30; i++)
		SetIntRegister(ARM64_REGISTER_X0 + i, state.x[i]);
	SetIntRegister(ARM64_REGISTER_LR, state.lr);
	SetIntRegister(ARM64_REGISTER_SP, state.sp);
	SetIntRegister(ARM64_REGISTER_PC, state.elr);
	SetIntRegister(ARM64_REGISTER_CPSR, state.spsr);
	SetIntRegister(ARM64_REGISTER_FPSR, state.fpsr);
	SetIntRegister(ARM64_REGISTER_FPCR, state.fpcr);

	for (int32 i = 0; i < 32; i++)
		_SetSIMDRegister(ARM64_REGISTER_V0 + i, (const uint64*)&state.fp_q[i * 2]);
}


CpuStateArm64::~CpuStateArm64()
{
}


status_t
CpuStateArm64::Clone(CpuState*& _clone) const
{
	CpuStateArm64* newState = new(std::nothrow) CpuStateArm64();
	if (newState == NULL)
		return B_NO_MEMORY;

	memcpy(newState->fIntRegisters, fIntRegisters, sizeof(fIntRegisters));
	memcpy(newState->fSIMDRegisters, fSIMDRegisters, sizeof(fSIMDRegisters));
	newState->fSetRegisters = fSetRegisters;

	_clone = newState;
	return B_OK;
}


status_t
CpuStateArm64::UpdateDebugState(void* state, size_t size) const
{
	if (size != sizeof(arm64_debug_cpu_state))
		return B_BAD_VALUE;

	arm64_debug_cpu_state* armState = (arm64_debug_cpu_state*)state;

	for (int32 i = 0; i < 30; i++)
		armState->x[i] = IntRegisterValue(ARM64_REGISTER_X0 + i);
	armState->lr = IntRegisterValue(ARM64_REGISTER_LR);
	armState->sp = IntRegisterValue(ARM64_REGISTER_SP);
	armState->elr = IntRegisterValue(ARM64_REGISTER_PC);
	armState->spsr = IntRegisterValue(ARM64_REGISTER_CPSR);
	armState->fpsr = IntRegisterValue(ARM64_REGISTER_FPSR);
	armState->fpcr = IntRegisterValue(ARM64_REGISTER_FPCR);

	for (int32 i = 0; i < 32; i++) {
		if (IsRegisterSet(ARM64_REGISTER_V0 + i)) {
			memcpy(&armState->fp_q[i * 2], fSIMDRegisters[i].value,
				sizeof(arm64_simd_register));
		} else
			memset(&armState->fp_q[i * 2], 0, sizeof(arm64_simd_register));
	}

	return B_OK;
}


target_addr_t
CpuStateArm64::InstructionPointer() const
{
	return IsRegisterSet(ARM64_REGISTER_PC)
		? IntRegisterValue(ARM64_REGISTER_PC) : 0;
}


void
CpuStateArm64::SetInstructionPointer(target_addr_t address)
{
	SetIntRegister(ARM64_REGISTER_PC, address);
}


target_addr_t
CpuStateArm64::StackFramePointer() const
{
	return IsRegisterSet(ARM64_REGISTER_FP)
		? IntRegisterValue(ARM64_REGISTER_FP) : 0;
}


target_addr_t
CpuStateArm64::StackPointer() const
{
	return IsRegisterSet(ARM64_REGISTER_SP)
		? IntRegisterValue(ARM64_REGISTER_SP) : 0;
}


bool
CpuStateArm64::GetRegisterValue(const Register* reg, BVariant& _value) const
{
	int32 index = reg->Index();
	if (!IsRegisterSet(index))
		return false;

	if (index < ARM64_INT_REGISTER_END) {
		if (reg->BitSize() == 32)
			_value.SetTo((uint32)fIntRegisters[index]);
		else
			_value.SetTo(fIntRegisters[index]);
		return true;
	}

	if (index < ARM64_SIMD_REGISTER_END) {
		_value.SetTo(fSIMDRegisters[index - ARM64_REGISTER_V0].value);
		return true;
	}

	return false;
}


bool
CpuStateArm64::SetRegisterValue(const Register* reg, const BVariant& value)
{
	int32 index = reg->Index();
	if (index < 0)
		return false;

	if (index < ARM64_INT_REGISTER_END) {
		fIntRegisters[index] = value.ToUInt64();
	} else if (index < ARM64_SIMD_REGISTER_END) {
		if (value.Size() > sizeof(arm64_simd_register))
			return false;
		arm64_simd_register& simd = fSIMDRegisters[index - ARM64_REGISTER_V0];
		memset(&simd, 0, sizeof(simd));
		memcpy(simd.value, value.ToPointer(), value.Size());
	} else
		return false;

	fSetRegisters[index] = 1;
	return true;
}


bool
CpuStateArm64::IsRegisterSet(int32 index) const
{
	return index >= 0 && index < ARM64_REGISTER_COUNT && fSetRegisters[index];
}


uint64
CpuStateArm64::IntRegisterValue(int32 index) const
{
	if (!IsRegisterSet(index) || index >= ARM64_INT_REGISTER_END)
		return 0;

	return fIntRegisters[index];
}


void
CpuStateArm64::SetIntRegister(int32 index, uint64 value)
{
	if (index < 0 || index >= ARM64_INT_REGISTER_END)
		return;

	fIntRegisters[index] = value;
	fSetRegisters[index] = 1;
}


void
CpuStateArm64::_SetSIMDRegister(int32 index, const uint64* value)
{
	if (index < ARM64_REGISTER_V0 || index >= ARM64_SIMD_REGISTER_END)
		return;

	memcpy(fSIMDRegisters[index - ARM64_REGISTER_V0].value, value,
		sizeof(arm64_simd_register));
	fSetRegisters[index] = 1;
}
