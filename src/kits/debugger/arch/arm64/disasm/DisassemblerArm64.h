/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DISASSEMBLER_ARM64_H
#define DISASSEMBLER_ARM64_H

#include <String.h>

#include "Types.h"


class CpuState;
class InstructionInfo;


class DisassemblerArm64 {
public:
								DisassemblerArm64();
								~DisassemblerArm64();

			status_t			Init(target_addr_t address, const void* code,
									size_t codeSize);

			status_t			GetNextInstruction(BString& line,
									target_addr_t& _address,
									target_size_t& _size,
									bool& _breakpointAllowed);
			status_t			GetPreviousInstruction(
									target_addr_t nextAddress,
									target_addr_t& _address,
									target_size_t& _size);
			status_t			GetNextInstructionInfo(
									InstructionInfo& _info,
									CpuState* state);

	static	bool				DecodeBranch(uint32 instruction,
									target_addr_t address, CpuState* state,
									int& _type, target_addr_t& _target);
									// _type is an instruction_type

private:
			status_t			_Format(target_addr_t address,
									uint32 instruction, BString& line);

private:
			target_addr_t		fAddress;
			const uint8*		fCode;
			size_t				fCodeSize;
			size_t				fOffset;
			size_t				fHandle;
};


#endif	// DISASSEMBLER_ARM64_H
