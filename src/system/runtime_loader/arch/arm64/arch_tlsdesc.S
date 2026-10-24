/*
 * Copyright 2026, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */

/*	TLS descriptor resolver.

	clang emits TLSDESC relocations for the general and local dynamic TLS
	models on AArch64; it has no option to fall back to the older
	__tls_get_addr sequence, which is what GCC emits and what this loader
	handled until now. The access sequence the compiler generates is

		adrp	x0, :tlsdesc:var
		ldr	x1, [x0, #:tlsdesc_lo12:var]
		add	x0, x0, :tlsdesc_lo12:var
		blr	x1
		mrs	x1, tpidr_el0
		add	x0, x1, x0

	so the descriptor is two words, the loader fills in [0] with the address
	of this function and [1] with an argument for it, and this function
	returns in x0 the offset of the variable from the thread pointer.

	Haiku allocates a thread's TLS blocks lazily, so the answer is not known
	until the first access and this has to call into C. The calling
	convention here is not the ordinary one: everything except x0 has to come
	back unchanged, because the compiler assumed only x0 would be touched.
	The C function it calls preserves the callee-saved registers on its own,
	so what has to be saved here is the caller-saved set: x1-x18, the link
	register, and the vector registers a C function may use.

	tpidr_el0 on Haiku addresses the TLS slot array rather than an ELF thread
	pointer, but that does not matter: the caller computes tpidr_el0 + result,
	so returning address - tpidr_el0 lands on the variable whatever the
	register happens to point at.
*/

#define FUNCTION(x) .global x; .type x,%function; x

.text

FUNCTION(__haiku_tlsdesc_resolve):
	// Link register and frame pointer.
	stp		x29, x30, [sp, #-16]!
	mov		x29, sp

	// Caller-saved general purpose registers, x1 through x18.
	stp		x1, x2, [sp, #-16]!
	stp		x3, x4, [sp, #-16]!
	stp		x5, x6, [sp, #-16]!
	stp		x7, x8, [sp, #-16]!
	stp		x9, x10, [sp, #-16]!
	stp		x11, x12, [sp, #-16]!
	stp		x13, x14, [sp, #-16]!
	stp		x15, x16, [sp, #-16]!
	stp		x17, x18, [sp, #-16]!

	// Caller-saved vector registers. q8-q15 are callee-saved in their low
	// 64 bits only, but a C function that touches them saves them itself,
	// so q0-q7 and q16-q31 are what is left to preserve here.
	stp		q0, q1, [sp, #-32]!
	stp		q2, q3, [sp, #-32]!
	stp		q4, q5, [sp, #-32]!
	stp		q6, q7, [sp, #-32]!
	stp		q16, q17, [sp, #-32]!
	stp		q18, q19, [sp, #-32]!
	stp		q20, q21, [sp, #-32]!
	stp		q22, q23, [sp, #-32]!
	stp		q24, q25, [sp, #-32]!
	stp		q26, q27, [sp, #-32]!
	stp		q28, q29, [sp, #-32]!
	stp		q30, q31, [sp, #-32]!

	// x0 still holds the descriptor; the argument the loader stored is the
	// second word.
	ldr		x0, [x0, #8]
	bl		__haiku_tlsdesc_lookup

	// Hand back an offset from the thread pointer rather than an address.
	mrs		x1, tpidr_el0
	sub		x0, x0, x1

	ldp		q30, q31, [sp], #32
	ldp		q28, q29, [sp], #32
	ldp		q26, q27, [sp], #32
	ldp		q24, q25, [sp], #32
	ldp		q22, q23, [sp], #32
	ldp		q20, q21, [sp], #32
	ldp		q18, q19, [sp], #32
	ldp		q16, q17, [sp], #32
	ldp		q6, q7, [sp], #32
	ldp		q4, q5, [sp], #32
	ldp		q2, q3, [sp], #32
	ldp		q0, q1, [sp], #32

	ldp		x17, x18, [sp], #16
	ldp		x15, x16, [sp], #16
	ldp		x13, x14, [sp], #16
	ldp		x11, x12, [sp], #16
	ldp		x9, x10, [sp], #16
	ldp		x7, x8, [sp], #16
	ldp		x5, x6, [sp], #16
	ldp		x3, x4, [sp], #16
	ldp		x1, x2, [sp], #16

	ldp		x29, x30, [sp], #16
	ret
