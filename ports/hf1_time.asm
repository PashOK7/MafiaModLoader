; Every branch leaves the original flags intact. Vehicle::Tick uses a
; comparison from before the scalar multiply after storing the result.
; The control comparisons below cannot escape into that branch.
EXTERN Hf1TickTeb:QWORD
EXTERN Hf1TimeWhole:DWORD
EXTERN Hf1TimeSeconds:REAL4
EXTERN Hf1TimeMs:REAL4
EXTERN Hf1TimePrecise:REAL8
EXTERN Hf1TimeCarry:REAL4
EXTERN Hf1RealCarry:REAL4
EXTERN Hf1RecordCarry:REAL8
EXTERN Hf1RecordTeb:QWORD
EXTERN Hf1PreviousRate:REAL4
EXTERN Hf1ScriptTeb:QWORD
EXTERN Hf1ScriptWhole:DWORD
EXTERN Hf1ScriptMs:REAL4
EXTERN Hf1ScriptNs:DWORD
EXTERN Hf1WaitActive:QWORD
EXTERN Hf1FireOwner:QWORD
EXTERN Hf1FireItem:WORD
EXTERN Hf1OldFireRestart:QWORD
EXTERN Hf1NextFireRestart:QWORD
EXTERN Hf1OldFireEnd:QWORD
EXTERN Hf1OldPlayerRate:QWORD
EXTERN Hf1NextPlayerRate:QWORD
EXTERN Hf1AnimationTeb:QWORD
EXTERN Hf1AnimationSet:QWORD
EXTERN Hf1FallingTeb:QWORD
EXTERN Hf1Landing:REAL4
EXTERN Hf1OldAirProbe:QWORD
EXTERN Hf1NextAirProbe:QWORD
EXTERN Hf1ContactTeb:QWORD
EXTERN Hf1Skin:REAL4
EXTERN Hf1RampActor:QWORD
EXTERN Hf1RampBegin:REAL4
EXTERN Hf1Rising:DWORD
EXTERN Hf1StrideTeb:QWORD
EXTERN Hf1Stride:REAL4
EXTERN Hf1TravelTeb:QWORD
EXTERN Hf1Travel:QWORD
EXTERN Hf1WeatherTeb:QWORD
EXTERN Hf1WeatherScene:QWORD
EXTERN Hf1WeatherMs:REAL4
EXTERN Hf1RainAlpha:REAL4
EXTERN Hf1OldStride:QWORD
EXTERN Hf1OldTravel:QWORD
EXTERN Hf1NextTravel:QWORD
EXTERN mml_travel_integrate:PROC
EXTERN Hf1FuelStep:PROC
EXTERN Hf1ChassisStep:PROC
EXTERN mml_car_turn:PROC
EXTERN Hf1OldTurnAngle:QWORD
EXTERN Hf1NextTurnAngle:QWORD
EXTERN Hf1ShotStep:PROC
EXTERN Hf1OldProjectile:QWORD
EXTERN Hf1NextProjectile:QWORD
EXTERN Hf1BoneTeb:QWORD
EXTERN Hf1BoneLength:REAL4
EXTERN Hf1OldShotRank:QWORD
EXTERN Hf1NextShotRank:QWORD
EXTERN Hf1OldScatter:QWORD
EXTERN Hf1NextScatter:QWORD
EXTERN Hf1ScatterTeb:QWORD
EXTERN mml_lean_step:PROC
EXTERN Hf1Trial:PROC
EXTERN Hf1WalkerAdd:PROC
EXTERN Hf1OldPedStep:QWORD
EXTERN Hf1NextPedStep:QWORD
EXTERN Hf1OldPedDrop:QWORD
EXTERN Hf1NextPedDrop:QWORD

.const
Hf1LeakRate REAL4 0.5
Hf1Half REAL4 0.5
Hf1Unit REAL4 1.0
Hf1NoHit DWORD 07f7fffffh

.code

; All three reviewed prologues still carry the original interval in EDX.
; The vehicle's EBX/ESI state is untouched. Restore the real integer step
; in R15D for its countdowns instead of the native minimum of 1 ms.
Interval MACRO suffix:req, scalar:req, car:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    cmp edx, Hf1TimeWhole
    jne pass
    IF car
        mov r15d, edx
    ENDIF
    movss scalar, Hf1TimeSeconds
    pop rax
    popfq
    jmp Hf1Next&suffix
pass:
    pop rax
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

Interval Walk, xmm12, 0
Interval Drive, xmm11, 1
Interval Body, xmm11, 1

; Only installed by the controlled smooth-road experiment. Select
; the native zero bump factor path without writing into the vehicle.
EXTERN Hf1NextFlatTest:QWORD
Hf1GateFlatTest PROC
    xorps xmm0, xmm0
    jmp Hf1NextFlatTest
Hf1GateFlatTest ENDP

; Both C_Vehicle::Update branches have the wheel in RBP and the car
; in RSI. RAX still holds the material index on the second path.
EXTERN Hf1RoadRestart:PROC
RoadRestart MACRO suffix:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    mov rcx, rsi
    mov rdx, rbp
    sub rsp, 20h
    call Hf1RoadRestart
    add rsp, 20h
    movss dword ptr [rbp+1e0h], xmm0
    pop rax
    popfq
    jmp Hf1Next&suffix
pass:
    pop rax
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM
RoadRestart RoadOwn
RoadRestart RoadMaterial

