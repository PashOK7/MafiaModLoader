; Synthetic callers for the actual Hf1 adapter branches. Valid references
; reach the fixture's original code. No game images or window are needed.
.code
PUBLIC ProbeFirst, ProbeFirstPoint, ProbeSecond, ProbeSecondPoint
PUBLIC ProbeCrouch, ProbeCrouchResult, ProbeNormal, ProbeNormalResult

; Mission, path, output {first width, second width, x, z}.
ProbeWaypoint PROC FRAME
    push rbx
    .pushreg rbx
    push r12
    .pushreg r12
    push r13
    .pushreg r13
    .endprolog
    mov rax, rcx
    mov rbx, rdx
    mov r9, [rbx+18h]
    mov ecx, [r9+34h]
    imul r12, rcx, 34
ProbeFirst LABEL NEAR
    mov r13, [rax+40h]
    mov r13, [r13+8]
    movzx eax, word ptr [r13+r12+10h]
    cvtsi2ss xmm2, eax
ProbeFirstPoint LABEL NEAR
    movss dword ptr [r8], xmm2
    xorps xmm2, xmm2
ProbeSecond LABEL NEAR
    movzx eax, word ptr [r13+r12+10h]
    cvtsi2ss xmm2, eax
ProbeSecondPoint LABEL NEAR
    movss dword ptr [r8+4], xmm2
    mov eax, [r13+r12]
    mov [r8+8], eax
    mov eax, [r13+r12+8]
    mov [r8+12], eax
    pop r13
    pop r12
    pop rbx
    ret
ProbeWaypoint ENDP

; A valid actor returns the fixture frame. Missing references must
; reach the result branch with a null frame and leave the reader alone.
ProbeAim PROC FRAME
    push rbx
    .pushreg rbx
    sub rsp, 20h
    .allocstack 20h
    .endprolog
    mov rbx, rdx
    mov rax, rcx
    test r8d, r8d
    jnz ProbeNormal
ProbeCrouch LABEL NEAR
    mov rax, [rax+88h]
ProbeCrouchResult LABEL NEAR
    jmp done
ProbeNormal LABEL NEAR
    mov rax, [rax+88h]
ProbeNormalResult LABEL NEAR
done:
    add rsp, 20h
    pop rbx
    ret
ProbeAim ENDP
END
