; Run a thread body on a caller-provided stack.
;
;   void win_call_on_stack(void* stackTop, void* (*entry)(void*), void* arg);
;
; The guest OSThreads run on stacks allocated from the emulated low pool
; (0xA0000000), because the game's own stack bookkeeping and the port's native
; range checks expect that address.  Windows always creates a thread with a
; stack of its own, so the entry stub switches RSP to the low stack for the
; body and switches back when (if) it returns.
;
; x64 Windows ABI: RSP is 16-byte aligned at the call instruction, the callee
; sees RSP % 16 == 8, and every call reserves 32 bytes of shadow space.

_TEXT SEGMENT

PUBLIC win_call_on_stack

win_call_on_stack PROC
    push    rbp
    push    rbx
    push    rsi
    push    rdi
    mov     rbp, rsp            ; the thread's original stack
    and     rcx, -16            ; stackTop, rounded down to 16 bytes
    mov     rsp, rcx
    sub     rsp, 32             ; shadow space for the call
    mov     rax, rdx            ; entry
    mov     rcx, r8             ; arg
    call    rax
    mov     rsp, rbp
    pop     rdi
    pop     rsi
    pop     rbx
    pop     rbp
    ret
win_call_on_stack ENDP

_TEXT ENDS
END