; The comparison at e3c66 is consumed by the jump at e3c74. Preserve
; its flags across the call. Supply the original secant as a fallback
; for moving geometry, detached wheels and the hard compression stop.
EXTERN Hf1WheelVelocity:PROC
EXTERN Hf1WheelTeb:QWORD
EXTERN Hf1OldWheelVelocity:QWORD
EXTERN Hf1NextWheelVelocity:QWORD
Hf1GateWheelVelocity PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1WheelTeb
    jne native_rate
    push rcx
    push rdx
    push r8
    push r9
    push r10
    push r11
    sub rsp, 90h
    movaps xmmword ptr [rsp+30h], xmm0
    movaps xmmword ptr [rsp+40h], xmm1
    movaps xmmword ptr [rsp+50h], xmm2
    movaps xmmword ptr [rsp+60h], xmm3
    movaps xmmword ptr [rsp+70h], xmm4
    movaps xmmword ptr [rsp+80h], xmm5
    mov rcx, rbx
    mov rdx, rdi
    mov r8d, r14d
    movaps xmm3, xmm6
    divss xmm3, dword ptr [rbp+10h]
    movss dword ptr [rsp+20h], xmm8
    call Hf1WheelVelocity
    movss xmm6, xmm0
    movaps xmm0, xmmword ptr [rsp+30h]
    movaps xmm1, xmmword ptr [rsp+40h]
    movaps xmm2, xmmword ptr [rsp+50h]
    movaps xmm3, xmmword ptr [rsp+60h]
    movaps xmm4, xmmword ptr [rsp+70h]
    movaps xmm5, xmmword ptr [rsp+80h]
    add rsp, 90h
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rcx
    pop rax
    popfq
    jmp Hf1NextWheelVelocity
native_rate:
    pop rax
    popfq
    jmp Hf1OldWheelVelocity
Hf1GateWheelVelocity ENDP

; These six indirect calls are intercepted only by the seeded fixture.
EXTERN Hf1RoadRoll:PROC
RoadDraw MACRO suffix:req
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    mov rcx, rbp
    mov edx, r14d
    call Hf1RoadRoll
    jmp Hf1Next&suffix
Hf1Gate&suffix ENDP
ENDM
RoadDraw RoadSeedX
RoadDraw RoadSeedY
RoadDraw RoadSeedZ
RoadDraw RoadMatX
RoadDraw RoadMatY
RoadDraw RoadMatZ

; Four leaf paths. Preserve the service command in XMM1, zero in
; XMM3 and the vehicle in RCX. Resume at the native ramp limit,
; before clamping, applying the command or converting to force.
EXTERN Hf1PedalStep:PROC
PedalStep MACRO suffix:req, parking:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    push rcx
    sub rsp, 40h
    movaps xmmword ptr [rsp+20h], xmm1
    movaps xmmword ptr [rsp+30h], xmm3
    mov edx, parking
    IF parking
        xorps xmm2, xmm2
    ELSE
        movaps xmm2, xmm1
    ENDIF
    call Hf1PedalStep
    movaps xmm1, xmmword ptr [rsp+20h]
    movaps xmm3, xmmword ptr [rsp+30h]
    add rsp, 40h
    pop rcx
    pop rax
    popfq
    jmp Hf1Next&suffix
pass:
    pop rax
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM
PedalStep ManualBrake, 0
PedalStep AutoBrake, 0
PedalStep ReverseBrake, 0
PedalStep ParkingBrake, 1

; MotorForce has already selected the normal drive path, a running
; engine and a nonpositive moment. Forward the very same operand that
; Tick will store at EAA1E on release. The native clutch, speed, gear
; and hold tests still follow, including their original thresholds.
EXTERN Hf1OldClutchSelect:QWORD
EXTERN Hf1NextClutchSelect:QWORD
Hf1GateClutchSelect PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne clutchOld
    mov eax, [rbx+1d0h]
    and eax, 10000001h
    cmp eax, 1
    jne clutchOld
    mov eax, [rbx+6d0h]
    and eax, 23h
    cmp eax, 20h
    jne clutchOld
    comiss xmm5, DWORD PTR [rbx+6d4h]
    jbe clutchOld
    comiss xmm8, DWORD PTR [rbx+28h]
    ja clutchOld
    jp clutchOld
    movss xmm0, DWORD PTR [rbx+6cch]
    pop rax
    popfq
    jmp Hf1NextClutchSelect
clutchOld:
    pop rax
    popfq
    jmp Hf1OldClutchSelect
Hf1GateClutchSelect ENDP

; Both actions are sampled at the player's native SetPower/SetBrake
; pair. The call site already supplies the x64 home space.
EXTERN Hf1OldDriverPedals:QWORD
EXTERN Hf1NextDriverPedals:QWORD
EXTERN Hf1DriverPedals:PROC
Hf1GateDriverPedals PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pedals_old
    movaps xmm2, xmm14
    call Hf1DriverPedals
    jmp Hf1NextDriverPedals
pedals_old:
    jmp Hf1OldDriverPedals
Hf1GateDriverPedals ENDP

; Start after engine sounds and fuel. The native decision code reads
; the double magnitude mask, pi/2, 0.8 and 1 from XMM2/7/9/14.
; RBX, R12, R15 and XMM15 survive the normal drive path. Both entries
; overwrite flags before use. The original trampolines replay the
; intercepted instructions, including the final stall test.
EXTERN Hf1DrivePending:QWORD
EXTERN Hf1DriveNow:QWORD
EXTERN Hf1OldDriveStart:QWORD
EXTERN Hf1OldDriveEnd:QWORD
EXTERN Hf1DriveStart:PROC
EXTERN Hf1DriveEnd:PROC
Hf1GateDriveStart PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne drive_old
    cmp rbx, Hf1DrivePending
    jne drive_old
    mov rcx, rbx
    movaps xmm1, xmm11
    mov r8, rsp
    sub rsp, 30h
    movaps xmmword ptr [rsp+20h], xmm2
    call Hf1DriveStart
    movaps xmm2, xmmword ptr [rsp+20h]
    add rsp, 30h
    test rax, rax
    jz drive_old
    movaps xmmword ptr [rax], xmm2
    movaps xmmword ptr [rax+10h], xmm7
    movaps xmmword ptr [rax+20h], xmm9
    movaps xmmword ptr [rax+30h], xmm14
    movss xmm11, dword ptr [rax+40h]
