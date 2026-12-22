; C_game::TickShoot. The native stack is aligned for a call at each gate.
; Keep shooter and static exclusions in place until the SDK returns.
EXTERN mml_engine_bullet_ray:PROC
EXTERN mml_engine_bullet_shape:PROC
EXTERN Hf1BulletOriginal:QWORD
EXTERN Hf1BulletReturn:QWORD
EXTERN Hf1TerminalOriginal:QWORD
EXTERN Hf1PartOriginal:QWORD
EXTERN Hf1PartReturn:QWORD

.code
Hf1BulletGate PROC FRAME
    sub rsp, 50h
    .allocstack 50h
    .endprolog
    mov rcx, r13
    mov edx, esi
    lea r8, [rsp+50h+78h]
    lea r9, [rsp+50h+68h]
    lea rax, [rbp-60h]
    mov [rsp+20h], rax
    lea rax, [rbp+30h]
    mov [rsp+28h], rax
    lea rax, [rsp+40h]
    mov [rsp+30h], rax
    call mml_engine_bullet_ray
    mov ecx, [rsp+4ch]
    cmp ecx, 0c0000000h
    je nativeRay
    test ecx, ecx
    js passed
    ; A provider consumed this segment. Replace all three locals as
    ; well as the squared limit used by the normal retirement test.
    movss xmm15, dword ptr [rsp+40h]
    mov edx, [rsp+44h]
    mov [rbp-70h], edx
    mov edx, [rsp+48h]
    mov [rbp-30h], edx
    movd xmm8, ecx
    mov [rbp+28h], ecx
passed:
    add rsp, 50h
    jmp Hf1BulletReturn
nativeRay:
    add rsp, 50h
    jmp Hf1BulletOriginal
Hf1BulletGate ENDP

; The last metre is clipped by the SDK for a registered dead body.
; Preserve the native shooter/target filter between these two gates.
Hf1TerminalGate PROC FRAME
    sub rsp, 30h
    .allocstack 30h
    .endprolog
    mov [rsp+20h], rcx
    mov rcx, r14
    call mml_engine_bullet_shape
    mov rcx, [rsp+20h]
    test eax, eax
    jz normalLimit
    xor ecx, ecx
normalLimit:
    add rsp, 30h
    jmp Hf1TerminalOriginal
Hf1TerminalGate ENDP

Hf1PartGate PROC FRAME
    sub rsp, 20h
    .allocstack 20h
    .endprolog
    mov rcx, r14
    call mml_engine_bullet_shape
    test eax, eax
    jz normalPart
    ; EAX = nonzero. HitsShapeOf supplies the external capsule index.
    add rsp, 20h
    jmp Hf1PartReturn
normalPart:
    add rsp, 20h
    jmp Hf1PartOriginal
Hf1PartGate ENDP
END
