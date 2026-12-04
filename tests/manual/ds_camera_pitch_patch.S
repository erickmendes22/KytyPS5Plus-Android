.intel_syntax noprefix
.global _start
_start:
 test byte ptr [r14+0x75],2
 jz done
 test byte ptr [r14+0x74],8
 jnz done
 cmp byte ptr [rax+0x260],0
 jne done
 cmp byte ptr [rax+0x263],0
 jne done
 # +118 means either camera axis is active, not vertical input.
 # +120 is the actual vertical input consumed at 18d0d3.
 test dword ptr [r14+0x120],0x7fffffff
 jnz done
 vmovss xmm1,dword ptr [rax+0x1d4]
 vmovd ecx,xmm1
 and ecx,0x7fffffff
 cmp ecx,0x7f800000
 jae done
 mov ecx,dword ptr [rax+0x1d8]
 and ecx,0x7fffffff
 cmp ecx,0x7f800000
 jae done
 vucomiss xmm1,dword ptr [rax+0x1d8]
 jp done
 jb done
 # Previous frame angle copied at 196dd4, BEFORE pose reconstruction.
 vmovss xmm2,dword ptr [r14+0x110]
 vmovd ecx,xmm2
 and ecx,0x7fffffff
 cmp ecx,0x7f800000
 jae done
 vmovss xmm3,dword ptr [r14+0x44]
 vmovd ecx,xmm3
 and ecx,0x7fffffff
 cmp ecx,0x7f800000
 jae done
 vxorps xmm4,xmm4,xmm4
 vucomiss xmm3,xmm4
 jbe done
 vmovss xmm1,dword ptr [rip+base_angle]
 # Subject translation: current obj+90 and prior context+260.
 # The game itself uses this displacement to translate the camera at 18c4e2.
 vmovups xmm4,xmmword ptr [rax+0x90]
 vsubps xmm4,xmm4,xmmword ptr [r14+0x260]
 vmovshdup xmm5,xmm4
 vshufps xmm6,xmm4,xmm4,0xaa
 vmulss xmm4,xmm4,xmm4
 vfmadd231ss xmm4,xmm6,xmm6
 # reject nonfinite displacement or implausibly large jumps
 vmovd ecx,xmm4
 and ecx,0x7fffffff
 cmp ecx,0x7f800000
 jae target_ready
 vmovd ecx,xmm5
 and ecx,0x7fffffff
 cmp ecx,0x7f800000
 jae target_ready
 vsqrtss xmm4,xmm4,xmm4
 vucomiss xmm4,dword ptr [rip+max_step]
 ja target_ready
 vandps xmm6,xmm5,xmmword ptr [rip+abs_mask]
 vucomiss xmm6,dword ptr [rip+max_step]
 ja target_ready
 # Ignore stationary and nearly vertical motion. Minimum horizontal
 # displacement is proportional to dt to avoid frame-rate dependence.
 vmulss xmm6,xmm3,dword ptr [rip+min_speed]
 vmaxss xmm6,xmm6,dword ptr [rip+min_step]
 vucomiss xmm4,xmm6
 jb target_ready
 vdivss xmm5,xmm5,xmm4
 vmulss xmm5,xmm5,dword ptr [rip+slope_weight]
 vmaxss xmm5,xmm5,dword ptr [rip+down_limit]
 vminss xmm5,xmm5,dword ptr [rip+up_limit]
 vsubss xmm1,xmm1,xmm5
target_ready:
 vminss xmm1,xmm1,dword ptr [rax+0x1d4]
 vmaxss xmm1,xmm1,dword ptr [rax+0x1d8]
 # Rate-limited interpolation from the pre-update angle rather than the
 # recomputed current pitch. Clamp the final result too (limits can change).
 vmulss xmm3,xmm3,dword ptr [rip+return_rate]
 vminss xmm3,xmm3,dword ptr [rip+one]
 vsubss xmm1,xmm1,xmm2
 vfmadd132ss xmm1,xmm2,xmm3
 vminss xmm0,xmm1,dword ptr [rax+0x1d4]
 vmaxss xmm0,xmm0,dword ptr [rax+0x1d8]
 vmovss dword ptr [rax+0x130],xmm0
 vmovss dword ptr [rax+0x140],xmm0
done:
 lea rbx,[rbp-0x70]
 mov rdi,rbx
 jmp tail_continue
.align 16
abs_mask: .long 0x7fffffff,0x7fffffff,0x7fffffff,0x7fffffff
base_angle: .long 0x3f1c61aa
up_limit: .float 0.261799387799
 down_limit: .float -0.174532925199
slope_weight: .float 0.35
min_speed: .float 0.5
min_step: .float 0.005
max_step: .float 2.0
return_rate: .float 4.0
one: .float 1.0