drive_old:
    jmp Hf1OldDriveStart
Hf1GateDriveStart ENDP

Hf1GateDriveEnd PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne drive_finish
    cmp rbx, Hf1DriveNow
    jne drive_finish
    mov rcx, rbx
    mov rdx, rsp
    call Hf1DriveEnd
    test rax, rax
    jz drive_finish
    movaps xmm2, xmmword ptr [rax]
    movaps xmm7, xmmword ptr [rax+10h]
    movaps xmm9, xmmword ptr [rax+20h]
    movaps xmm14, xmmword ptr [rax+30h]
    movss xmm11, dword ptr [rax+40h]
    jmp Hf1OldDriveStart
drive_finish:
    jmp Hf1OldDriveEnd
Hf1GateDriveEnd ENDP

; Only skip Update's normal actuator call when the controlled car
; has already used this interval inside the native drive section.
EXTERN Hf1OldSteerFinal:QWORD
EXTERN Hf1NextSteerFinal:QWORD
EXTERN Hf1SteerUsed:QWORD
Hf1GateSteerFinal PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne steer_original
    cmp rcx, Hf1SteerUsed
    jne steer_original
    mov Hf1SteerUsed, 0
    jmp Hf1NextSteerFinal
steer_original:
    jmp Hf1OldSteerFinal
Hf1GateSteerFinal ENDP

; Both endpoint velocities are now available. Return the length in
; XMM0, the displacement in the two original stack slots and the mean
; angular rates in XMM6..8. Resume at the native travel accumulator.
EXTERN Hf1Displacement:PROC
EXTERN Hf1SolveTeb:QWORD
EXTERN Hf1OldDisplacement:QWORD
EXTERN Hf1NextDisplacement:QWORD
Hf1GateDisplacement PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1SolveTeb
    jne native_displacement
    sub rsp, 40h
    mov rcx, rdi
    lea rdx, [rsp+20h]
    movaps xmm2, xmm4
    call Hf1Displacement
    movss xmm3, dword ptr [rsp+20h]
    movsd xmm2, qword ptr [rsp+24h]
    movss xmm6, dword ptr [rsp+2ch]
    movss xmm7, dword ptr [rsp+30h]
    movss xmm8, dword ptr [rsp+34h]
    add rsp, 40h
    pop rax
    popfq
    movss dword ptr [rbp+18h], xmm3
    movaps xmmword ptr [rbp+70h], xmm2
    movss xmm4, dword ptr [rsp+78h]
    jmp Hf1NextDisplacement
native_displacement:
    pop rax
    popfq
    jmp Hf1OldDisplacement
Hf1GateDisplacement ENDP

; Both paths carry XMM1 = the tank and have aligned stacks. Retain
; the original rate from Tick and the number of openings from Update.
; The native empty threshold, engine stall and SetFuel run as usual.
TankStep MACRO suffix:req, vehicle:req, counter:req, leak:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    cmp counter, Hf1TimeWhole
    jne pass
    mov rax, [rsp]
    IF leak
        xorps xmm0, xmm0
        cvtsi2ss xmm0, rax
        mulss xmm0, Hf1TimeSeconds
        mulss xmm0, Hf1LeakRate
    ELSE
        mulss xmm0, xmm11
    ENDIF
    push rcx
    push rdx
    push r8
    push r9
    push r10
    push r11
    sub rsp, 70h
    movaps [rsp+20h], xmm0
    movaps [rsp+30h], xmm2
    movaps [rsp+40h], xmm3
    movaps [rsp+50h], xmm4
    movaps [rsp+60h], xmm5
    mov rcx, vehicle
    movaps xmm2, xmm0
    call Hf1FuelStep
    xorps xmm1, xmm1
    movss xmm1, xmm0
    movaps xmm0, [rsp+20h]
    movaps xmm2, [rsp+30h]
    movaps xmm3, [rsp+40h]
    movaps xmm4, [rsp+50h]
    movaps xmm5, [rsp+60h]
    add rsp, 70h
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rcx
    pop rax
    popfq
    jmp Hf1Next&suffix
pass:
    pop rax
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

TankStep Fuel, rbx, r15d, 0
TankStep FuelLeak, r15, r12d, 1

; Both original call sites have RCX = model origin and RDX = matrix.
; Package their distinct displacement registers and resume at the
; original pose commit (or normal/actor push after a contact).
PositionStep MACRO suffix:req, retry:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    pop rax
    popfq
    sub rsp, 40h
    mov r8, rdi
    lea r9, [rsp+30h]
    mov dword ptr [rsp+20h], retry
    IF retry
        movss dword ptr [r9], xmm11
        movsd qword ptr [r9+4], xmm12
    ELSE
        movss xmm0, dword ptr [rbp+18h]
        movsd xmm1, qword ptr [rbp+70h]
        movss dword ptr [r9], xmm0
        movsd qword ptr [r9+4], xmm1
    ENDIF
    call Hf1ChassisStep
    add rsp, 40h
    IF retry
        movss xmm11, dword ptr [rax]
        movsd xmm3, qword ptr [rax+4]
        movaps xmm7, xmm3
        shufps xmm7, xmm7, 55h
    ELSE
        mov rdx, qword ptr [rdi+418h]
    ENDIF
    jmp Hf1Next&suffix
pass:
    pop rax
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

PositionStep Chassis, 0
PositionStep ChassisHit, 1

