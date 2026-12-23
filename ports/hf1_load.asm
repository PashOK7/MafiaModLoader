; C_I3D_cache::Open, immediately after removal of the destination.
; At all three sites RSP is aligned with 32 bytes of outgoing space,
; no flags or volatile registers are live. Hf1 retains the cache in R15
; and the requested name in R12. The hit path expects a byte offset in RSI.
EXTERN Hf1ResourceLookup:PROC
EXTERN Hf1ResourceResult:PROC
EXTERN Hf1ScanOriginal:QWORD
EXTERN Hf1CacheHit:QWORD
EXTERN Hf1CacheMiss:QWORD

.code
Hf1CacheScan PROC
    mov rcx, r15
    mov rdx, r12
    call Hf1ResourceLookup
    cmp rax, -2
    je use_original
    cmp rax, -1
    je not_found
    mov rsi, rax
    jmp Hf1CacheHit
not_found:
    jmp Hf1CacheMiss
use_original:
    jmp Hf1ScanOriginal
Hf1CacheScan ENDP

; Verification builds run the original search and compare the selected
; slot (including a native miss) before the game consumes the result.
Hf1VerifyHit PROC
    mov rcx, rsi
    call Hf1ResourceResult
    jmp Hf1CacheHit
Hf1VerifyHit ENDP

Hf1VerifyMiss PROC
    mov rcx, -1
    call Hf1ResourceResult
    jmp Hf1CacheMiss
Hf1VerifyMiss ENDP

; I3D_sound::Open has already released any previous voice. Keep the
; driver's own source selection, AddRef, creation and error paths.
; R8 holds the driver and R12 holds the requested path. The hit needs
; R15, and reloads R8 before the common continuation.
EXTERN Hf1FindSource:PROC
EXTERN Hf1SourceResult:PROC
EXTERN Hf1SourceOriginal:QWORD
EXTERN Hf1SourceHit:QWORD
EXTERN Hf1SourceMiss:QWORD
Hf1SourceScan PROC
    sub rsp, 30h
    mov [rsp+20h], r8
    mov rcx, r8
    mov rdx, r12
    call Hf1FindSource
    mov r8, [rsp+20h]
    add rsp, 30h
    cmp rax, -2
    je source_native
    cmp rax, -1
    je source_missing
    mov r15, rax
    jmp Hf1SourceHit
source_missing:
    ; EBX still holds the incoming flags. The shared continuation also
    ; handles an empty list. Its four-byte predecessor is not a hook site.
    jmp Hf1SourceMiss
source_native:
    jmp Hf1SourceOriginal
Hf1SourceScan ENDP

Hf1SourceVerifyHit PROC
    mov rcx, r15
    call Hf1SourceResult
    jmp Hf1SourceHit
Hf1SourceVerifyHit ENDP
Hf1SourceVerifyMiss PROC
    sub rsp, 30h
    mov [rsp+20h], r8
    mov rcx, -1
    call Hf1SourceResult
    mov r8, [rsp+20h]
    add rsp, 30h
    jmp Hf1SourceMiss
Hf1SourceVerifyMiss ENDP

; LS3DF already filtered special modes and resolved the alpha flag.
; RSP is 16-byte aligned, with outgoing space. R12 and R13 hold the
; names and R15D holds the flags. Only RBX is live on the hit branch.
EXTERN Hf1TextureLookup:PROC
EXTERN Hf1TextureResult:PROC
EXTERN Hf1TextureOriginal:QWORD
EXTERN Hf1TextureHit:QWORD
EXTERN Hf1TextureMiss:QWORD
Hf1TextureScan PROC
    mov rcx, r12
    mov rdx, r13
    mov r8d, r15d
    call Hf1TextureLookup
    cmp rax, -2
    je texture_original
    cmp rax, -1
    je texture_miss
    mov rbx, rax
    jmp Hf1TextureHit
texture_miss:
    jmp Hf1TextureMiss
texture_original:
    jmp Hf1TextureOriginal
Hf1TextureScan ENDP

Hf1TextureVerifyHit PROC
    mov rcx, rbx
    call Hf1TextureResult
    jmp Hf1TextureHit
