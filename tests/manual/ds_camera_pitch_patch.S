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
 jmp stable_orbit
orbit_done:
 vmovss xmm1,dword ptr [rdx+0xc]
 jmp orbit_tail
.p2align 4
angle: .float 0.6108652381980153
tan_angle: .float 0.7002075382097097
min_h2: .float 0.000001
max_h2: .float 100000000.0
.org 0x100,0x90
.global select_entry
select_entry:
 # Original branch at 18f106; f0 has already been copied to stack.
 cmp byte ptr [rdx+0x12c],0
 jne use_native_target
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
 cmp byte ptr [rdx+0x298],0
 jne slow
 vmovss xmm1,dword ptr [rip+angle]
 vucomiss xmm1,dword ptr [rdx+0x1d4]
 jp slow
 ja slow
 vucomiss xmm1,dword ptr [rdx+0x1d8]
 jb slow
 # Certify that the already collision-processed f0 is really at 35 degrees
 # around the actual c0 focus. Do not override a shortened/off-axis pose.
 vsubps xmm1,xmm0,xmmword ptr [rdx+0xc0]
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
 jmp select_direct
slow:
 jmp select_tail
.p2align 4
slope_min2: .float 0.4723551160563522
slope_max2: .float 0.5087870007099218
.org 0x300,0x90
# Native subject pivot: ctx+180 is copied from obj+b0 at 18b66e.
# In normal neutral camera, remove the dynamic dolly relative to this pivot.
# Desired eye and look-at share the same anchor; leave collision afterwards.
stable_orbit:
 vmovups xmm5,xmmword ptr [rdi+0x180]
 vsubps xmm7,xmm5,xmm0
 vextractps r8d,xmm7,3
 test r8d,0x7fffffff
 jnz orbit_angle
 vandps xmm8,xmm7,xmmword ptr [rip+abs_mask]
 vcmpleps xmm8,xmm8,xmmword ptr [rip+offset_limit]
 vmovmskps r8d,xmm8
 cmp r8d,15
 jne orbit_angle
 # Keep the source radius guard: only ordinary positive finite distances.
 vmovss xmm7,dword ptr [rax+0x17c]
 vucomiss xmm7,dword ptr [rip+min_radius]
 jb orbit_angle
 vucomiss xmm7,dword ptr [rip+max_radius]
 ja orbit_angle
 # Cap the native desired radius at 3.0 (never extend a shorter native radius).
 # Fixed 3.0-unit sphere for ordinary 4.0+ profiles. One sqrt and div,
 # rather than the original direction normalization + sphere intersection.
 vminss xmm9,xmm7,dword ptr [rip+radius]
 vsqrtss xmm6,xmm6,xmm6
 vmulss xmm7,xmm9,dword ptr [rip+cos_angle]
 vdivss xmm7,xmm7,xmm6
 vbroadcastss xmm7,xmm7
 vmulps xmm8,xmm2,xmm7
 vmulss xmm7,xmm9,dword ptr [rip+sin_angle]
 vinsertps xmm8,xmm8,xmm7,0x10
 # Translate the original desired direction, not the view matrix. Keep all
 # native focus copies coherent for the following collision/interpolation.
 vaddps xmm7,xmm5,xmm2
 vmovups xmmword ptr [rax+0xe0],xmm7
 vmovups xmmword ptr [rax+0xc0],xmm5
 vmovups xmmword ptr [rax+0xd0],xmm5
 vmovups xmmword ptr [rdi+0x160],xmm5
 vmovss dword ptr [rax+0x17c],xmm9
 # The native radial override at 18fa5d must not zoom out past the new radius.
 # Preserve every nearer value (collision or fadeback), NaN, and special modes.
 vmovss xmm7,dword ptr [rax+0x174]
 vucomiss xmm7,xmm9
 jbe capped
 vmovss dword ptr [rax+0x174],xmm9
capped:
 vaddps xmm0,xmm5,xmm8
 jmp orbit_store
orbit_angle:
 # Retain #936 pitch-only behavior when the subject pivot is invalid.
 vsqrtss xmm6,xmm6,xmm6
 vmulss xmm6,xmm6,dword ptr [rip+tan_angle]
 vinsertps xmm2,xmm2,xmm6,0x10
 jmp orbit_done
.p2align 4
abs_mask: .long 0x7fffffff,0x7fffffff,0x7fffffff,0x7fffffff
offset_limit: .float 8,8,8,0
cos_angle: .float 0.819152044288992
sin_angle: .float 0.573576436351046
radius: .float 3.0
min_radius: .float 0.25
max_radius: .float 64.0