; Engine saved the initial direction before the wheel solver. RDX is
; the resulting model direction. Pass the current up axis as well.
Hf1GateTurnAngle PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne native_angle
    pop rax
    popfq
    lea rcx, [rbx+78h]
    lea r8, [rbx+0e90h]
    call mml_car_turn
    jmp Hf1NextTurnAngle
native_angle:
    pop rax
    popfq
    jmp Hf1OldTurnAngle
Hf1GateTurnAngle ENDP

; A ramp has both an endpoint (the original actor fields) and an
; average for displacement. Replace only the latter, before scaling
; by seconds and before the original projection onto the ground.
Hf1GateStride PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1StrideTeb
    jne native_stride
    mov r11, Hf1Travel
    cmp rsi, [r11+58h]
    jne native_stride
    movss xmm7, Hf1Stride
    movss xmm9, Hf1Stride+4
    movss xmm8, Hf1Stride+8
native_stride:
    pop r11
    popfq
    jmp Hf1OldStride
Hf1GateStride ENDP

; MovementIntern's RSP is aligned here. R15 holds the support hit and
; [rsp+74h] its Y when non-null. Preserve live volatile registers and
; leave the native sweep, its result and the actor's stores in place.
Hf1GateTravel PROC
    pushfq
    push rcx
    mov rcx, gs:[30h]
    cmp rcx, Hf1TravelTeb
    jne native_travel
    mov rcx, Hf1Travel
    cmp rsi, [rcx+58h]
    jne native_travel
    movss dword ptr [rcx], xmm7
    movss dword ptr [rcx+4], xmm9
    movss dword ptr [rcx+8], xmm8
    movss dword ptr [rcx+0ch], xmm0
    test r15, r15
    setnz byte ptr [rcx+14h]
    jz no_ground
    movss xmm1, dword ptr [rsp+84h]
    movss dword ptr [rcx+10h], xmm1
no_ground:
    push rax
    push rdx
    push r8
    push r9
    push r10
    push r11
    sub rsp, 60h
    movaps [rsp+20h], xmm2
    movaps [rsp+30h], xmm3
    movaps [rsp+40h], xmm4
    movaps [rsp+50h], xmm5
    call mml_travel_integrate
    movaps xmm2, [rsp+20h]
    movaps xmm3, [rsp+30h]
    movaps xmm4, [rsp+40h]
    movaps xmm5, [rsp+50h]
    add rsp, 60h
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rax
    mov rcx, Hf1Travel
    movss xmm7, dword ptr [rcx]
    movss xmm9, dword ptr [rcx+4]
    movss xmm8, dword ptr [rcx+8]
    movss xmm0, dword ptr [rcx+0ch]
    movss dword ptr [rsi+4e0h], xmm0
    movaps xmm1, xmm8
    mulss xmm1, xmm1
    pop rcx
    popfq
    movss dword ptr [rsp+60h], xmm7
    movss dword ptr [rsp+68h], xmm8
    jmp Hf1NextTravel
native_travel:
    pop rcx
    popfq
    jmp Hf1OldTravel
Hf1GateTravel ENDP

; EAX is action minus one. For a short airborne step let the sweep
; receive the actual displacement. Its minimum probe is applied in the
; solver's time domain, and the later landing test uses XMM14 in metres.
; A standing ground query keeps its original length.
Hf1GateAirProbe PROC
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1FallingTeb
    pop r11
    jne native_air
    cmp eax, 2
    jne native_air
    movss xmm14, Hf1Landing
    test eax, eax
    jmp Hf1NextAirProbe
native_air:
    jmp Hf1OldAirProbe
Hf1GateAirProbe ENDP

; Delta consumers in C_human::Update, C_player::AI and AI_walk.
; ESI holds the Update or AI interval. AI_walk copied EBX to EAX.
ConvertMs MACRO suffix:req, scalar:req, source:req, wide:=<0>, ramp, owner:=<Tick>, clockName:=<Time>
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1&owner&Teb
    jne pass
    cmp source, Hf1&clockName&Whole
    jne pass
    IFNB <ramp>
        mov Hf1RampActor, rdi
        movss Hf1RampBegin, xmm3
        mov Hf1Rising, ramp
    ENDIF
    IF wide
        movsd scalar, Hf1TimePrecise
    ELSE
        movss scalar, Hf1&clockName&Ms
    ENDIF
    pop r11
    popfq
    jmp Hf1Next&suffix
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

ConvertMs SlowDown, xmm0, esi, 0, 0
ConvertMs SpeedUp, xmm2, esi, 0, 1
ConvertMs Turn, xmm0, esi
ConvertMs TurnLimit, xmm6, eax
ConvertMs Recoil, xmm1, esi
ConvertMs Alpha, xmm0, esi, 1
ConvertMs CameraTime, xmm6, eax
ConvertMs CameraLook, xmm2, eax, 1
ConvertMs PedTime, xmm9, r12d
ConvertMs PedFade, xmm0, r12d
ConvertMs PedFall, xmm0, r12d
; Both fragment ticks clamp EAX to at least 1 ms. EDX retains the
; original actor interval, including zero on a valid fractional step.
ConvertMs DebrisTime, xmm11, edx
ConvertMs GlassTime, xmm4, edx
ConvertMs BodyTime, xmm6, edx
ConvertMs BodyRest, xmm3, r14d
EXTERN Hf1RigidTeb:QWORD
EXTERN Hf1RigidDelay:PROC
EXTERN Hf1OldRigidDelay:QWORD
EXTERN Hf1NextRigidDelay:QWORD
ConvertMs RigidTime, xmm0, ebx, 1, , Rigid

