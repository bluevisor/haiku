/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ArchitectureArm64.h"

#include <new>

#include <stdio.h>
#include <string.h>

#include <String.h>

#include <AutoDeleter.h>

#include "Arm64AssemblyLanguage.h"
#include "CfaContext.h"
#include "CpuStateArm64.h"
#include "DisassembledCode.h"
#include "FunctionDebugInfo.h"
#include "InstructionInfo.h"
#include "NoOpStackFrameDebugInfo.h"
#include "RegisterMap.h"
#include "StackFrame.h"
#include "Statement.h"
#include "TeamMemory.h"
#include "ValueLocation.h"

#include "disasm/DisassemblerArm64.h"


// DWARF register numbers for AArch64 (the "DWARF for the Arm 64-bit
// Architecture" ABI): x0-x30 are 0-30, sp is 31, pc 32, v0-v31 64-95.
static const int32 kDwarfPC = 32;
static const int32 kDwarfV0 = 64;
static const int32 kFromDwarfRegisterCount = kDwarfV0 + 32;

// The standard frame record: "stp x29, x30, [sp, #-N]!; mov x29, sp".
static const uint32 kFunctionPrologueSize = 8;


// #pragma mark - FromDwarfRegisterMap


struct ArchitectureArm64::FromDwarfRegisterMap : RegisterMap {
	FromDwarfRegisterMap()
	{
		for (int32 i = 0; i < kFromDwarfRegisterCount; i++)
			fIndices[i] = -1;
		for (int32 i = 0; i <= 30; i++)
			fIndices[i] = ARM64_REGISTER_X0 + i;
		fIndices[31] = ARM64_REGISTER_SP;
		fIndices[kDwarfPC] = ARM64_REGISTER_PC;
		for (int32 i = 0; i < 32; i++)
			fIndices[kDwarfV0 + i] = ARM64_REGISTER_V0 + i;
	}

	virtual int32 CountRegisters() const
	{
		return kFromDwarfRegisterCount;
	}

	virtual int32 MapRegisterIndex(int32 index) const
	{
		return index >= 0 && index < kFromDwarfRegisterCount
			? fIndices[index] : -1;
	}

private:
	int32	fIndices[kFromDwarfRegisterCount];
};


// #pragma mark - ToDwarfRegisterMap


struct ArchitectureArm64::ToDwarfRegisterMap : RegisterMap {
	ToDwarfRegisterMap(const FromDwarfRegisterMap& fromDwarf)
	{
		for (int32 i = 0; i < ARM64_REGISTER_COUNT; i++)
			fIndices[i] = -1;
		for (int32 i = 0; i < kFromDwarfRegisterCount; i++) {
			int32 index = fromDwarf.MapRegisterIndex(i);
			if (index >= 0)
				fIndices[index] = i;
		}
	}

	virtual int32 CountRegisters() const
	{
		return ARM64_REGISTER_COUNT;
	}

	virtual int32 MapRegisterIndex(int32 index) const
	{
		return index >= 0 && index < ARM64_REGISTER_COUNT
			? fIndices[index] : -1;
	}

private:
	int32	fIndices[ARM64_REGISTER_COUNT];
};


// #pragma mark - ArchitectureArm64


ArchitectureArm64::ArchitectureArm64(TeamMemory* teamMemory)
	:
	Architecture(teamMemory, 8, sizeof(arm64_debug_cpu_state), false),
	fAssemblyLanguage(NULL),
	fToDwarfRegisterMap(NULL),
	fFromDwarfRegisterMap(NULL)
{
}


ArchitectureArm64::~ArchitectureArm64()
{
	if (fToDwarfRegisterMap != NULL)
		fToDwarfRegisterMap->ReleaseReference();
	if (fFromDwarfRegisterMap != NULL)
		fFromDwarfRegisterMap->ReleaseReference();
	if (fAssemblyLanguage != NULL)
		fAssemblyLanguage->ReleaseReference();
}


