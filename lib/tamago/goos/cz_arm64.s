#include "textflag.h"

// The kernel has already initialized the CPU and provided a private boot stack.
TEXT ·CPUInit(SB),NOSPLIT|NOFRAME,$0
	B _rt0_tamago_start(SB)

TEXT ·invoke(SB),NOSPLIT,$0-24
	MOVD op+0(FP), R0
	MOVD arg+8(FP), R1
	MOVD ·RamStart(SB), R2
	MOVD (R2), R3
	CALL (R3)
	MOVD R0, ret+16(FP)
	RET