; RDI owns the delay. CL still carries the native support test.
; EAX and the field must agree for the later sleep decision.
Hf1GateRigidDelay PROC
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1RigidTeb
    jne delayPass
    push r10
    push r9
    push r8
    push rdx
    push rcx
    sub rsp, 80h
    movaps [rsp+20h], xmm0
    movaps [rsp+30h], xmm1
    movaps [rsp+40h], xmm2
    movaps [rsp+50h], xmm3
    movaps [rsp+60h], xmm4
    movaps [rsp+70h], xmm5
    mov rcx, rdi
    call Hf1RigidDelay
    movaps xmm0, [rsp+20h]
    movaps xmm1, [rsp+30h]
    movaps xmm2, [rsp+40h]
    movaps xmm3, [rsp+50h]
    movaps xmm4, [rsp+60h]
    movaps xmm5, [rsp+70h]
    add rsp, 80h
    pop rcx
    pop rdx
    pop r8
    pop r9
    pop r10
    pop r11
    mov DWORD PTR [rdi+140h], eax
    jmp Hf1NextRigidDelay
delayPass:
    pop r11
    jmp Hf1OldRigidDelay
Hf1GateRigidDelay ENDP

; Physical boxes and detached wheels skip both integration and their
; frame update when there is no whole millisecond. Keep the sleep tests,
; the upper clamp and all explicit updates outside the simulation.
BodyInterval MACRO suffix:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    cmp edx, Hf1TimeWhole
    jne pass
    jmp Hf1Next&suffix
pass:
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM
BodyInterval BodyRun
BodyInterval BodyShow

; Both consumers have already stored velocity after gravity. The helper
; returns a displacement. Keep the game's frame flags, ground query,
; response, rotation and lifetime checks in their original paths.
EXTERN Hf1FragmentStep:PROC
PieceMove MACRO suffix:req, glass:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne pass
    push rcx
    push rdx
    push r8
    push r9
    push r10
    push r11
    sub rsp, 68h
    movaps [rsp+30h], xmm3
    movaps [rsp+40h], xmm4
    movaps [rsp+50h], xmm5
    IF glass
        lea rcx, [rdi+rcx]
        lea rdx, [r15+40h]
        movaps xmm3, xmm4
    ELSE
        lea rcx, [rdi+rbp]
        lea rdx, [rsi+30h]
        movaps xmm3, xmm11
    ENDIF
    lea r8, [rsp+20h]
    call Hf1FragmentStep
    movaps xmm3, [rsp+30h]
    movaps xmm4, [rsp+40h]
    movaps xmm5, [rsp+50h]
    IF glass
        movss xmm8, DWORD PTR [rsp+20h]
        movss xmm6, DWORD PTR [rsp+24h]
        movss xmm11, DWORD PTR [rsp+28h]
    ELSE
        movsd xmm1, QWORD PTR [rsp+20h]
        movss xmm3, DWORD PTR [rsp+28h]
    ENDIF
    add rsp, 68h
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rcx
    pop rax
    IF glass
        movsd xmm0, QWORD PTR [rax+90h]
        movsd QWORD PTR [rsp+50h], xmm0
        mov eax, DWORD PTR [rax+98h]
        mov DWORD PTR [rsp+58h], eax
        cmp BYTE PTR [rdi+rcx+36h], 0
    ELSE
        and eax, 0fffffedfh
        bts eax, 1eh
        movaps xmm0, xmm6
    ENDIF
    jmp Hf1Next&suffix
pass:
    pop rax
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM
PieceMove DebrisMove, 0
PieceMove GlassMove, 1

ConvertMs ScriptInterval, xmm0, r8d, 0, , Script, Script

; Original CallProcess has three unused incoming home slots. EDI remains
; the native full interval. The last three slots hold the unspent ns,
; current PC and saved outer delay for recursive event dispatch.
EXTERN Hf1OldBlockEntry:QWORD
Hf1GateBlockEntry PROC
    mov rax, gs:[30h]
    cmp rax, Hf1ScriptTeb
    jne entry_original
    mov eax, -1
    cmp edx, Hf1ScriptWhole
    cmove eax, Hf1ScriptNs
    mov DWORD PTR [rsp+38h], eax
entry_original:
    jmp Hf1OldBlockEntry
Hf1GateBlockEntry ENDP

EXTERN Hf1BeginWait:PROC
EXTERN Hf1OldBlockCommand:QWORD
EXTERN Hf1NextBlockCommand:QWORD
Hf1GateBlockCommand PROC
    mov rax, gs:[30h]
    cmp rax, Hf1ScriptTeb
    jne block_old
    mov eax, DWORD PTR [rbx+30h]
    mov DWORD PTR [rsp+40h], eax
    mov DWORD PTR [rsp+44h], 0
    mov eax, DWORD PTR [r8+rcx*8]
    cmp eax, 4                   ; WAIT
    je block_timed
    cmp eax, 36                  ; SOUNDFADE
    jne block_old
block_timed:
    mov edx, DWORD PTR [rsp+38h]
    cmp edx, -1                  ; explicit times outside the frame
    je block_old
    mov rax, Hf1WaitActive
    mov QWORD PTR [rsp+48h], rax
    mov DWORD PTR [rsp+44h], 1
    mov rcx, rbx
    call Hf1BeginWait
    mov edx, eax
    mov rax, [rbx]
    jmp Hf1NextBlockCommand      ; retain the native virtual call
block_old:
    jmp Hf1OldBlockCommand
Hf1GateBlockCommand ENDP