Hf1TextureVerifyHit ENDP

Hf1TextureVerifyMiss PROC
    mov rcx, -1
    call Hf1TextureResult
    jmp Hf1TextureMiss
Hf1TextureVerifyMiss ENDP

; GetSpecNodeC tests two possible ways around an obstacle. A path can
; consist of the direct destination alone (web index -1). In that case
; use the waypoint's own position and width in metres on both sides.
; Keep the native visibility, collision, side and recursion decisions.
; RBX = path, RAX = mission, ECX = unsigned index, R12 = 34 * index.
; RDX and R8D hold the point array and index. No calls or stack storage.
EXTERN Hf1FirstOriginal:QWORD
EXTERN Hf1SecondOriginal:QWORD
EXTERN Hf1FirstPoint:QWORD
EXTERN Hf1SecondPoint:QWORD
EXTERN Hf1DirectPoints:DWORD
Hf1FirstWaypoint PROC
    mov r13, [rax+40h]
    test r13, r13
    jz direct_way
    cmp ecx, [r13+14h]
    jae direct_way
    cmp qword ptr [r13+8], 0
    jne first_native
direct_way:
    mov r13, [rbx+18h]
    add r13, 24h
    xor r12d, r12d
    movss xmm2, dword ptr [r13+0ch]
    inc Hf1DirectPoints
    jmp Hf1FirstPoint
first_native:
    jmp Hf1FirstOriginal
Hf1FirstWaypoint ENDP

; R12 and R13 survive the native collision query. Distinguish an
; ordinary web node at index zero from the direct position by address.
Hf1SecondWaypoint PROC
    test r12, r12
    jnz second_native
    mov rax, [rbx+18h]
    add rax, 24h
    cmp rax, r13
    jne second_native
    movss xmm2, dword ptr [r13+0ch]
    jmp Hf1SecondPoint
second_native:
    jmp Hf1SecondOriginal
Hf1SecondWaypoint ENDP

; LoadActionMan resolves the target before looking for its Back2 frame.
; Both jobs already reject a null aim result, but originally dereferenced
; the target first. Rejoin the native validation with a null result.
; The caller already owns the outgoing call area for FindChildFrame.
EXTERN Hf1MissingAim:PROC
EXTERN Hf1CrouchOriginal:QWORD
EXTERN Hf1CrouchResult:QWORD
EXTERN Hf1NormalOriginal:QWORD
EXTERN Hf1NormalResult:QWORD
guard_aim MACRO native_path, result_path
    LOCAL missing
    test rax, rax
    jz missing
    cmp qword ptr [rax+88h], 0
    je missing
    jmp native_path
missing:
    mov rcx, [rbx]
    mov ecx, dword ptr [rcx-4]
    call Hf1MissingAim
    xor eax, eax
    jmp result_path
ENDM
Hf1CrouchAim PROC
    guard_aim Hf1CrouchOriginal, Hf1CrouchResult
Hf1CrouchAim ENDP
Hf1NormalAim PROC
    guard_aim Hf1NormalOriginal, Hf1NormalResult
Hf1NormalAim ENDP

; The block frame, visual children and bounds are already initialized.
; R12 points to the block cache, RDI to the live C_chunk. The local
; placement vector at RBP+58h is still empty. Both continuations
; overwrite the volatile registers and the caller owns the shadow area.
EXTERN Hf1PlacementBegin:PROC
EXTERN Hf1PlacementFinish:PROC
EXTERN Hf1PlacementOriginal:QWORD
EXTERN Hf1PlacementCommit:QWORD
Hf1PlacementGate PROC
    mov rcx, r12
    mov rdx, rdi
    lea r8, [rbp+58h]
    call Hf1PlacementBegin
    test al, al
    jnz placements_done
    jmp Hf1PlacementOriginal
placements_done:
    jmp Hf1PlacementCommit
Hf1PlacementGate ENDP
Hf1PlacementCompare PROC
    mov rcx, r12
    lea rdx, [rbp+58h]
    call Hf1PlacementFinish
    jmp Hf1PlacementCommit
Hf1PlacementCompare ENDP

