; C_car::Update has already checked entry protection and speed. RDI is
; the car and EBX the native seat count. Both continuations set flags
; before reading them. The caller has a 16-byte aligned stack here.
EXTERN Hf1SupportOriginal:QWORD
EXTERN Hf1SupportPass:QWORD
EXTERN Hf1SupportForEntry:PROC
.code
Hf1SupportGate PROC FRAME
    sub rsp, 0c0h
    .allocstack 0c0h
    .endprolog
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
    mov rcx, rdi
    call Hf1SupportForEntry
    test eax, eax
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
    lea rsp, [rsp+0c0h]
    jnz supported
    jmp Hf1SupportOriginal
supported:
    jmp Hf1SupportPass
Hf1SupportGate ENDP
END