status_t
ArchitectureArm64::Init()
{
	fAssemblyLanguage = new(std::nothrow) Arm64AssemblyLanguage;
	if (fAssemblyLanguage == NULL)
		return B_NO_MEMORY;

	try {
		// in index order: the generic code looks registers up by index
		// AAPCS64: x19-x28 are callee saved
		for (int32 i = 0; i <= 28; i++) {
			char name[8];
			snprintf(name, sizeof(name), "x%" B_PRId32, i);
			_AddIntegerRegister(ARM64_REGISTER_X0 + i, strdup(name),
				B_UINT64_TYPE, REGISTER_TYPE_GENERAL_PURPOSE,
				i >= 19 && i <= 28);
		}

		_AddIntegerRegister(ARM64_REGISTER_FP, "fp", B_UINT64_TYPE,
			REGISTER_TYPE_GENERAL_PURPOSE, true);
		_AddIntegerRegister(ARM64_REGISTER_LR, "lr", B_UINT64_TYPE,
			REGISTER_TYPE_RETURN_ADDRESS, false);
		_AddIntegerRegister(ARM64_REGISTER_SP, "sp", B_UINT64_TYPE,
			REGISTER_TYPE_STACK_POINTER, true);
		_AddIntegerRegister(ARM64_REGISTER_PC, "pc", B_UINT64_TYPE,
			REGISTER_TYPE_INSTRUCTION_POINTER, false);

		_AddIntegerRegister(ARM64_REGISTER_CPSR, "cpsr", B_UINT32_TYPE,
			REGISTER_TYPE_SPECIAL_PURPOSE, true);
		_AddIntegerRegister(ARM64_REGISTER_FPSR, "fpsr", B_UINT32_TYPE,
			REGISTER_TYPE_SPECIAL_PURPOSE, true);
		_AddIntegerRegister(ARM64_REGISTER_FPCR, "fpcr", B_UINT32_TYPE,
			REGISTER_TYPE_SPECIAL_PURPOSE, true);

		// v8-v15 are callee saved (their low 64 bits)
		for (int32 i = 0; i < 32; i++) {
			char name[8];
			snprintf(name, sizeof(name), "v%" B_PRId32, i);
			_AddSIMDRegister(ARM64_REGISTER_V0 + i, strdup(name),
				i >= 8 && i <= 15);
		}
	} catch (std::bad_alloc&) {
		return B_NO_MEMORY;
	}

	fFromDwarfRegisterMap = new(std::nothrow) FromDwarfRegisterMap;
	if (fFromDwarfRegisterMap == NULL)
		return B_NO_MEMORY;
	fToDwarfRegisterMap = new(std::nothrow) ToDwarfRegisterMap(
		*fFromDwarfRegisterMap);
	if (fToDwarfRegisterMap == NULL)
		return B_NO_MEMORY;

	return B_OK;
}


int32
ArchitectureArm64::StackGrowthDirection() const
{
	return STACK_GROWTH_DIRECTION_NEGATIVE;
}


int32
ArchitectureArm64::CountRegisters() const
{
	return fRegisters.Count();
}


const Register*
ArchitectureArm64::Registers() const
{
	return fRegisters.Elements();
}


status_t
ArchitectureArm64::InitRegisterRules(CfaContext& context) const
{
	// The generic rules: "same value" for everything, the CFA for sp.
	status_t error = Architecture::InitRegisterRules(context);
	if (error != B_OK)
		return error;

	// The return address column is x30, not pc: leave the caller's pc
	// undefined, so the unwinder takes it from the unwound x30
	// (REGISTER_TYPE_RETURN_ADDRESS). "Same value" would make every caller
	// look like the current frame.
	context.RegisterRule(fToDwarfRegisterMap->MapRegisterIndex(
		ARM64_REGISTER_PC))->SetToUndefined();
	return B_OK;
}


status_t
ArchitectureArm64::GetDwarfRegisterMaps(RegisterMap** _toDwarf,
	RegisterMap** _fromDwarf) const
{
	if (_toDwarf != NULL) {
		*_toDwarf = fToDwarfRegisterMap;
		fToDwarfRegisterMap->AcquireReference();
	}

	if (_fromDwarf != NULL) {
		*_fromDwarf = fFromDwarfRegisterMap;
		fFromDwarfRegisterMap->AcquireReference();
	}

	return B_OK;
}


status_t
ArchitectureArm64::GetCpuFeatures(uint32& flags)
{
	flags = 0;
	return B_OK;
}


status_t
ArchitectureArm64::CreateCpuState(CpuState*& _state)
{
	CpuStateArm64* state = new(std::nothrow) CpuStateArm64;
	if (state == NULL)
		return B_NO_MEMORY;

	_state = state;
	return B_OK;
}


status_t
ArchitectureArm64::CreateCpuState(const void* cpuStateData, size_t size,
	CpuState*& _state)
{
	if (size != sizeof(arm64_debug_cpu_state))
		return B_BAD_VALUE;

	CpuStateArm64* state = new(std::nothrow) CpuStateArm64(
		*(const arm64_debug_cpu_state*)cpuStateData);
	if (state == NULL)
		return B_NO_MEMORY;

	_state = state;
	return B_OK;
}