; Only the initial instance in C_cache_base_block::OpenModel. RDI
; retains its requested name and RCX is the driver. The caller rewrites
; [rsp+20h] before its next call. The native cache and its copy still run.
EXTERN Hf1Prop:PROC
EXTERN Hf1PropOriginal:QWORD
EXTERN Hf1PropCreated:QWORD
Hf1PropGate PROC
    mov [rsp+20h], rcx
    mov rdx, rdi
    call Hf1Prop
    test rax, rax
    jnz prop_ready
    mov rcx, [rsp+20h]
    jmp Hf1PropOriginal
prop_ready:
    jmp Hf1PropCreated
Hf1PropGate ENDP

; At entry to the driver's CreateFrame, only these six calls immediately
; pass a new model to the stock model cache. The caller has already
; chosen the filename. RSP points at the return address at this site.
EXTERN Hf1ActorModel:PROC
EXTERN Hf1SceneFrame:PROC
EXTERN Hf1ChangeAfter:QWORD
EXTERN Hf1ActorOriginal:QWORD
EXTERN Hf1ActorCalls:QWORD
EXTERN Hf1TrafficLocal:DWORD
Hf1ActorGate PROC
    cmp edx, 9
    jne actor_native
    mov rax, [rsp]
    cmp rax, [Hf1ChangeAfter]
    je actor_change
    cmp rax, [Hf1ActorCalls]
    je actor_traffic
    cmp rax, [Hf1ActorCalls + 8]
    je actor_garage
    cmp rax, [Hf1ActorCalls + 16]
    je actor_restore
    cmp rax, [Hf1ActorCalls + 24]
    je actor_police
    cmp rax, [Hf1ActorCalls + 32]
    je actor_person
    cmp rax, [Hf1ActorCalls + 40]
    jne actor_native
actor_person:
    mov rdx, rbx
    jmp actor_take
actor_traffic:
    movsxd rdx, DWORD PTR [Hf1TrafficLocal]
    add rdx, rbp
    jmp actor_take
actor_garage:
    lea rdx, [rsp+148h]
    jmp actor_take
actor_restore:
    lea rdx, [rbp-70h]
    jmp actor_take
actor_police:
    mov rdx, r14
    jmp actor_take
actor_change:
    ; Only on FindFrame miss. Chunk at caller RSP+40h, after the name.
    lea rdx, [rsp+48h]
    sub rsp, 38h
    mov [rsp+20h], rcx
    call Hf1SceneFrame
    jmp actor_taken
actor_take:
    sub rsp, 38h
    mov [rsp+20h], rcx
    call Hf1ActorModel
actor_taken:
    mov rcx, [rsp+20h]
    add rsp, 38h
    test rax, rax
    jnz actor_ready
    mov edx, 9
actor_native:
    jmp Hf1ActorOriginal
actor_ready:
    ret
Hf1ActorGate ENDP

; OpenBin has just consumed CT_NAME. Only a new FRAME_MODEL with
; an unambiguous archive reference can borrow a detached instance.
EXTERN Hf1SceneOriginal:QWORD
EXTERN Hf1SceneCreated:QWORD
Hf1SceneGate PROC
    cmp ebx, 9
    jne scene_native
    lea rdx, [rsp+40h]
    sub rsp, 30h
    mov [rsp+20h], rcx
    call Hf1SceneFrame
    mov rcx, [rsp+20h]
    add rsp, 30h
    test rax, rax
    jnz scene_ready
    mov rax, [rcx]
scene_native:
    jmp Hf1SceneOriginal
scene_ready:
    jmp Hf1SceneCreated
Hf1SceneGate ENDP

; ISND_source::Open has already parsed the real RIFF header and
; prepared DSBUFFERDESC. Keep the driver in the unused fifth argument
; slot. Four saved registers and F8h bytes separate RSP from its caller.
; A hit owns an IDirectSoundBuffer8 reference just as QueryInterface
; would. Resume at dtaClose, before filename assignment and cleanup.
EXTERN Hf1Sample:PROC
EXTERN Hf1SampleOriginal:QWORD
EXTERN Hf1SampleFinish:QWORD
Hf1SampleGate PROC
    mov [rsp+20h], rcx
    lea rdx, [rbp-41h]
    mov r8d, esi
    mov r9, [rsp+118h]
    call Hf1Sample
    test rax, rax
    jz sample_native
    mov [r14+28h], rax
    jmp Hf1SampleFinish