EXTERN Hf1OldBlockReturn:QWORD
EXTERN Hf1NextBlockReturn:QWORD
Hf1GateBlockReturn PROC
    mov rax, gs:[30h]
    cmp rax, Hf1ScriptTeb
    jne return_old
    cmp DWORD PTR [rsp+44h], 0
    je return_check
    mov rax, Hf1WaitActive
    mov edx, DWORD PTR [rax+20h]
    ; A script can reduce a variable threshold while it waits. No
    ; interval before this invocation is available to its successors.
    cmp edx, DWORD PTR [rsp+38h]
    cmova edx, DWORD PTR [rsp+38h]
    mov DWORD PTR [rsp+38h], edx
    mov rax, QWORD PTR [rsp+48h]
    mov Hf1WaitActive, rax
return_check:
    mov eax, DWORD PTR [rsp+40h]
    cmp eax, DWORD PTR [rbx+30h]
    jne return_old
    ; A command that kept its PC needs a later update. Keep the compact
    ; flag intact so its successors can run as soon as it completes.
    jmp Hf1NextBlockReturn       ; original CallProcess epilogue
return_old:
    jmp Hf1OldBlockReturn
Hf1GateBlockReturn ENDP

; The interpreter has evaluated its own unsigned threshold. Only the
; unused part of this interval may advance the next command in a block.
CheckDelay MACRO suffix:req, elapsed:req, threshold:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
Hf1Gate&suffix PROC
    mov rax, gs:[30h]
    cmp rax, Hf1ScriptTeb
    jne pass
    mov r11, Hf1WaitActive
    test r11, r11
    jz pass
    cmp QWORD PTR [r11], rsi
    jne pass
    mov eax, elapsed
    sub eax, threshold
    jb pass
    mov QWORD PTR [r11+10h], 0   ; completed, no history for a new wait
    imul eax, eax, 1000000
    add DWORD PTR [r11+20h], eax
pass:
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

CheckDelay BlockDelay, edx, r14d
CheckDelay BlockFade, <DWORD PTR [rsi+38h]>, <DWORD PTR [rdi+0ch]>

EXTERN Hf1OldBlockVolume:QWORD
EXTERN Hf1NextBlockVolume:QWORD
Hf1GateBlockVolume PROC
    mov r11, gs:[30h]
    cmp r11, Hf1ScriptTeb
    jne volume_old
    mov r11, Hf1WaitActive
    test r11, r11
    jz volume_old
    cmp QWORD PTR [r11], rsi
    jne volume_old
    movss xmm1, DWORD PTR [r11+24h]
    jmp Hf1NextBlockVolume
volume_old:
    jmp Hf1OldBlockVolume
Hf1GateBlockVolume ENDP

ConvertMs AnimBlend, xmm0, r15d
ConvertMs AnimTransition, xmm6, r15d
ConvertMs RecordBlend, xmm2, r14d, 0, , Record
ConvertMs RecordSpeed, xmm0, r9d, 0, , Record

; PlayStep reads the global scaled time. Camera keys and targets use
; the source clock. Both sample the native curve with its own easing.
RecordKey MACRO suffix:req, scalar:req, fraction:req, wide:=<0>
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1RecordTeb
    jne pass
    IF wide
        cvtsi2sd scalar, rax
        addsd scalar, fraction
    ELSE
        cvtsi2ss scalar, rax
        addss scalar, fraction
    ENDIF
    pop r11
    popfq
    jmp Hf1Next&suffix
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

RecordKey RecordEye, xmm3, Hf1RealCarry
RecordKey RecordTarget, xmm3, Hf1RealCarry
RecordKey RecordHuman, xmm8, Hf1TimeCarry
RecordKey RecordActor, xmm6, Hf1TimeCarry
RecordKey RecordVehicle, xmm7, Hf1TimeCarry
RecordKey RecordProp, xmm1, Hf1RecordCarry, 1

; Immediately after the original Ease calls. Both sites retain the
; caller's 32-byte home space. The native stack outputs are sparse.
EXTERN Hf1EyeCurve:PROC
EXTERN Hf1TargetCurve:PROC
EXTERN Hf1CurveDelta:PROC
CurvePoint MACRO suffix:req, dest:req, lastKey:req, evaluate:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1RecordTeb
    jne pass
    pop r11
    popfq
    movaps xmm3, xmm0
    lea rcx, [dest+0Ch]
    lea rdx, [r13+0Ch]
    lea r8, [lastKey+0Ch]
    call evaluate
    jmp Hf1Next&suffix
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

CurvePoint CurveEye, rbx, rbp, Hf1EyeCurve
CurvePoint CurveTarget, rbp, r15, Hf1TargetCurve

EXTERN Hf1OldCurveDelta:QWORD
EXTERN Hf1NextCurveDelta:QWORD
Hf1GateCurveDelta PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1RecordTeb
    jne nativeDelta
    pop r11
    popfq
    lea rcx, [rbx+0Ch]
    lea rdx, [rbp+0Ch]
    lea r8, [rsp+20h]
    call Hf1CurveDelta
    movsd xmm6, qword ptr [rsp+20h]
    movss xmm7, dword ptr [rsp+28h]
    xorps xmm0, xmm0  ; the following subps consumes the already formed difference
    jmp Hf1NextCurveDelta
nativeDelta:
    pop r11
    popfq
    jmp Hf1OldCurveDelta
Hf1GateCurveDelta ENDP

; Whole timestamps equal to the current key normally mean "use that
; pose". A positive fraction is inside the *following* interval. Do not
; cross the last key, duplicate timestamps or a reversed/absent track.
RecordStart MACRO suffix:req, startValue:req, following:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    cmp eax, startValue
    jne pass
    mov r11, gs:[30h]
    cmp r11, Hf1RecordTeb
    jne pass
    cmp dword ptr Hf1TimeCarry, 0
    je pass
    mov r11, following
    test r11, r11
    jz pass
    cmp eax, dword ptr [r11]
    jae pass
    pop r11
    popfq
    jmp Hf1Next&suffix
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

