; The reviewed Hf1 comparisons are in the middle of I3D_driver::Render
; and its sector loop. Preserve every register. The original trampolines
; re-establish flags, and the two taken branches consume no incoming flags.
EXTERN Hf1OriginalCull:QWORD
EXTERN Hf1CullNormals:QWORD
EXTERN Hf1CullDistances:QWORD
EXTERN Hf1CullFlags:QWORD
EXTERN Hf1ShadowPlanes:QWORD
EXTERN Hf1OriginalAudio:QWORD
EXTERN Hf1OriginalLens:QWORD
EXTERN Hf1AfterAudio:QWORD
EXTERN Hf1NextVisual:QWORD
EXTERN Hf1InCallback:QWORD
EXTERN Hf1Auxiliary:DWORD
EXTERN Hf1AudioMain:DWORD
EXTERN Hf1AudioSkipped:DWORD

.code
Hf1ViewAudio PROC
    cmp Hf1Auxiliary, 0
    jne skip_audio
    push rax
    mov rax, Hf1InCallback
    cmp byte ptr [rax], 0
    pop rax
    jne original_audio
    inc Hf1AudioMain
original_audio:
    jmp Hf1OriginalAudio
skip_audio:
    inc Hf1AudioSkipped
    jmp Hf1AfterAudio
Hf1ViewAudio ENDP

Hf1ViewLens PROC
    cmp eax, 534E454Ch        ; I3D_VISUAL_LENSF
    jne original_visual
    cmp Hf1Auxiliary, 0
    je original_visual
    jmp Hf1NextVisual
original_visual:
    jmp Hf1OriginalLens
Hf1ViewLens ENDP

; The next instruction after the sector test stores VFds[4] from xmm1.
; Retain that store. Neither a near nor a backdrop traversal uses our lens.
Hf1ViewCull PROC
    cmp Hf1Auxiliary, 2
    jne original_cull
    push rax
    push rdx
    mov rax, Hf1CullFlags
    cmp dword ptr [rax], 1000h
    je default_planes
    cmp dword ptr [rax], 4000h
    je default_planes
    mov rax, Hf1ShadowPlanes
    mov rdx, Hf1CullNormals
    movups xmm1, xmmword ptr [rax]
    movups xmmword ptr [rdx], xmm1
    movups xmm1, xmmword ptr [rax+16]
    movups xmmword ptr [rdx+16], xmm1
    movups xmm1, xmmword ptr [rax+32]
    movups xmmword ptr [rdx+32], xmm1
    movq xmm1, qword ptr [rax+48]
    movq qword ptr [rdx+48], xmm1
    movd xmm1, dword ptr [rax+56]
    movd dword ptr [rdx+56], xmm1
    mov rdx, Hf1CullDistances
    movups xmm1, xmmword ptr [rax+60]
    movups xmmword ptr [rdx], xmm1
    movss xmm1, dword ptr [rax+76]
default_planes:
    pop rdx
    pop rax
original_cull:
    jmp Hf1OriginalCull
Hf1ViewCull ENDP
END
