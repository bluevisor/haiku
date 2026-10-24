/*
 * Copyright 2019 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "arch_elf.h"
#include "elf_tls.h"
#include "runtime_loader_private.h"

#include <runtime_loader.h>


//#define TRACE_RLD
#ifdef TRACE_RLD
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


/*	The argument half of a TLS descriptor.

	A descriptor is two words and the second one is ours to define, so it
	points at this: the module whose TLS block holds the variable and the
	offset within that block. Haiku resolves those lazily per thread, which is
	why the pair has to survive until the first access rather than being
	folded into an address here.
*/
struct tlsdesc_arg {
	unsigned	module;
	addr_t		offset;
};


extern "C" void __haiku_tlsdesc_resolve();


extern "C" void*
__haiku_tlsdesc_lookup(struct tlsdesc_arg* arg)
{
	return get_tls_address(arg->module, arg->offset);
}


static status_t
relocate_rela(image_t* rootImage, image_t* image, Elf64_Rela* rel,
	size_t relLength, SymbolLookupCache* cache)
{
	for (size_t i = 0; i < relLength / sizeof(Elf64_Rela); i++) {
		int type = ELF64_R_TYPE(rel[i].r_info);
		int symIndex = ELF64_R_SYM(rel[i].r_info);
		Elf64_Addr symAddr = 0;
		image_t* symbolImage = NULL;

		// Resolve the symbol, if any.
		if (symIndex != 0) {
			Elf64_Sym* sym = SYMBOL(image, symIndex);

			status_t status = resolve_symbol(rootImage, image, sym, cache,
				&symAddr, &symbolImage);
			if (status != B_OK) {
				TRACE(("resolve symbol \"%s\" returned: %" B_PRId32 "\n",
					SYMNAME(image, sym), status));
				printf("resolve symbol \"%s\" returned: %" B_PRId32 "\n",
					SYMNAME(image, sym), status);
				return status;
			}
		}

		// Address of the relocation.
		Elf64_Addr relocAddr = image->regions[0].delta + rel[i].r_offset;

		// Calculate the relocation value.
		Elf64_Addr relocValue;
		switch (type) {
			case R_AARCH64_NONE:
				continue;
			case R_AARCH64_ABS64:
			case R_AARCH64_GLOB_DAT:
			case R_AARCH64_JUMP_SLOT:
				relocValue = symAddr + rel[i].r_addend;
				break;
			case R_AARCH64_RELATIVE:
				relocValue = image->regions[0].delta + rel[i].r_addend;
				break;
			case R_AARCH64_TLS_DTPMOD64:
				relocValue = symbolImage == NULL
							? image->dso_tls_id : symbolImage->dso_tls_id;
				break;
			case R_AARCH64_TLS_DTPREL64:
				relocValue = symAddr;
				break;
			case R_AARCH64_TLSDESC:
			{
				// Two words rather than one, so this writes them itself and
				// skips the store below. clang uses this form for the general
				// and local dynamic models on AArch64 and offers no way to ask
				// for the older __tls_get_addr sequence, so without it nothing
				// built with clang that has a thread_local can be loaded.
				struct tlsdesc_arg* arg
					= (struct tlsdesc_arg*)malloc(sizeof(struct tlsdesc_arg));
				if (arg == NULL)
					return B_NO_MEMORY;
				arg->module = symbolImage == NULL
					? image->dso_tls_id : symbolImage->dso_tls_id;
				arg->offset = symAddr + rel[i].r_addend;

				((Elf64_Addr*)relocAddr)[0]
					= (Elf64_Addr)&__haiku_tlsdesc_resolve;
				((Elf64_Addr*)relocAddr)[1] = (Elf64_Addr)arg;
				continue;
			}
			default:
				TRACE(("unhandled relocation type %d\n", type));
				return B_BAD_DATA;
		}

		*(Elf64_Addr *)relocAddr = relocValue;
	}

	return B_OK;
}


status_t
arch_relocate_image(image_t *rootImage, image_t *image,
	SymbolLookupCache* cache)
{
	status_t status;

	// No REL on arm64.

	// Perform RELA relocations.
	if (image->rela) {
		status = relocate_rela(rootImage, image, image->rela, image->rela_len,
			cache);
		if (status != B_OK)
			return status;
	}

	// PLT relocations (they are RELA on arm64).
	if (image->pltrel) {
		status = relocate_rela(rootImage, image, (Elf64_Rela*)image->pltrel,
			image->pltrel_len, cache);
		if (status != B_OK)
			return status;
	}

	return B_OK;
}
