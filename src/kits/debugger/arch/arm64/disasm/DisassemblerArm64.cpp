/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include "DisassemblerArm64.h"

#include <new>

#include <stdio.h>
#include <string.h>

#include <capstone/capstone.h>

#include "CpuStateArm64.h"
#include "InstructionInfo.h"


// All AArch64 instructions are 4 bytes, little endian.
static const size_t kInstructionSize = 4;


static inline int64
sign_extend(uint64 value, int bits)
{
	uint64 sign = 1ULL << (bits - 1);
	return (int64)((value ^ sign) - sign);
}


static inline uint32
read_instruction(const uint8* code)
{
	return code[0] | (code[1] << 8) | (code[2] << 16) | ((uint32)code[3] << 24);
}


DisassemblerArm64::DisassemblerArm64()
	:
	fAddress(0),
	fCode(NULL),
	fCodeSize(0),
	fOffset(0),
	fHandle(0)
{
}


DisassemblerArm64::~DisassemblerArm64()
{
	if (fHandle != 0) {
		csh handle = fHandle;
		cs_close(&handle);
	}
}


status_t
DisassemblerArm64::Init(target_addr_t address, const void* code,
	size_t codeSize)
{
	fAddress = address;
	fCode = (const uint8*)code;
	fCodeSize = codeSize;
	fOffset = 0;

	if (fHandle == 0) {
		csh handle;
		if (cs_open(CS_ARCH_ARM64, CS_MODE_LITTLE_ENDIAN, &handle) != CS_ERR_OK)
			return B_ERROR;
		fHandle = handle;
	}

	return B_OK;
}


status_t
DisassemblerArm64::GetNextInstruction(BString& line, target_addr_t& _address,
	target_size_t& _size, bool& _breakpointAllowed)
{
	if (fOffset + kInstructionSize > fCodeSize)
		return B_ENTRY_NOT_FOUND;

	target_addr_t address = fAddress + fOffset;
	uint32 instruction = read_instruction(fCode + fOffset);
	fOffset += kInstructionSize;

	status_t error = _Format(address, instruction, line);
	if (error != B_OK)
		return error;

	_address = address;
	_size = kInstructionSize;
	_breakpointAllowed = true;
	return B_OK;
}


status_t
DisassemblerArm64::GetPreviousInstruction(target_addr_t nextAddress,
	target_addr_t& _address, target_size_t& _size)
{
	if (nextAddress < fAddress + kInstructionSize
		|| nextAddress > fAddress + fCodeSize) {
		return B_BAD_VALUE;
	}

	_address = nextAddress - kInstructionSize;
	_size = kInstructionSize;
	return B_OK;
}


status_t
DisassemblerArm64::GetNextInstructionInfo(InstructionInfo& _info,
	CpuState* state)
{
	if (fOffset + kInstructionSize > fCodeSize)
		return B_ENTRY_NOT_FOUND;

	target_addr_t address = fAddress + fOffset;
	uint32 instruction = read_instruction(fCode + fOffset);
	fOffset += kInstructionSize;

	int type = INSTRUCTION_TYPE_OTHER;
	target_addr_t targetAddress = 0;
	DecodeBranch(instruction, address, state, type, targetAddress);

	BString line;
	status_t error = _Format(address, instruction, line);
	if (error != B_OK)
		return error;

	if (!_info.SetTo(address, targetAddress, kInstructionSize,
			(instruction_type)type, true, line)) {
		return B_NO_MEMORY;
	}

	return B_OK;
}


/*!	Classifies calls and jumps, and computes their target where possible
	(for register targets only with a CPU state). Returns whether
	\a instruction is a branch at all.
*/
/*static*/ bool
DisassemblerArm64::DecodeBranch(uint32 instruction, target_addr_t address,
	CpuState* state, int& _type, target_addr_t& _target)
{
	CpuStateArm64* armState = dynamic_cast<CpuStateArm64*>(state);
	uint32 rn = (instruction >> 5) & 0x1f;

	_type = INSTRUCTION_TYPE_OTHER;
	_target = 0;

	if ((instruction & 0x7c000000) == 0x14000000) {
		// B, BL imm26
		_type = (instruction & 0x80000000) != 0
			? INSTRUCTION_TYPE_SUBROUTINE_CALL : INSTRUCTION_TYPE_JUMP;
		_target = address + sign_extend(instruction & 0x03ffffff, 26) * 4;
		return true;
	}

	if ((instruction & 0xff000010) == 0x54000000
		|| (instruction & 0x7e000000) == 0x34000000) {
		// B.cond, CBZ, CBNZ imm19
		_type = INSTRUCTION_TYPE_JUMP;
		_target = address + sign_extend((instruction >> 5) & 0x7ffff, 19) * 4;
		return true;
	}

	if ((instruction & 0x7e000000) == 0x36000000) {
		// TBZ, TBNZ imm14
		_type = INSTRUCTION_TYPE_JUMP;
		_target = address + sign_extend((instruction >> 5) & 0x3fff, 14) * 4;
		return true;
	}

	// unconditional branch (register): BR, BLR, RET and their pointer
	// authenticating variants
	if ((instruction & 0xfe000000) == 0xd6000000) {
		uint32 opc = (instruction >> 21) & 0xf;
		if (opc == 1)
			_type = INSTRUCTION_TYPE_SUBROUTINE_CALL;
		else if (opc == 0 || opc == 2)
			_type = INSTRUCTION_TYPE_JUMP;
		else
			return false;

		if (armState != NULL && rn != 31)
			_target = armState->IntRegisterValue(ARM64_REGISTER_X0 + rn);
		return true;
	}

	return false;
}


status_t
DisassemblerArm64::_Format(target_addr_t address, uint32 instruction,
	BString& line)
{
	uint8 code[4];
	memcpy(code, &instruction, sizeof(code));
		// AArch64 hosts are little endian, as is the code

	cs_insn* insn = NULL;
	size_t count = cs_disasm((csh)fHandle, code, sizeof(code), address, 1,
		&insn);
	if (count == 1) {
		line.SetToFormat("0x%016" B_PRIx64 ": %08" B_PRIx32 "  %s\t%s",
			address, instruction, insn->mnemonic, insn->op_str);
	} else {
		line.SetToFormat("0x%016" B_PRIx64 ": %08" B_PRIx32 "  .inst\t0x%08"
			B_PRIx32, address, instruction, instruction);
	}

	if (insn != NULL)
		cs_free(insn, count);

	return line.Length() > 0 ? B_OK : B_NO_MEMORY;
}