/*!	Frame pointer based unwinding, for code without CFI. AAPCS64 frame
	records are {previous x29, x30} with x29 pointing at them.
*/
status_t
ArchitectureArm64::CreateStackFrame(Image* image, FunctionDebugInfo* function,
	CpuState* _cpuState, bool isTopFrame, StackFrame*& _frame,
	CpuState*& _previousCpuState)
{
	CpuStateArm64* cpuState = dynamic_cast<CpuStateArm64*>(_cpuState);
	if (cpuState == NULL)
		return B_BAD_VALUE;

	uint64 framePointer = cpuState->IntRegisterValue(ARM64_REGISTER_FP);
	uint64 pc = cpuState->IntRegisterValue(ARM64_REGISTER_PC);

	bool readStandardFrame = true;
	uint64 previousFramePointer = 0;
	uint64 returnAddress = 0;

	bool hasPrologue = _HasFunctionPrologue(function);
	stack_frame_type frameType = hasPrologue
		? STACK_FRAME_TYPE_STANDARD : STACK_FRAME_TYPE_FRAMELESS;

	// In the top frame the return address may still be in lr: before the
	// prologue has stored the frame record, in functions without one (leaf
	// functions, the syscall stubs), or at an unreadable pc (a call through
	// a bad function pointer).
	if (isTopFrame && cpuState->IsRegisterSet(ARM64_REGISTER_LR)) {
		uint8 data[4];
		bool usesLinkRegister = !hasPrologue
			|| pc < function->Address() + kFunctionPrologueSize
			|| fTeamMemory->ReadMemory(pc, data, sizeof(data)) != 4;
		if (usesLinkRegister) {
			returnAddress = cpuState->IntRegisterValue(ARM64_REGISTER_LR);
			previousFramePointer = framePointer;
			framePointer = 0;
			readStandardFrame = false;
			frameType = STACK_FRAME_TYPE_FRAMELESS;
		}
	}

	// create the stack frame
	StackFrameDebugInfo* stackFrameDebugInfo
		= new(std::nothrow) NoOpStackFrameDebugInfo;
	if (stackFrameDebugInfo == NULL)
		return B_NO_MEMORY;
	BReference<StackFrameDebugInfo> stackFrameDebugInfoReference(
		stackFrameDebugInfo, true);

	StackFrame* frame = new(std::nothrow) StackFrame(frameType, cpuState,
		framePointer, pc, stackFrameDebugInfo);
	if (frame == NULL)
		return B_NO_MEMORY;
	BReference<StackFrame> frameReference(frame, true);

	status_t error = frame->Init();
	if (error != B_OK)
		return error;

	// read the frame record
	if (readStandardFrame) {
		uint64 frameData[2];
		if (framePointer != 0 && (framePointer & 0xf) == 0
			&& fTeamMemory->ReadMemory(framePointer, frameData, 16) == 16) {
			previousFramePointer = frameData[0];
			returnAddress = frameData[1];
		}
	}

	// create the CPU state, if we have any info
	CpuStateArm64* previousCpuState = NULL;
	if (returnAddress != 0) {
		previousCpuState = new(std::nothrow) CpuStateArm64;
		if (previousCpuState == NULL)
			return B_NO_MEMORY;

		previousCpuState->SetIntRegister(ARM64_REGISTER_FP,
			previousFramePointer);
		previousCpuState->SetIntRegister(ARM64_REGISTER_PC, returnAddress);
		frame->SetPreviousCpuState(previousCpuState);
	}

	frame->SetReturnAddress(returnAddress);

	_frame = frameReference.Detach();
	_previousCpuState = previousCpuState;
	return B_OK;
}


void
ArchitectureArm64::UpdateStackFrameCpuState(const StackFrame* frame,
	Image* previousImage, FunctionDebugInfo* previousFunction,
	CpuState* previousCpuState)
{
	// Not a top frame: the pc is a return address, point it at the call
	// (the "bl" before it), so it maps to the calling statement.
	CpuStateArm64* cpuState = dynamic_cast<CpuStateArm64*>(previousCpuState);
	if (cpuState == NULL)
		return;

	uint64 pc = cpuState->IntRegisterValue(ARM64_REGISTER_PC);
	if (previousFunction == NULL || pc <= previousFunction->Address())
		return;

	cpuState->SetIntRegister(ARM64_REGISTER_PC, pc - 4);
}