RecordStart RecordHumanStart, r8d, rcx
RecordStart RecordActorStart, r8d, <qword ptr [r14+8]>
RecordStart RecordVehicleStart, r8d, <qword ptr [rdx+8]>
RecordStart RecordPropStart, r9d, <qword ptr [rdx+8]>

EXTERN Hf1OldRecordTrack:QWORD
EXTERN Hf1NextRecordTrack:QWORD
Hf1GateRecordTrack PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1RecordTeb
    jne nativeTrack
    cmp r14d, Hf1TimeWhole
    jne nativeTrack
    cvtdq2ps xmm2, xmm2
    addss xmm2, Hf1TimeCarry
    movss xmm1, dword ptr [rdx+r9*4+0Ch]
    pop r11
    popfq
    jmp Hf1NextRecordTrack
nativeTrack:
    pop r11
    popfq
    jmp Hf1OldRecordTrack
Hf1GateRecordTrack ENDP

; Compute the current endpoint using the fractional displacement.
; The engine bounds the ray and tests the actual segment immediately.
Hf1GateProjectile PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne native_projectile
    mov rax, [rsp]
    cmp eax, Hf1TimeWhole
    jne native_projectile
    push rcx
    push rdx
    push r8
    push r9
    push r10
    push r11
    sub rsp, 70h
    lea rcx, [rdi+rbx]
    lea rdx, [rsp+20h]
    movaps [rsp+30h], xmm2
    movaps [rsp+40h], xmm3
    movaps [rsp+50h], xmm4
    movaps [rsp+60h], xmm5
    call Hf1ShotStep
    movss xmm15, dword ptr [rsp+20h]
    movss xmm7, dword ptr [rsp+24h]
    movss xmm6, dword ptr [rsp+28h]
    movss dword ptr [rbp-70h], xmm7
    movaps xmm2, [rsp+30h]
    movaps xmm3, [rsp+40h]
    movaps xmm4, [rsp+50h]
    movaps xmm5, [rsp+60h]
    add rsp, 70h
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rcx
    pop rax
    popfq
    jmp Hf1NextProjectile
native_projectile:
    pop rax
    popfq
    jmp Hf1OldProjectile
Hf1GateProjectile ENDP

; XMM2 is t in from + t * delta. The hit must be in this segment.
; Use the bone order bias only to rank eligible hits, in metres.
Hf1GateShotRank PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1BoneTeb
    jne native_rank
    xorps xmm0, xmm0
    ucomiss xmm2, xmm0
    jb outside_bone
    ucomiss xmm2, Hf1Unit
    ja outside_bone
    mulss xmm2, Hf1BoneLength
    addss xmm2, xmm1
    mulss xmm2, xmm2
    jmp finish_rank
outside_bone:
    movd xmm2, Hf1NoHit
finish_rank:
    pop rax
    popfq
    jmp Hf1NextShotRank
native_rank:
    pop rax
    popfq
    jmp Hf1OldShotRank
Hf1GateShotRank ENDP

; AI has shadow space for the original SetDir call. Advance each
; spring once, then keep the native basis and frame update.
Hf1GateScatter PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1ScatterTeb
    jne native_scatter
    pop rax
    popfq
    lea rcx, [rbx+68h]
    movsd xmm1, Hf1TimePrecise
    call mml_lean_step
    lea r8, [rsp+20h]
    lea rdx, [rsp+30h]
    xorps xmm5, xmm5
    xorps xmm1, xmm1
    movaps xmm4, xmm15
    jmp Hf1NextScatter
native_scatter:
    pop rax
    popfq
    jmp Hf1OldScatter
Hf1GateScatter ENDP

; Each entry replaces exactly one original CALL. The caller has already
; reserved shadow space and ECX is rnd(n)'s argument. Leave each original
; test, branch and action body in place. The chase passes rand() through
; a constant remainder and a signed countdown instead.
Trial MACRO suffix:req, site:req, operand:req
    LOCAL native
    EXTERN Hf1OldTrial&suffix:QWORD
    EXTERN Hf1NextTrial&suffix:QWORD
Hf1GateTrial&suffix PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne native
    mov edx, operand
    IF site EQ 8
        mov eax, -200
        cmp edx, eax
        cmovg edx, eax
        sub eax, edx
        mov edx, eax
        mov ecx, 800
    ENDIF
    mov r8d, site
    call Hf1Trial
    jmp Hf1NextTrial&suffix
native:
    jmp Hf1OldTrial&suffix
Hf1GateTrial&suffix ENDP
ENDM

Trial Panic, 0, 0
Trial Scream, 1, 0
Trial Crouch, 2, 6
Trial Stumble, 3, 111
Trial Idle, 4, <dword ptr [rsi+1ch]>
Trial Look, 5, ebx
Trial Search, 6, <dword ptr [r13+28h]>
Trial Back, 7, <dword ptr [r13+2ch]>
Trial Horn, 8, <dword ptr [rdi+rsi+58h]>

; Traffic is independent of the C_human solver. Keep the final fall
; speed in the element and use mean speed for the downward cast.
Hf1GatePedDrop PROC
    mov rax, gs:[30h]
    cmp rax, Hf1TickTeb
    jne native_drop
    cmp r12d, Hf1TimeWhole
    jne native_drop
    addss xmm7, xmm1
    movss dword ptr [rsi+94h], xmm7
    addss xmm7, xmm1
    mulss xmm7, Hf1Half
    mulss xmm7, xmm0
    jmp Hf1NextPedDrop
native_drop:
    jmp Hf1OldPedDrop
Hf1GatePedDrop ENDP

