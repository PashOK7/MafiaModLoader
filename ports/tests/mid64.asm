; Controlled, process-local fixture for the x64 SDK hook chain.
option casemap:none
PUBLIC probe_mid, probe_site, probe_skip, probe_clobber, probe_vector
.code
probe_mid PROC
    mov rax, rcx
    mov r11d, 10
    cmp rax, rcx
probe_site LABEL BYTE
    lea rax, [rax + r11 + 12h]
    jnz lost_flags
    cvttsd2si rdx, xmm1
    add rax, rdx
    ret
lost_flags:
    xor eax, eax
    ret
probe_skip LABEL BYTE
    lea rax, [rcx + 5]
    ret
probe_mid ENDP
; Keep x87 ST(0) live across both callbacks. On AVX systems also exercise
; the upper lanes of YMM3. The fixture itself makes no call to C here.
probe_vector PROC FRAME
    sub rsp, 38h
    .allocstack 38h
    .endprolog
    mov [rsp+20h], r8
    mov [rsp+28h], r9d
    fld1
    test r9d, r9d
    jz vector_call
    vmovdqu ymm3, ymmword ptr [r8]
vector_call:
    call probe_mid
    mov r8, [rsp+20h]
    fstp qword ptr [r8+20h]
    cmp dword ptr [rsp+28h], 0
    jz vector_done
    vmovdqu ymmword ptr [r8], ymm3
    vzeroupper
vector_done:
    add rsp, 38h
    ret
probe_vector ENDP
probe_clobber PROC
    fninit
    test ecx, ecx
    jz clobber_sse
    vzeroupper
clobber_sse:
    pxor xmm1, xmm1
    xor r11d, r11d
    ret
probe_clobber ENDP
END