status_t
ArchitectureArm64::ReadValueFromMemory(target_addr_t address, uint32 valueType,
	BVariant& _value) const
{
	uint8 buffer[64];
	size_t size = BVariant::SizeOfType(valueType);
	if (size == 0 || size > sizeof(buffer))
		return B_BAD_VALUE;

	ssize_t bytesRead = fTeamMemory->ReadMemory(address, buffer, size);
	if (bytesRead < 0)
		return bytesRead;
	if ((size_t)bytesRead != size)
		return B_ERROR;

	switch (valueType) {
		case B_INT8_TYPE:
			_value.SetTo(*(int8*)buffer);
			return B_OK;
		case B_UINT8_TYPE:
			_value.SetTo(*(uint8*)buffer);
			return B_OK;
		case B_INT16_TYPE:
			_value.SetTo(*(int16*)buffer);
			return B_OK;
		case B_UINT16_TYPE:
			_value.SetTo(*(uint16*)buffer);
			return B_OK;
		case B_INT32_TYPE:
			_value.SetTo(*(int32*)buffer);
			return B_OK;
		case B_UINT32_TYPE:
			_value.SetTo(*(uint32*)buffer);
			return B_OK;
		case B_INT64_TYPE:
			_value.SetTo(*(int64*)buffer);
			return B_OK;
		case B_UINT64_TYPE:
			_value.SetTo(*(uint64*)buffer);
			return B_OK;
		case B_FLOAT_TYPE:
			_value.SetTo(*(float*)buffer);
			return B_OK;
		case B_DOUBLE_TYPE:
			_value.SetTo(*(double*)buffer);
			return B_OK;
		default:
			return B_BAD_VALUE;
	}
}


status_t
ArchitectureArm64::ReadValueFromMemory(target_addr_t addressSpace,
	target_addr_t address, uint32 valueType, BVariant& _value) const
{
	// n/a on this architecture
	return B_BAD_VALUE;
}


status_t
ArchitectureArm64::DisassembleCode(FunctionDebugInfo* function,
	const void* buffer, size_t bufferSize, DisassembledCode*& _sourceCode)
{
	DisassembledCode* source = new(std::nothrow) DisassembledCode(
		fAssemblyLanguage);
	if (source == NULL)
		return B_NO_MEMORY;
	BReference<DisassembledCode> sourceReference(source, true);

	DisassemblerArm64 disassembler;
	status_t error = disassembler.Init(function->Address(), buffer, bufferSize);
	if (error != B_OK)
		return error;

	BString functionName(function->PrettyName());
	if (!source->AddCommentLine((functionName << ':').String()))
		return B_NO_MEMORY;

	BString line;
	target_addr_t instructionAddress;
	target_size_t instructionSize;
	bool breakpointAllowed;
	while (disassembler.GetNextInstruction(line, instructionAddress,
				instructionSize, breakpointAllowed) == B_OK) {
		if (!source->AddInstructionLine(line, instructionAddress,
				instructionSize)) {
			return B_NO_MEMORY;
		}
	}

	_sourceCode = sourceReference.Detach();
	return B_OK;
}


status_t
ArchitectureArm64::GetStatement(FunctionDebugInfo* function,
	target_addr_t address, Statement*& _statement)
{
	InstructionInfo info;
	status_t error = GetInstructionInfo(address, info, NULL);
	if (error != B_OK)
		return error;

	ContiguousStatement* statement = new(std::nothrow) ContiguousStatement(
		SourceLocation(-1), TargetAddressRange(info.Address(), info.Size()));
	if (statement == NULL)
		return B_NO_MEMORY;

	_statement = statement;
	return B_OK;
}


status_t
ArchitectureArm64::GetInstructionInfo(target_addr_t address,
	InstructionInfo& _info, CpuState* state)
{
	uint8 buffer[4];
	ssize_t bytesRead = fTeamMemory->ReadMemory(address, buffer,
		sizeof(buffer));
	if (bytesRead < 0)
		return bytesRead;
	if (bytesRead != (ssize_t)sizeof(buffer))
		return B_BAD_ADDRESS;

	DisassemblerArm64 disassembler;
	status_t error = disassembler.Init(address, buffer, bytesRead);
	if (error != B_OK)
		return error;

	return disassembler.GetNextInstructionInfo(_info, state);
}