; X and Z contain the native accepted components. Finish the third
; component with the original multiplier, and recover the greeting
; timer for the next TEST. There is a native call on either exit.
Hf1GatePedStep PROC
    mov r11, gs:[30h]
    cmp r11, Hf1TickTeb
    jne native_ped
    cmp r12d, Hf1TimeWhole
    jne native_ped
    mov rcx, rsi
    movaps xmm1, xmm0
    movss xmm2, dword ptr [rbp-78h]
    mulss xmm2, xmm9
    movaps xmm3, xmm15
    call Hf1WalkerAdd
    mov eax, dword ptr [rsi+274h]
    movss xmm0, dword ptr [rsi+20h]
    movss xmm15, dword ptr [rsi+24h]
    jmp Hf1NextPedStep
native_ped:
    jmp Hf1OldPedStep
Hf1GatePedStep ENDP

; The weapon's action list has already subtracted the duration of
; each completed phase. RESTART must keep that remainder, and END
; may hand it to an immediately following shot of the same burst.
Hf1GateFireRestart PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1TickTeb
    jne native_restart
    cmp r12d, Hf1TimeWhole
    jne native_restart
    pop r11
    popfq
    jmp Hf1NextFireRestart
native_restart:
    pop r11
    popfq
    jmp Hf1OldFireRestart
Hf1GateFireRestart ENDP

Hf1GateFireEnd PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1TickTeb
    jne pass_fire
    cmp r12d, Hf1TimeWhole
    jne pass_fire
    mov Hf1FireOwner, 0
    cmp byte ptr [rdi+250h], 0
    je pass_fire
    cmp dword ptr [rdi+264h], r12d
    ja pass_fire
    mov r11w, word ptr [rdi+580h]
    mov Hf1FireItem, r11w
    mov Hf1FireOwner, rdi
pass_fire:
    pop r11
    popfq
    jmp Hf1OldFireEnd
Hf1GateFireEnd ENDP

NextShot MACRO suffix:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1TickTeb
    jne pass
    cmp rbx, Hf1FireOwner
    jne pass
    mov Hf1FireOwner, 0
    mov r11w, word ptr [rbx+580h]
    cmp r11w, Hf1FireItem
    jne pass
    cmp byte ptr [rbx+250h], 0
    je pass
    ; Only reset the low dword (step). The upper dword is the time
    ; already spent in the new phase. No extra shot or input is made.
    mov dword ptr [rbx+260h], 0
    pop r11
    popfq
    jmp Hf1Next&suffix
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

NextShot FireFoot
NextShot FireCar

; The source frame position was saved before actor updates. Its delta
; has the duration of the previous update. Replace the reciprocal and
; the 0 ms shortcut together, retaining the native multiply and stores.
Hf1GatePlayerRate PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1TickTeb
    jne native_rate
    cmp r15d, Hf1TimeWhole
    jne native_rate
    movss xmm1, Hf1PreviousRate
    pop r11
    popfq
    jmp Hf1NextPlayerRate
native_rate:
    pop r11
    popfq
    jmp Hf1OldPlayerRate
Hf1GatePlayerRate ENDP

; The integer root track chooses the same keys. Shift their two weights
; by opposite amounts before the original products, keeping the sum.
Weights MACRO suffix:req, later, earlier
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1TickTeb
    jne pass
    cmp r15d, Hf1TimeWhole
    jne pass
    IFNB <later>
        addss later, Hf1TimeCarry
    ENDIF
    IFNB <earlier>
        subss earlier, Hf1TimeCarry
    ENDIF
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

Weights Track, xmm8, xmm5
Weights Previous, xmm2, xmm5
Weights Rest, xmm5,
Weights Left, , xmm2

; Use the same retained fraction for all transform channels evaluated
; by the active interpolator set. The original division by 40 and the
; complete native evaluation (including Slerp) run in the trampoline.
KeyTime MACRO suffix:req, scalar:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1AnimationTeb
    jne pass
    mov r11, qword ptr [r14+1a0h]
    cmp r11, Hf1AnimationSet
    jne pass
    addss scalar, Hf1TimeCarry
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

KeyTime AnimPosition, xmm4
KeyTime AnimRotation, xmm3
KeyTime AnimScale, xmm4

; One load per selected contact normal. The shared constant in the image
; remains read-only. Other threads and unrelated sweeps take the trampoline.
Contact MACRO suffix:req
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push rax
    mov rax, gs:[30h]
    cmp rax, Hf1ContactTeb
    jne pass
    movss xmm1, Hf1Skin
    pop rax
    popfq
    jmp Hf1Next&suffix
pass:
    pop rax
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

Contact Legs
Contact BodySlide
Contact Head
Contact LocalLegs
Contact LocalBody
Contact LocalHead

; The renderer still owns respawning, clipping and vertex generation.
; Its input positions already include integrated wind and snow sway.
WeatherStep MACRO suffix:req, scalar, value
    LOCAL pass
    EXTERN Hf1Old&suffix:QWORD
    EXTERN Hf1Next&suffix:QWORD
Hf1Gate&suffix PROC
    pushfq
    push r11
    mov r11, gs:[30h]
    cmp r11, Hf1WeatherTeb
    jne pass
    cmp rdi, Hf1WeatherScene
    jne pass
    IFNB <scalar>
        IFNB <value>
            movss scalar, value
        ELSE
            xorps scalar, scalar
        ENDIF
    ENDIF
    pop r11
    popfq
    jmp Hf1Next&suffix
pass:
    pop r11
    popfq
    jmp Hf1Old&suffix
Hf1Gate&suffix ENDP
ENDM

WeatherStep WeatherRain, xmm9, Hf1WeatherMs
WeatherStep WeatherAlpha, xmm9, Hf1RainAlpha
WeatherStep WeatherWind, xmm0
WeatherStep WeatherSway

END