sample_native:
    mov rcx, [rsp+20h]
    jmp Hf1SampleOriginal
Hf1SampleGate ENDP

; ISND_sound::Open already prepared RCX, RDX, R8 and the Win64
; outgoing area for DuplicateSoundBuffer. ESI holds the open flags.
EXTERN Hf1Duplicate:PROC
EXTERN Hf1AfterDuplicate:QWORD
Hf1DuplicateGate PROC
    mov r9d, esi
    call Hf1Duplicate
    jmp Hf1AfterDuplicate
Hf1DuplicateGate ENDP

; Only reached with a positive skip count. Preserve the native decrement
; for simulation, camera and scripts. The original test cl,cl and render
; result check decide whether to enter the normal Present path.
EXTERN Hf1ShowFrame:BYTE
EXTERN Hf1TestFrame:QWORD
Hf1PresentGate PROC
    dec dword ptr [rdx+0b8h]
    mov cl, Hf1ShowFrame
    jmp Hf1TestFrame
Hf1PresentGate ENDP

; Original CALL [RAX+130h] receives the object and scene handle.
; Also pass the enclosing C_chunk and the actual virtual method.
EXTERN Hf1Light:PROC
EXTERN Hf1AfterLight:QWORD
Hf1LightGate PROC
    lea r8, [rsp+40h]
    mov r9, [rax+130h]
    call Hf1Light
    jmp Hf1AfterLight
Hf1LightGate ENDP

; Exclusive allocations have already branched away. The engine
; rechecks the full candidate and tries further buffers on fragmentation.
EXTERN Hf1PickVertexBuffer:PROC
EXTERN Hf1VertexOriginal:QWORD
EXTERN Hf1VertexFirst:QWORD
EXTERN Hf1VertexNew:QWORD
Hf1VertexGate PROC
    mov edx, r12d
    mov r8d, r15d
    mov r9d, ebp
    call Hf1PickVertexBuffer
    mov rcx, r13
    test rax, rax
    jz vertex_native
    mov rbx, rax
    cmp rax, [r13+18h]
    je vertex_new
    jmp Hf1VertexFirst
vertex_new:
    jmp Hf1VertexNew
vertex_native:
    jmp Hf1VertexOriginal
Hf1VertexGate ENDP

; IBManager has no FVF or exclusive branch. R15 is already the
; address of the sentinel pointer. Leave m_Alloc and the owner writes
; to the manager, including the case where a new buffer is needed.
EXTERN Hf1PickIndexBuffer:PROC
EXTERN Hf1IndexOriginal:QWORD
EXTERN Hf1IndexFirst:QWORD
EXTERN Hf1IndexNew:QWORD
Hf1IndexGate PROC
    mov edx, r12d
    mov r8d, ebp
    call Hf1PickIndexBuffer
    mov rcx, r13
    test rax, rax
    jz index_native
    mov rbx, rax
    cmp rax, [r15]
    je index_new
    jmp Hf1IndexFirst
index_new:
    jmp Hf1IndexNew
index_native:
    jmp Hf1IndexOriginal
Hf1IndexGate ENDP

; Both width parsing and two complete original iterations have run.
; R12D is the wheel index and R15D the iteration count. All volatile
; registers are dead here, with outgoing argument space still in place.
EXTERN Hf1SkidLimit:PROC
EXTERN Hf1SkidOriginal:QWORD
EXTERN Hf1SkidDone:QWORD
Hf1SkidGate PROC
    cmp r15d, 2
    jne skid_native
    mov rcx, rdi
    mov edx, r12d
    call Hf1SkidLimit
    test al, al
    jz skid_native
    jmp Hf1SkidDone
skid_native:
    jmp Hf1SkidOriginal
Hf1SkidGate ENDP