/*!	Follows a PLT stub to the function it jumps to. The stubs GNU ld
	writes for AArch64 are:
		adrp	x16, <GOT page>
		ldr		x17, [x16, #<slot offset>]
		add		x16, x16, #<slot offset>
		br		x17
*/
status_t
ArchitectureArm64::ResolvePICFunctionAddress(target_addr_t instructionAddress,
	CpuState* state, target_addr_t& _targetAddress)
{
	// instructionAddress is the PLT stub the call went to
	target_addr_t stub = instructionAddress;
	uint32 code[2];
	if (fTeamMemory->ReadMemory(stub, code, sizeof(code)) != sizeof(code))
		return B_BAD_VALUE;

	// adrp x16, imm
	if ((code[0] & 0x9f00001f) != 0x90000010)
		return B_BAD_VALUE;
	uint64 immediate = ((code[0] >> 29) & 0x3) | (((code[0] >> 5) & 0x7ffff) << 2);
	int64 pageOffset = (int64)(immediate << 43) >> 31;
		// sign extend the 21 bit page number and multiply by 4096
	target_addr_t page = (stub & ~(target_addr_t)0xfff) + pageOffset;

	// ldr x17, [x16, #imm12 * 8]
	if ((code[1] & 0xffc003ff) != 0xf9400211)
		return B_BAD_VALUE;
	target_addr_t slot = page + ((code[1] >> 10) & 0xfff) * 8;

	target_addr_t target;
	if (fTeamMemory->ReadMemory(slot, &target, sizeof(target))
			!= sizeof(target)) {
		return B_BAD_VALUE;
	}

	_targetAddress = target;
	return B_OK;
}


status_t
ArchitectureArm64::GetWatchpointDebugCapabilities(int32& _maxRegisterCount,
	int32& _maxBytesPerRegister, uint8& _watchpointCapabilityFlags)
{
	// the kernel does not program the hardware watchpoints (yet)
	_maxRegisterCount = 0;
	_maxBytesPerRegister = 0;
	_watchpointCapabilityFlags = 0;
	return B_OK;
}


status_t
ArchitectureArm64::GetReturnAddressLocation(StackFrame* frame,
	target_size_t valueSize, ValueLocation*& _location)
{
	// AAPCS64: values up to 16 bytes come back in x0 (and x1); larger ones
	// are written to memory at x8, which is not preserved past the return.
	if (valueSize > 16)
		return B_UNSUPPORTED;

	ValueLocation* location = new(std::nothrow) ValueLocation(IsBigEndian());
	if (location == NULL)
		return B_NO_MEMORY;
	BReference<ValueLocation> locationReference(location, true);

	ValuePieceLocation piece;
	piece.SetSize(valueSize > 8 ? 8 : valueSize);
	piece.SetToRegister(ARM64_REGISTER_X0);
	if (!location->AddPiece(piece))
		return B_NO_MEMORY;

	if (valueSize > 8) {
		ValuePieceLocation highPiece;
		highPiece.SetSize(valueSize - 8);
		highPiece.SetToRegister(ARM64_REGISTER_X0 + 1);
		if (!location->AddPiece(highPiece))
			return B_NO_MEMORY;
	}

	_location = locationReference.Detach();
	return B_OK;
}


void
ArchitectureArm64::_AddRegister(int32 index, const char* name,
	uint32 bitSize, uint32 valueType, register_type type, bool calleePreserved)
{
	if (!fRegisters.Add(Register(index, name, bitSize, valueType, type,
			calleePreserved))) {
		throw std::bad_alloc();
	}
}


void
ArchitectureArm64::_AddIntegerRegister(int32 index, const char* name,
	uint32 valueType, register_type type, bool calleePreserved)
{
	_AddRegister(index, name, 8 * BVariant::SizeOfType(valueType), valueType,
		type, calleePreserved);
}


void
ArchitectureArm64::_AddSIMDRegister(int32 index, const char* name,
	bool calleePreserved)
{
	_AddRegister(index, name, 128, B_RAW_TYPE, REGISTER_TYPE_GENERAL_PURPOSE,
		calleePreserved);
}


bool
ArchitectureArm64::_HasFunctionPrologue(FunctionDebugInfo* function) const
{
	if (function == NULL || function->Size() < kFunctionPrologueSize)
		return false;

	uint32 code[2];
	if (fTeamMemory->ReadMemory(function->Address(), code, sizeof(code))
			!= sizeof(code)) {
		return false;
	}

	// stp x29, x30, [sp, #-N]!  then  mov x29, sp
	return (code[0] & 0xffc07fff) == 0xa9807bfd && code[1] == 0x910003fd;
}
