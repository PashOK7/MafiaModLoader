; One entry shared by the x64 engine host's native hook_mid links.
; The per-link leaf has saved RAX at [rsp] and passed its MidEntry in RAX.
; Slots below mirror MmlMidContext64. Windows x64 does not reserve a red zone.
option casemap:none
EXTERN mml_mid_dispatch_x64:PROC
EXTERN mml_mid_vector_mask:DWORD
PUBLIC mml_mid_entry_x64

.code
mml_mid_entry_x64 PROC
    pushfq
    push qword ptr [rsp + 8]    ; interrupted RAX. Its first slot becomes RIP
    push rcx
    push rdx
    push rbx
    push rsp                   ; the dispatcher replaces this with the original RSP
    push rbp
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    lea rbx, [rsp - 40]        ; space for the legacy prefix, RBX is nonvolatile
    mov rcx, rax
    mov rsp, rbx
    and rsp, -64
    sub rsp, 0b40h             ; home space and aligned area for up to 0xb00 bytes
    cld
    mov eax, mml_mid_vector_mask
    test eax, eax
    jz legacy_save
    xor edx, edx
    ; XRSTOR requires the unused header bits and reserved bytes to be zero.
    mov [rsp+240h], rdx
    mov [rsp+248h], rdx
    mov [rsp+250h], rdx
    mov [rsp+258h], rdx
    mov [rsp+260h], rdx
    mov [rsp+268h], rdx
    mov [rsp+270h], rdx
    mov [rsp+278h], rdx
    xsave64 [rsp+40h]
    jmp invoke_mod
legacy_save:
    fxsave64 [rsp+40h]
invoke_mod:
    fninit
    mov dword ptr [rsp+20h], 1f80h
    ldmxcsr [rsp+20h]
    mov rdx, rbx
    call mml_mid_dispatch_x64
    mov eax, mml_mid_vector_mask
    test eax, eax
    jz legacy_restore
    xor edx, edx
    xrstor64 [rsp+40h]
    jmp restore_context
legacy_restore:
    fxrstor64 [rsp+40h]
restore_context:
    lea rsp, [rbx+40]
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    lea rsp, [rsp+8]
    pop rbx
    pop rdx
    pop rcx
    pop rax
    popfq
    lea rsp, [rsp+8]
    jmp qword ptr [rsp-8]      ; resume without an unmatched return
mml_mid_entry_x64 ENDP
END
