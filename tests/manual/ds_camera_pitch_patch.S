.intel_syntax noprefix
.global _start
_start:
 # Normal camera path, after native position, collision and look-at updates.
 # Vertical input retains the original camera; horizontal input is allowed.
 test byte ptr [rdi+0x75],2
 jz done
 test byte ptr [rdi+0x74],8
 jnz done
 test dword ptr [rdi+0x120],0x7fffffff
 jnz done
 mov rax,[rdi]
 cmp byte ptr [rax+0x260],0
 jne done
 cmp byte ptr [rax+0x263],0
 jne done
 cmp byte ptr [rax+0x12c],0
 jne done
 test dword ptr [rax+0x304],0x7fffffff
 jnz done
 # Honor the native pitch bounds, even though the internal angle is untouched.
 vmovss xmm0,dword ptr [rip+angle]
 vucomiss xmm0,dword ptr [rax+0x1d4]
 jp done
 ja done
 vucomiss xmm0,dword ptr [rax+0x1d8]
 jb done
 # The native look-at right row is horizontal and unit length. Do not
 # apply to a rolled/degenerate basis or conceal a NaN from the native guard.
 mov ecx,[rax+0x14]
 or ecx,[rax+0x1c]
 test ecx,0x7fffffff
 jnz done
 vmovups xmm0,xmmword ptr [rax+0x10]
 vshufps xmm2,xmm0,xmm0,0xaa
 vmulss xmm3,xmm0,xmm0
 vfmadd231ss xmm3,xmm2,xmm2
 vucomiss xmm3,dword ptr [rip+norm_min]
 jb done
 vucomiss xmm3,dword ptr [rip+norm_max]
 ja done
 vmovups xmm3,xmmword ptr [rax+0x20]
 vcmpunordps xmm3,xmm3,xmm3
 vmovups xmm4,xmmword ptr [rax+0x30]
 vcmpunordps xmm4,xmm4,xmm4
 vorps xmm3,xmm3,xmm4
 vtestps xmm3,xmm3
 jnz done
 # H=(-R.z,0,R.x,0), U=(sin35*H.x,cos35,sin35*H.z,0),
 # F=(cos35*H.x,-sin35,cos35*H.z,0). Position and yaw stay native.
 # No angle recomputation, divide, sqrt, frame history or helper calls.
 vshufps xmm0,xmm0,xmm0,0xc6
 vxorps xmm0,xmm0,xmmword ptr [rip+neg_x]
 vmulps xmm1,xmm0,xmmword ptr [rip+sin_vec]
 vmulps xmm2,xmm0,xmmword ptr [rip+cos_vec]
 vinsertps xmm1,xmm1,dword ptr [rip+cos_vec],0x18
 vinsertps xmm2,xmm2,dword ptr [rip+minus_sin],0x18
 vmovups xmmword ptr [rax+0x20],xmm1
 vmovups xmmword ptr [rax+0x30],xmm2
done:
 # Same ABI and return address as the original call at 0x196ffd.
 jmp native_finalize
.p2align 4
neg_x: .long 0x80000000,0,0,0
sin_vec: .float 0.573576436351046,0,0.573576436351046,0
cos_vec: .float 0.819152044288992,0,0.819152044288992,0
minus_sin: .float -0.573576436351046
angle: .float 0.610865238198015
norm_min: .float 0.999
norm_max: .float 1.001
