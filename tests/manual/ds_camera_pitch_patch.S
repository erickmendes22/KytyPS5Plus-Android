.intel_syntax noprefix
.global _start
_start:
 # Original 18db5e: desired eye minus the actual look-at target.
 vsubps xmm2,xmm1,xmm0
 # Do not touch the special camera, lock-on, transition or vertical input.
 test byte ptr [rdi+0x75],2
 jz orbit_done
 test byte ptr [rdi+0x74],8
 jnz orbit_done
 test dword ptr [rdi+0x120],0x7fffffff
 jnz orbit_done
 cmp byte ptr [rax+0x12c],0
 jne orbit_done
 # +261 selects the parameter profile at 191e75; not a lock-on flag.
 cmp byte ptr [rax+0x260],0
 jne orbit_done
 cmp word ptr [rax+0x262],0
 jne orbit_done
 test dword ptr [rax+0x304],0x7fffffff
 jnz orbit_done
 vmovss xmm5,dword ptr [rip+angle]
 vucomiss xmm5,dword ptr [rax+0x1d4]
 jp orbit_done
 ja orbit_done
 vucomiss xmm5,dword ptr [rax+0x1d8]
 jb orbit_done
 # Only modify a finite, nondegenerate direction with equal homogeneous W.
 vcmpunordps xmm5,xmm2,xmm2
 vtestps xmm5,xmm5
 jnz orbit_done
 vextractps r8d,xmm2,1
 and r8d,0x7fffffff
 cmp r8d,0x7f800000
 jae orbit_done
 vextractps r8d,xmm2,3
 test r8d,0x7fffffff
 jnz orbit_done
 vshufps xmm5,xmm2,xmm2,0xaa
 vmulss xmm6,xmm2,xmm2
 vfmadd231ss xmm6,xmm5,xmm5
 vucomiss xmm6,dword ptr [rip+min_h2]
 jb orbit_done
 vucomiss xmm6,dword ptr [rip+max_h2]
 ja orbit_done
 # Normal mode: construct only the output eye f0 from the original yaw
 # and native subject pivot. No writes to e0, c0, d0 or scalar radii.
 jmp fixed_orbit
pitch_only:
 # Retain #936 behavior if the pivot or radius is not eligible.
 vsqrtss xmm6,xmm6,xmm6
 vmulss xmm6,xmm6,dword ptr [rip+tan_angle]
 vinsertps xmm2,xmm2,xmm6,0x10
orbit_done:
 vmovss xmm1,dword ptr [rdx+0xc]
 jmp orbit_tail
.p2align 4
angle: .float 0.6108652381980153
tan_angle: .float 0.7002075382097097
min_h2: .float 0.000001
max_h2: .float 100000000.0
.org 0x140,0x90
.global select_entry
select_entry:
 # Original branch at 18f106; f0 has already been copied to stack.
 cmp byte ptr [rdx+0x12c],0
 jne original_direct
 test byte ptr [r14+0x75],2
 jz slow
 test byte ptr [r14+0x74],8
 jnz slow
 test dword ptr [r14+0x120],0x7fffffff
 jnz slow
 cmp byte ptr [rdx+0x260],0
 jne slow
 cmp word ptr [rdx+0x262],0
 jne slow
 test dword ptr [rdx+0x304],0x7fffffff
 jnz slow
 # Live #940: flag 1 may persist even when the collision output f0 is
 # unchanged. Admit only 0/1 here, then certify actual post-collision geometry.
 cmp byte ptr [rdx+0x298],1
 ja slow
 vmovss xmm1,dword ptr [rip+angle]
 vucomiss xmm1,dword ptr [rdx+0x1d4]
 jp slow
 ja slow
 vucomiss xmm1,dword ptr [rdx+0x1d8]
 jb slow
 # Only select our fixed eye if it is still on the requested sphere after
 # the original collision solver. Otherwise retain the #936 selector.
 xor r9d,r9d
 vmovss xmm2,dword ptr [rdx+0x17c]
 vucomiss xmm2,dword ptr [rip+min_radius]
 jb old_focus
 vucomiss xmm2,dword ptr [rip+max_radius]
 ja old_focus
 vmovups xmm1,xmmword ptr [r14+0x180]
 vsubps xmm2,xmm1,xmmword ptr [rdx+0xc0]
 vextractps eax,xmm2,3
 test eax,0x7fffffff
 jnz old_focus
 vdpps xmm2,xmm2,xmm2,0x71
 vucomiss xmm2,dword ptr [rip+max_offset2]
 jp old_focus
 ja old_focus
 vsubps xmm1,xmm0,xmm1
 # Keep the native preemptive collision sample, but not the interpolated
 # radial state +174 (which includes earlier camera outputs).
 vmovss xmm4,dword ptr [rip+fixed_radius]
 cmp qword ptr [r14+0x10],0
 je select_radius
 test byte ptr [r14+0x74],0x20
 jz select_radius
 vmovss xmm5,dword ptr [rdx+0x2f8]
 vxorps xmm6,xmm6,xmm6
 vucomiss xmm5,xmm6
 jp old_focus
 jb select_radius
 vucomiss xmm5,dword ptr [rip+min_radius]
 jb old_focus
 vminss xmm4,xmm4,xmm5
select_radius:
 vmulss xmm4,xmm4,xmm4
 vdpps xmm2,xmm1,xmm1,0x71
 vsubss xmm2,xmm2,xmm4
 vandps xmm2,xmm2,xmmword ptr [rip+abs_mask]
 vucomiss xmm2,dword ptr [rip+radius2_tolerance]
 jp old_focus
 ja old_focus
 mov r9d,1
 jmp check_slope
old_focus:
 jmp collision_fallback
 .fill 3,1,0x90
