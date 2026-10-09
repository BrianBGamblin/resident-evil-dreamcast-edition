! ctx_swap.S - cooperative context switch for the game's task scheduler (SH4).
!
!   void re1_ctx_swap(void** saveSp, void* loadSp);
!
! Pushes the callee-saved registers on the current stack, stores the stack
! pointer in *saveSp, loads loadSp and pops the same frame from it. A new task
! is started by hand-building that frame with its entry point in the pr slot
! (TaskScheduler.cpp, TaskSwitch_Start).
!
! Frame, lowest address first (13 words):
!   fpscr, fr15, fr14, fr13, fr12, pr, r14, r13, r12, r11, r10, r9, r8

    .text
    .align 2
    .globl _re1_ctx_swap
_re1_ctx_swap:
    mov.l   r8, @-r15
    mov.l   r9, @-r15
    mov.l   r10, @-r15
    mov.l   r11, @-r15
    mov.l   r12, @-r15
    mov.l   r13, @-r15
    mov.l   r14, @-r15
    sts.l   pr, @-r15
    fmov.s  fr12, @-r15
    fmov.s  fr13, @-r15
    fmov.s  fr14, @-r15
    fmov.s  fr15, @-r15
    sts.l   fpscr, @-r15
    mov.l   r15, @r4

    mov     r5, r15
    lds.l   @r15+, fpscr
    fmov.s  @r15+, fr15
    fmov.s  @r15+, fr14
    fmov.s  @r15+, fr13
    fmov.s  @r15+, fr12
    lds.l   @r15+, pr
    mov.l   @r15+, r14
    mov.l   @r15+, r13
    mov.l   @r15+, r12
    mov.l   @r15+, r11
    mov.l   @r15+, r10
    mov.l   @r15+, r9
    rts
    mov.l   @r15+, r8
