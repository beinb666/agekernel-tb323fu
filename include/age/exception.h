#ifndef AGE_EXCEPTION_H
#define AGE_EXCEPTION_H

#define AGE_EXCEPTION_X0_OFFSET 0
#define AGE_EXCEPTION_SP_OFFSET 248
#define AGE_EXCEPTION_ELR_OFFSET 256
#define AGE_EXCEPTION_SPSR_OFFSET 264
#define AGE_EXCEPTION_ESR_OFFSET 272
#define AGE_EXCEPTION_FAR_OFFSET 280
#define AGE_EXCEPTION_VECTOR_OFFSET 288
#define AGE_EXCEPTION_FRAME_SIZE 304
#define AGE_MODULE_CALL_FRAME_SIZE 112
#define AGE_EXECUTION_RESULT_OFFSET 128

#define AGE_EXCEPTION_CURRENT_SPX_SYNC 4
#define AGE_EXCEPTION_CURRENT_SPX_IRQ 5

#ifndef __ASSEMBLER__

#include "age/types.h"

struct age_exception_frame {
    uint64_t x[31];
    uint64_t sp;
    uint64_t elr;
    uint64_t spsr;
    uint64_t esr;
    uint64_t far;
    uint64_t vector;
    uint64_t reserved;
};

_Static_assert(offsetof(struct age_exception_frame, sp) ==
                   AGE_EXCEPTION_SP_OFFSET,
               "Arrogance exception SP offset changed");
_Static_assert(offsetof(struct age_exception_frame, elr) ==
                   AGE_EXCEPTION_ELR_OFFSET,
               "Arrogance exception ELR offset changed");
_Static_assert(offsetof(struct age_exception_frame, vector) ==
                   AGE_EXCEPTION_VECTOR_OFFSET,
               "Arrogance exception vector offset changed");
_Static_assert(sizeof(struct age_exception_frame) ==
                   AGE_EXCEPTION_FRAME_SIZE,
               "Arrogance exception frame layout changed");

#endif

#endif