check_slope:
 vcmpunordps xmm2,xmm1,xmm1
 vtestps xmm2,xmm2
 jnz slow
 vextractps eax,xmm1,3
 test eax,0x7fffffff
 jnz slow
 vshufps xmm2,xmm1,xmm1,0xaa
 vmulss xmm3,xmm1,xmm1
 vfmadd231ss xmm3,xmm2,xmm2
 vucomiss xmm3,dword ptr [rip+min_h2]
 jb slow
 vucomiss xmm3,dword ptr [rip+max_h2]
 ja slow
 vmovshdup xmm2,xmm1
 vxorps xmm4,xmm4,xmm4
 vucomiss xmm2,xmm4
 jbe slow
 vmulss xmm2,xmm2,xmm2
 vmulss xmm4,xmm3,dword ptr [rip+slope_min2]
 vucomiss xmm2,xmm4
 jb slow
 vmulss xmm4,xmm3,dword ptr [rip+slope_max2]
 vucomiss xmm2,xmm4
 ja slow
 # Preserve both native range clamps (18f15a..18f18e) even when they
 # require writes. Do not enter the motion-dependent interpolator merely
 # because a clamp is changing. Check both comparisons before either store.
 vmovss xmm5,dword ptr [rdx+0x1a4]
 vucomiss xmm5,dword ptr [rdx+0x1a8]
 jp slow
 seta r8b
 vmovss xmm6,dword ptr [rdx+0x1b8]
 vucomiss xmm6,dword ptr [rdx+0x1bc]
 jp slow
 jbe clamp_first
 vmovss dword ptr [rdx+0x1bc],xmm6
clamp_first:
 test r8b,r8b
 jz use_native_target
 vmovss dword ptr [rdx+0x1a8],xmm5
 # Native path already used for direct camera update. It constructs the
 # complete look-at matrix from f0 and c0, stores the same eye in +100,
 # and proceeds with the remaining original collision and transition code.
use_native_target:
 test r9d,r9d
 jnz fixed_view
original_direct:
 jmp select_direct
slow:
 jmp select_tail
.p2align 4
slope_min2: .float 0.4723551160563522
slope_max2: .float 0.5087870007099218


.org 0x380,0x90
collision_fallback:
 # If the fixed-pose certificate failed and collision state is set, retain
 # precisely the old slow path. Do not clear flags or rewrite a resolved eye.
 cmp byte ptr [rdx+0x298],0
 jne slow
 vsubps xmm1,xmm0,xmmword ptr [rdx+0xc0]
 jmp check_slope
.org 0x500,0x90
fixed_orbit:
 # Positive finite normal-profile distance only. Unlike #938, values below
 # 3 do not change the requested distance (collision is solved afterwards).
 vmovss xmm7,dword ptr [rax+0x17c]
 vucomiss xmm7,dword ptr [rip+min_radius]
 jb pitch_only
 vucomiss xmm7,dword ptr [rip+max_radius]
 ja pitch_only
 vmovups xmm5,xmmword ptr [rdi+0x180]
 vsubps xmm7,xmm5,xmm0
 vextractps r8d,xmm7,3
 test r8d,0x7fffffff
 jnz pitch_only
 vdpps xmm7,xmm7,xmm7,0x71
 vucomiss xmm7,dword ptr [rip+max_offset2]
 jp pitch_only
 ja pitch_only
 # Native preemptive collision sample from 190730, consumed by 18b8ca.
 # Only when that collision path is enabled and the sample is nonnegative.
 vmovss xmm9,dword ptr [rip+fixed_radius]
 cmp qword ptr [rdi+0x10],0
 je orbit_radius
 test byte ptr [rdi+0x74],0x20
 jz orbit_radius
 vmovss xmm7,dword ptr [rax+0x2f8]
 vxorps xmm8,xmm8,xmm8
 vucomiss xmm7,xmm8
 jp pitch_only
 jb orbit_radius
 vucomiss xmm7,dword ptr [rip+min_radius]
 jb pitch_only
 vminss xmm9,xmm9,xmm7
orbit_radius:
 # One sqrt/div for yaw, precomputed sin/cos. Radius is fixed in open
 # space, but a shorter verified preemptive collision sample wins.
 vsqrtss xmm6,xmm6,xmm6
 vmulss xmm7,xmm9,dword ptr [rip+cos_angle]
 vdivss xmm7,xmm7,xmm6
 vbroadcastss xmm7,xmm7
 vmulps xmm8,xmm2,xmm7
 vmulss xmm7,xmm9,dword ptr [rip+sin_angle]
 vinsertps xmm8,xmm8,xmm7,0x10
 vaddps xmm0,xmm5,xmm8
 # The only write is the native f0 output store. Collision still follows.
 jmp orbit_store
fixed_view:
 # Native look-at with temporary focus argument. No persistent target write.
 # Stack/prologue/return match the original 18f98e call.
 lea rdi,[rdx+0x10]
 lea rsi,[rbp-0x70]
 lea rdx,[r14+0x180]
 call native_look
 vmovups xmm0,xmmword ptr [rbp-0x70]
 mov rax,[r14]
 vmovups xmmword ptr [rax+0x100],xmm0
 # Do not apply the dynamic radial 174 override to a verified pose.
 # The preemptive collision limit is already incorporated. Native final
 # collision processing, distance feedback and validation remain intact.
 jmp after_radial
.p2align 4
abs_mask: .long 0x7fffffff,0x7fffffff,0x7fffffff,0x7fffffff
cos_angle: .float 0.819152044288992
sin_angle: .float 0.573576436351046
fixed_radius: .float 3.0
min_radius: .float 0.25
max_radius: .float 64.0
max_offset2: .float 64.0
radius2_tolerance: .float 0.002