; Open has chosen an archive entry, evicted where necessary and added
; its new key. Only the creation of the cache's private copy can move.
EXTERN Hf1ModelTemplate:PROC
EXTERN Hf1TemplateOriginal:QWORD
EXTERN Hf1TemplateStore:QWORD
Hf1TemplateGate PROC
    mov rcx, r15
    mov rdx, rdi
    call Hf1ModelTemplate
    test rax, rax
    jz template_native
    mov rbx, rax
    jmp Hf1TemplateStore
template_native:
    jmp Hf1TemplateOriginal
Hf1TemplateGate ENDP

; Sector::AddSound / DeleteSound have already saved the nonvolatiles
; and reserved 32 bytes of home space here. Only replace the searches.
; List maintenance, reciprocal membership and notifications stay native.
EXTERN Hf1SectorActive:DWORD
EXTERN Hf1SectorProbe:PROC
EXTERN Hf1AddSoundOriginal:QWORD
EXTERN Hf1AddFound:QWORD
EXTERN Hf1AddMiss:QWORD
Hf1AddSoundGate PROC
    cmp Hf1SectorActive, 0
    je add_native
    mov edx, [rcx+1b4h]
    cmp edx, 16
    jl add_native
    mov rbx, rcx
    mov rcx, rdi
    mov r8, rsi
    call Hf1SectorProbe
    test rax, rax
    jnz add_found
    mov rcx, rbx
    mov edx, [rbx+1b4h]
    jmp Hf1AddMiss
add_found:
    jmp Hf1AddFound
add_native:
    jmp Hf1AddSoundOriginal
Hf1AddSoundGate ENDP

; Hook before the initial load of the base. The conditional back edge
; must still land on the unmodified CMP at 51361 for the scalar path.
EXTERN Hf1RemoveSoundOriginal:QWORD
EXTERN Hf1RemoveFound:QWORD
EXTERN Hf1RemoveMiss:QWORD
Hf1RemoveSoundGate PROC
    cmp Hf1SectorActive, 0
    je remove_native
    cmp eax, 16
    jl remove_native
    mov rdi, rcx
    mov rcx, [rdi+1a8h]
    mov edx, eax
    mov r8, rbx
    call Hf1SectorProbe
    test rax, rax
    jz remove_miss
    jmp Hf1RemoveFound
remove_miss:
    jmp Hf1RemoveMiss
remove_native:
    jmp Hf1RemoveSoundOriginal
Hf1RemoveSoundGate ENDP

; After a possible virtual call, search the new span independently.
; Preserve fast_pop's special case for removing the last item.
EXTERN Hf1PopSoundOriginal:QWORD
EXTERN Hf1PopMiss:QWORD
EXTERN Hf1PopLast:QWORD
EXTERN Hf1PopMiddle:QWORD
Hf1PopSoundGate PROC
    cmp Hf1SectorActive, 0
    je pop_native
    cmp ecx, 16
    jl pop_native
    mov edx, ecx
    mov rcx, r8
    mov r8, rbx
    call Hf1SectorProbe
    test rax, rax
    jz pop_miss
    mov rdx, rax
    movsxd rcx, dword ptr [rdi+1b4h]
    mov r8, [rdi+1a8h]
    lea r9d, [rcx-1]
    lea rax, [r8+rcx*8-8]
    cmp rdx, rax
    je pop_last
    jmp Hf1PopMiddle
pop_last:
    jmp Hf1PopLast
pop_miss:
    jmp Hf1PopMiss
pop_native:
    jmp Hf1PopSoundOriginal
Hf1PopSoundGate ENDP

; OpenBin inlines the third subscript. Its own tree insertion has run
; and RSI points to the chosen node. The original code reloads the
; scene into R14 and stores scene->omni_sector into [RSI + 28h].
EXTERN Hf1SceneOmni:PROC
EXTERN Hf1OmniOriginal:QWORD
Hf1OmniGate PROC
    lea rcx, [rbp-70h]
    mov rdx, [rbp+38h]
    mov r8, rsi
    call Hf1SceneOmni
    mov rsi, rax
    jmp Hf1OmniOriginal
Hf1OmniGate ENDP
END
