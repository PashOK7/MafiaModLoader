; G_Camera::Tick and WantPos on Hf1. The input triples are local to
; the camera target. Preserve all call-clobbered state across C++, then
; publish only the live outputs of the original arithmetic interval.
EXTERN Hf1TickTeb:QWORD
EXTERN Hf1Follow:PROC

RestoreView MACRO
    mov rax, [rsp+20h]
    mov rcx, [rsp+28h]
    mov rdx, [rsp+30h]
    mov r8, [rsp+38h]
    mov r9, [rsp+40h]
    mov r10, [rsp+48h]
    mov r11, [rsp+50h]
    movaps xmm0, [rsp+60h]
    movaps xmm1, [rsp+70h]
    movaps xmm2, [rsp+80h]
    movaps xmm3, [rsp+90h]
    movaps xmm4, [rsp+0a0h]
    movaps xmm5, [rsp+0b0h]
ENDM

ViewGate MACRO suffix, site
    LOCAL pass, decline
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    pop rax
    jne pass
    sub rsp, 0e8h
    mov [rsp+20h], rax
    mov [rsp+28h], rcx
    mov [rsp+30h], rdx
    mov [rsp+38h], r8
    mov [rsp+40h], r9
    mov [rsp+48h], r10
    mov [rsp+50h], r11
    movaps [rsp+60h], xmm0
    movaps [rsp+70h], xmm1
    movaps [rsp+80h], xmm2
    movaps [rsp+90h], xmm3
    movaps [rsp+0a0h], xmm4
    movaps [rsp+0b0h], xmm5

    ; The original frame begins at rsp+f0h. The two work triples
    ; begin at rsp+c0h and rsp+d0h.
    lea r8, [rsp+0c0h]
    IF site EQ 0
        movss DWORD PTR [r8], xmm13
        movss DWORD PTR [r8+4], xmm14
        movss DWORD PTR [r8+8], xmm2
        movsd xmm0, QWORD PTR [rsp+140h]
        movsd QWORD PTR [r8+10h], xmm0
        movss xmm0, DWORD PTR [rsp+148h]
        movss DWORD PTR [r8+18h], xmm0
        movss xmm3, DWORD PTR [rbp+90h]
    ELSE
        IF site EQ 1
            movss DWORD PTR [r8], xmm1
            movss DWORD PTR [r8+4], xmm10
            movss DWORD PTR [r8+8], xmm7
        ELSEIF site EQ 2
            movss DWORD PTR [r8], xmm7
            movss DWORD PTR [r8+4], xmm3
            movss DWORD PTR [r8+8], xmm6
        ELSEIF site EQ 3
            movaps xmm4, xmm8
            subss xmm4, xmm0
            movss DWORD PTR [r8], xmm1
            movss DWORD PTR [r8+4], xmm4
            movss DWORD PTR [r8+8], xmm7
        ELSEIF site EQ 4
            movsd xmm0, QWORD PTR [rsp+150h]
            movsd QWORD PTR [r8], xmm0
            movss xmm1, DWORD PTR [rsp+158h]
            movss DWORD PTR [r8+8], xmm1
        ELSE
            IF site EQ 5
                movss DWORD PTR [r8], xmm0
            ELSE
                movss DWORD PTR [r8], xmm1
            ENDIF
            mov QWORD PTR [r8+4], 0
            movss xmm0, DWORD PTR [rbp+70h]
            movss DWORD PTR [r8+0ch], xmm0
        ENDIF
        movss xmm3, DWORD PTR [rsp+128h]
    ENDIF
    mov rcx, rdi
    mov edx, site
    call Hf1Follow
    test eax, eax
    jz decline
    RestoreView
    IF site EQ 0
        movss xmm13, DWORD PTR [rsp+0c0h]
        movss xmm14, DWORD PTR [rsp+0c4h]
        movss xmm2, DWORD PTR [rsp+0c8h]
        movss xmm8, DWORD PTR [rsp+0cch]
        movss DWORD PTR [rsp+130h], xmm13
        movss DWORD PTR [rsp+134h], xmm14
        movss DWORD PTR [rsp+138h], xmm2
        movsd xmm1, QWORD PTR [rsp+0d0h]
        movsd QWORD PTR [rsp+140h], xmm1
        movss xmm0, DWORD PTR [rsp+0d8h]
        movss DWORD PTR [rsp+148h], xmm0
    ELSEIF site EQ 1
        movss xmm11, DWORD PTR [rsp+0c0h]
        movss xmm13, DWORD PTR [rsp+0c4h]
        movss xmm9, DWORD PTR [rsp+0c8h]
        movss DWORD PTR [rsp+130h], xmm11
        movss DWORD PTR [rsp+134h], xmm13
        movss DWORD PTR [rsp+138h], xmm9
        movaps xmm2, xmm11
        mulss xmm2, xmm2
    ELSEIF site EQ 2
        movss xmm8, DWORD PTR [rsp+0c4h]
        movss DWORD PTR [rsp+134h], xmm8
        movss xmm1, DWORD PTR [rsp+0d8h]
    ELSEIF site EQ 3
        movss xmm6, DWORD PTR [rsp+0c0h]
        movss xmm11, DWORD PTR [rsp+0c4h]
        movss xmm10, DWORD PTR [rsp+0c8h]
        movss DWORD PTR [rsp+130h], xmm6
        movss DWORD PTR [rsp+134h], xmm11
        movss DWORD PTR [rsp+138h], xmm10
        movaps xmm2, xmm6
        mulss xmm2, xmm2
    ELSEIF site EQ 4
        movss xmm0, DWORD PTR [rsp+0c0h]
        movss xmm4, DWORD PTR [rsp+0c8h]
        movss DWORD PTR [rsp+150h], xmm0
        mov DWORD PTR [rsp+154h], 3f800000h
        mov rbx, [rdi+8]
        lea rcx, [rbx+60h]
        lea rdx, [rsp+130h]
        lea r8, [rsp+150h]
    ELSEIF site EQ 5
        movss xmm10, DWORD PTR [rsp+0c0h]
        movaps xmm0, xmm8
        movaps xmm1, xmm7
        mulss xmm0, xmm0
        mulss xmm1, xmm1
    ELSE
        movss xmm8, DWORD PTR [rsp+0c0h]
        movaps xmm0, xmm6
        movaps xmm1, xmm7
        mulss xmm0, xmm0
        mulss xmm1, xmm1
    ENDIF
    add rsp, 0e8h
    popfq
    jmp Hf1Next&suffix
decline:
    RestoreView
    add rsp, 0e8h
pass:
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

.code
ViewGate FootView, 0
ViewGate BehindView, 1
ViewGate AroundView, 2
ViewGate VelocityView, 3
ViewGate CabinView, 4
ViewGate BehindPitch, 5
ViewGate VelocityPitch, 6
END
