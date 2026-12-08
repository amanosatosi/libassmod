#ifndef ASS_TESS_ALIGNMENT_H
#define ASS_TESS_ALIGNMENT_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#define TESS_ALIGNOF(type) __alignof(type)
#elif defined(__GNUC__) || defined(__clang__)
#define TESS_ALIGNOF(type) __alignof__(type)
#else
#define TESS_ALIGNOF(type) offsetof(struct { char padding; type value; }, value)
#endif

#define TESS_STATIC_ASSERT(name, condition) typedef char name[(condition) ? 1 : -1]
#define TESS_ALIGN_UP(size, alignment) (((size) + (alignment) - 1) & ~((size_t) (alignment) - 1))
#define TESS_IS_ALIGNED(ptr, alignment) ((uintptr_t) (ptr) % (alignment) == 0)

typedef union {
    jmp_buf jump;
    long double number;
    void *pointer;
    int64_t integer;
} TessAllocationAlignment;

/* The Windows x64 CRT saves XMM registers in the jump buffer. Its ABI
 * requires 16 bytes even on compilers where long double aligns to eight. */
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#define TESS_ABI_JUMP_ALIGNMENT 16
#else
#define TESS_ABI_JUMP_ALIGNMENT 1
#endif

enum {
    TESS_JUMP_ALIGNMENT = TESS_ALIGNOF(jmp_buf) > TESS_ABI_JUMP_ALIGNMENT ?
        TESS_ALIGNOF(jmp_buf) : TESS_ABI_JUMP_ALIGNMENT,
    TESS_ALLOC_ALIGNMENT = TESS_ALIGNOF(TessAllocationAlignment) > TESS_JUMP_ALIGNMENT ?
        TESS_ALIGNOF(TessAllocationAlignment) : TESS_JUMP_ALIGNMENT,
};

TESS_STATIC_ASSERT(tess_allocation_alignment_power_of_two,
                   !(TESS_ALLOC_ALIGNMENT & (TESS_ALLOC_ALIGNMENT - 1)));

#endif
