.intel_syntax noprefix
.global _start
# Sampling begins after the native context builder. One active context at a time.
_start:
 push rdi
 call native_setup
 mov rdi,[rsp]
 mov eax,1
 lock xadd qword ptr [rip+counter],rax
 test al,15
 jnz setup_done
 mov r8,rax
 xor eax,eax
 lock cmpxchg qword ptr [rip+active],rdi
 jne setup_done
 inc r8
 mov [rip+seq],r8
 mov rax,[rdi]
 mov [rip+object],rax
 mov dword ptr [rip+mask],0
 xor esi,esi
 call snapshot
setup_done:
 pop rdi
 ret
.p2align 4
.global orbit_trace
orbit_trace:
 push rdi
 mov esi,1
 call snapshot
 mov rdi,[rsp]
 call native_orbit
 mov rdi,[rsp]
 mov esi,2
 call snapshot
 pop rdi
 ret
.p2align 4
.global collision_trace
collision_trace:
 push rdi
 call native_collision
 mov rdi,[rsp]
 mov esi,3
 call snapshot
 pop rdi
 ret
.p2align 4
.global view_trace
view_trace:
 push rdi
 call native_view
 mov rdi,[rsp]
 mov esi,4
 call snapshot
 pop rdi
 ret
.p2align 4
.global finalize_trace
finalize_trace:
 push rdi
 mov esi,5
 call snapshot
 pop rdi
 jmp native_finalize
.p2align 4
.global validated_trace
validated_trace:
 push rsi
 call native_update
 mov rdi,[rsp]
 mov esi,6
 call snapshot
 pop rsi
 ret
.p2align 4
.global output_trace
output_trace:
 push rdi
 call native_output
 mov rdi,[rsp]
 cmp [rip+active],rdi
 jne output_done
 mov esi,7
 call snapshot
 cmp qword ptr [rip+callback],0
 je release_sample
 lea rdi,[rip+trace_data]
 call qword ptr [rip+callback]
release_sample:
 mov qword ptr [rip+active],0
output_done:
 pop rdi
 ret
.p2align 4
snapshot:
 cmp [rip+active],rdi
 jne snapshot_done
 mov rax,[rdi]
 test rax,rax
 jz snapshot_done
 cmp [rip+object],rax
 jne snapshot_done
 mov ecx,esi
 imul esi,esi,320
 lea rdx,[rip+records]
 add rdx,rsi
 mov r8d,[rdi+0x74]
 mov [rdx],r8d
 mov r8d,[rdi+0x18]
 mov [rdx+4],r8d
 mov r8,[rdi+0x10]
 mov [rdx+8],r8
.macro copy16 source, src_off, dst_off
 vmovups xmm0,xmmword ptr [\source+\src_off]
 vmovups xmmword ptr [rdx+\dst_off],xmm0
.endm
 copy16 rdi,0x44,16
 copy16 rdi,0x120,32
 copy16 rdi,0x160,48
 copy16 rdi,0x180,64
 copy16 rdi,0x190,80
 copy16 rax,0x10,96
 copy16 rax,0x20,112
 copy16 rax,0x30,128
 copy16 rax,0x40,144
 copy16 rax,0x50,160
 copy16 rax,0xb0,176
 copy16 rax,0xc0,192
 copy16 rax,0xd0,208
 copy16 rax,0xe0,224
 copy16 rax,0xf0,240
 copy16 rax,0x100,256
 copy16 rax,0x174,272
 mov r8,[rax+0x1d4]
 mov [rdx+288],r8
.macro copy4 src_off,dst_off
 mov r8d,[rax+\src_off]
 mov [rdx+\dst_off],r8d
.endm
 copy4 0x260,296
 copy4 0x298,300
 copy4 0x2f8,304
 copy4 0x304,308
 copy4 0x12c,312
 copy4 0x2ec,316
 bts dword ptr [rip+mask],ecx
snapshot_done:
 ret
.org 0x3800,0x90
trace_data:
 .ascii "DSCAM940"
callback: .quad 0
counter: .quad 0
active: .quad 0
seq: .quad 0
mask: .quad 0
object: .quad 0
 .quad 0
records: .zero 2560
