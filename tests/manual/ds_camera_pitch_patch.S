.intel_syntax noprefix
.global _start
_start:
 # Original 18db5e: desired eye minus the actual look-at target.
 vsubps xmm2,xmm1,xmm0
 # Read-only radius for native sphere solver. xmm15 is otherwise unused
 # in the entire leaf routine 18db30..18de14.
 vmovss xmm15,dword ptr [rax+0x17c]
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
 # Preserve XZ azimuth. Native 18db30 normalizes, computes radius and writes
 # f0, then 18de20 applies the original collision solver to that desired eye.
 vsqrtss xmm6,xmm6,xmm6
 vmulss xmm6,xmm6,dword ptr [rip+tan_angle]
 vinsertps xmm2,xmm2,xmm6,0x10
 # Preserve all native target/history fields. Only cap the radius when the
 # native focus is strictly inside the smaller sphere, with a margin.
 jmp cap_desired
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
cap_desired:
 # The native solver uses ctx+160 minus ctx+180 for the offset.
 # If the offset is not small enough, retain the native radius.
 vucomiss xmm15,dword ptr [rip+radius]
 jbe orbit_done
 vucomiss xmm15,dword ptr [rip+max_radius]
 ja orbit_done
 vmovups xmm7,xmmword ptr [rdi+0x160]
 vsubps xmm7,xmm7,xmmword ptr [rdi+0x180]
 vextractps r8d,xmm7,3
 test r8d,0x7fffffff
 jnz orbit_done
 vdpps xmm8,xmm7,xmm7,0x71
 vucomiss xmm8,dword ptr [rip+offset_max2]
 jp orbit_done
 ja orbit_done
 vmovss xmm15,dword ptr [rip+radius]
 jmp orbit_done
.org 0x380,0x90
.global radial_entry
radial_entry:
 # Original radial read (18fa5d). Preserve its inputs and original fields;
 # never feed a modified radius back into the next frame's state.
 vmovss xmm1,dword ptr [rax+0x174]
 test byte ptr [r14+0x75],2
 jz radial_done
 test byte ptr [r14+0x74],8
 jnz radial_done
 test dword ptr [r14+0x120],0x7fffffff
 jnz radial_done
 cmp byte ptr [rax+0x12c],0
 jne radial_done
 cmp byte ptr [rax+0x260],0
 jne radial_done
 cmp word ptr [rax+0x262],0
 jne radial_done
 test dword ptr [rax+0x304],0x7fffffff
 jnz radial_done
 cmp byte ptr [rax+0x298],0
 jne radial_done
 vmovss xmm7,dword ptr [rip+angle]
 vucomiss xmm7,dword ptr [rax+0x1d4]
 jp radial_done
 ja radial_done
 vucomiss xmm7,dword ptr [rax+0x1d8]
 jb radial_done
 vucomiss xmm1,dword ptr [rip+radius]
 jbe radial_done
 vucomiss xmm1,dword ptr [rip+max_radius]
 ja radial_done
 vmovups xmm7,xmmword ptr [r14+0x160]
 vsubps xmm7,xmm7,xmmword ptr [r14+0x180]
 vextractps ecx,xmm7,3
 test ecx,0x7fffffff
 jnz radial_done
 vdpps xmm7,xmm7,xmm7,0x71
 vucomiss xmm7,dword ptr [rip+offset_max2]
 jp radial_done
 ja radial_done
 vmovss xmm1,dword ptr [rip+radius]
radial_done:
 vbroadcastss xmm1,xmm1
 jmp radial_tail
.p2align 4
radius: .float 3.0
max_radius: .float 64.0
# 2.75 squared: keep a positive intersection margin for the native solver.
offset_max2: .float 7.5625
