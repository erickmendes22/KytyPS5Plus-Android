// FEXCore backend for Cpu::GuestCpu (ARM64 hosts). Bring-up mirrors Source/Tools/FEXInterpreter
// minus the ELF loader, so it runs without a RootFS: guest code here is raw x86-64 bytes.

#include "cpu/guestCpuFex.h"
#include "cpu/demonsGuestWriteHistory.h"
#include "kernel/demonsRayOriginWatch.h"
#include "cpu/guestTscPolicy.h"
#include "cpu/fexDecodeDiagnostics.h"
#include "cpu/hleThreadDiagnostics.h"
#include <dlfcn.h>
#include <algorithm>
#include <cerrno>
#include <sys/syscall.h>
#include <ucontext.h>

#include "common/hostFaultAccess.h"
#include "common/guestFaultWitness.h"
#include "common/signalOrigin.h"

#include "ArchHelpers/MContext.h"
#include "CodeLoader.h"
#include "Common/Config.h"
#include "Common/HostFeatures.h"
#include "PortabilityInfo.h"
#include "VDSO_Emulation.h"
#include "FEXHeaderUtils/Syscalls.h"
#include "LinuxSyscalls/Utils/Threads.h"
#include "LinuxSyscalls/x64/Syscalls.h"

#include <FEXCore/Utils/Allocator.h>
#include <FEXCore/Utils/PrctlUtils.h>

#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

extern char** environ;

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <pthread.h>
#include <unistd.h>

namespace Cpu::GuestCpu {
namespace {

using Fex::Runtime;

constexpr uint64_t kGuestCodeChunkSize = 64 * 1024;
constexpr uint64_t kRedZoneSkip        = 256; // SysV red zone below an interrupted RSP
constexpr uint64_t kEntryStackSlack    = 64;  // headroom below a stack top before the first call

Runtime g_runtime {};

std::atomic<HostFaultHandler> g_fault_handler {nullptr};


struct AttachedGuestThread {
	FEX::HLE::ThreadStateObject* state     = nullptr;
	uint64_t                     stack_top = 0;
};
thread_local AttachedGuestThread t_attached {};

// Bump arena for guest code. Chunks are RWX and never remapped, so a stub that has been handed out
// is never written again and can be fetched by the translator at any time.
std::mutex g_code_mutex;
uint64_t   g_code_cursor = 0;
uint64_t   g_code_end    = 0;

[[noreturn]] void Die(const char* message) {
	std::fprintf(stderr, "kyty guest cpu: %s\n", message);
	std::abort();
}

// CPUState is non-copyable; save only what a re-entrant guest call must preserve.
struct SavedGuestRegs {
	uint64_t                               rip {};
	uint64_t                               gregs[16] {};
	uint64_t                               avx_high[16][2] {};
	FEXCore::Core::CPUState::XMMRegs       xmm {};
	uint8_t                                flags[48] {};
	uint32_t                               pf_raw {}, af_raw {}, mxcsr {};

	void Save(const FEXCore::Core::CPUState& s) {
		rip = s.rip;
		std::memcpy(gregs, s.gregs, sizeof(gregs));
		std::memcpy(avx_high, s.avx_high, sizeof(avx_high));
		std::memcpy(&xmm, &s.xmm, sizeof(xmm));
		std::memcpy(flags, s.flags, sizeof(flags));
		pf_raw = s.pf_raw;
		af_raw = s.af_raw;
		mxcsr  = s.mxcsr;
	}

	void Restore(FEXCore::Core::CPUState& s) const {
		s.rip = rip;
		std::memcpy(s.gregs, gregs, sizeof(gregs));
		std::memcpy(s.avx_high, avx_high, sizeof(avx_high));
		std::memcpy(&s.xmm, &xmm, sizeof(xmm));
		std::memcpy(s.flags, flags, sizeof(flags));
		s.pf_raw = pf_raw;
		s.af_raw = af_raw;
		s.mxcsr  = mxcsr;
	}
};

// Read using the existing fault-safe kernel-mediated reader; never dereference
// guest code or RSI directly in a SIGSEGV handler. Save errno across diagnostics.
static Cpu::DemonsGuestWriteHistory::Evidence CaptureVertexFaultEvidence(uint64_t address,const GuestRegisters& regs,void* ucontext){
    Cpu::DemonsGuestWriteHistory::Evidence e;
    const int saved_errno=errno;
    auto& w=e.words;
    w[0]=Cpu::DecodeDiagnostics::ReadSelf(Kernel::AddressFold::Fold(regs.rip),w.data()+1,32);
    if(regs.gpr[GuestRegisters::kRsp])
        w[5]=Cpu::DecodeDiagnostics::ReadSelf(Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRsp]),w.data()+6,64);
    const auto src=Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRsi]);
    const auto dst=Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRdi]);
    const uint64_t offset=address&((1ull<<20)-1);
    // Exact page boundary and matching RDI: a copy candidate, not proof of
    // instruction semantics. Include the last partial page of the XYZ range.
    if(src&&dst==address&&offset<31488&&!(address&4095)){
        std::array<uint32_t,1024> page{};
        const auto bytes=std::min<uint64_t>(4096,31488-offset);
        w[17]=src;
        // Restrict this to the decoded first vmovdqu [rdi],xmm0 instruction.
        // FEX's static vector mapping is the same mapping used by its signal
        // delegator. Capture host opcode as a separate cross-check.
        const auto* code=reinterpret_cast<const uint8_t*>(w.data()+1);
        if(regs.rip==0x910003fb0ull&&w[0]>=4&&code[0]==0xc5&&code[1]==0xfa&&code[2]==0x7f&&code[3]==0x07){
            const auto& cfg=Fex::GetRuntime().signals->GetConfig();
            using namespace FEX::ArchHelpers::Context;
            const auto* fp=reinterpret_cast<const HostFPRState*>(&GetMContext(ucontext)->__reserved[0]);
            if(cfg.SRAFPRCount>0&&cfg.SRAFPRMapping[0]<32&&fp->Head.Magic==FPR_MAGIC&&fp->Head.Size>=sizeof(HostFPRState)){
                const auto value=GetArmFPR(ucontext,cfg.SRAFPRMapping[0]);
                std::memcpy(w.data()+19,&value,16);
                w[18]=1;w[26]=cfg.SRAFPRMapping[0];
            }
            w[23]=Cpu::DecodeDiagnostics::ReadSelf(src,w.data()+21,16);
            w[24]=GetPc(ucontext);
            Cpu::DecodeDiagnostics::ReadSelf(w[24],w.data()+25,4);
            // The second stack word repeatedly pointed to the same guest code.
            // Record bytes around that candidate; a stack word alone is not a return address.
            if(offset==0&&w[5]>=16&&w[7]>=48){
                w[27]=w[7]-48;
                w[28]=Cpu::DecodeDiagnostics::ReadSelf(Kernel::AddressFold::Fold(w[27]),w.data()+29,64);
            }
        }
        w[14]=Cpu::DecodeDiagnostics::ReadSelf(src,page.data(),bytes);
        if(w[14]==bytes){
            w[15]=14695981039346656037ull;
            for(size_t i=0;i<bytes/4;++i){
                const uint32_t x=page[i];
                w[15]^=x;w[15]*=1099511628211ull;
                w[16]+=(x&0x7f800000u)==0x7f800000u&&(x&0x007fffffu)!=0;
            }
        }
    }
    errno=saved_errno;
    return e;
}

// Lazy acquisition only when the sampled renderer write-fault requests it.
// Recover the actual x86 instruction on the originating FEX thread.
bool CaptureWriteFault(void* signal, Common::GuestFaultWitness::Evidence& out) {
    GuestRegisters regs{};
    if(!CaptureFaultingGuestRegisters(signal,&regs))return false;
    const int saved_errno=errno;
    out.rip=regs.rip;
    out.fs_base=regs.fs_base;
    std::copy(std::begin(regs.gpr),std::end(regs.gpr),out.gpr.begin());
    out.code_bytes=static_cast<uint32_t>(Cpu::DecodeDiagnostics::ReadSelf(
        Kernel::AddressFold::Fold(regs.rip),out.code.data(),out.code.size()));
    errno=saved_errno;
    return out.code_bytes!=0;
}

// FEX delivers Kyty's SIGSEGV hook through the signal delegator, before its own handling.
bool HostSigsegv(FEXCore::Core::InternalThreadState* /*thread*/, int /*sig*/, void* info, void* ucontext) {
	auto* handler = g_fault_handler.load(std::memory_order_acquire);
	if (handler == nullptr) {
		return false;
	}
	const auto* si       = static_cast<const siginfo_t*>(info);
	const bool  is_write = Common::HostException::IsWriteFault(ucontext);
	Common::HostException::RecordFaultRegisters(ucontext);
	const auto address=reinterpret_cast<uintptr_t>(si->si_addr);
    Common::GuestFaultWitness::Scope fault_scope(Kernel::AddressFold::Fold(address),ucontext,
        is_write?CaptureWriteFault:nullptr);
	const bool trace=is_write&&Cpu::DemonsGuestWriteHistory::ShouldRecord(address);
	GuestRegisters regs{};
	const bool exact=trace&&CaptureFaultingGuestRegisters(ucontext,&regs);
    Cpu::DemonsGuestWriteHistory::Evidence evidence{};
    if(exact&&Cpu::DemonsGuestWriteHistory::vertex_only.load(std::memory_order_relaxed))
        evidence=CaptureVertexFaultEvidence(address,regs,ucontext);
    else if(exact&&regs.gpr[GuestRegisters::kRsi]&&regs.gpr[GuestRegisters::kRdi]){
        // Bounded candidate code bytes, not a full store trace. Read only
        // when the reported destination is in the faulting 64 KiB window.
        const auto dst=Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRdi]);
        if((dst>>16)==(address>>16)||Cpu::DemonsGuestWriteHistory::RayCandidateWindow(address)){
            const int saved_errno=errno;
            evidence.words[0]=Cpu::DecodeDiagnostics::ReadSelf(
                Kernel::AddressFold::Fold(regs.rip),evidence.words.data()+1,32);
            if(regs.gpr[GuestRegisters::kRsp])
                evidence.words[5]=Cpu::DecodeDiagnostics::ReadSelf(
                    Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRsp]),evidence.words.data()+6,64);
            // A possible RDI/RSI copy source. No assertion about instruction
            // semantics or execution after the fault; export its candidate hash.
            if(Cpu::DemonsGuestWriteHistory::RayCandidateWindow(address)){
                const uint64_t target=(address&~0xfffffull)+0x73800ull;
                const auto src=Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRsi]);
                if(dst<=target&&target-dst<65536&&src<=UINT64_MAX-(target-dst)-2048){
                    std::array<uint32_t,512> row{};
                    const auto from=src+target-dst;
                    evidence.words[17]=from;
                    evidence.words[14]=Cpu::DecodeDiagnostics::ReadSelf(from,row.data(),2048);
                    if(evidence.words[14]==2048){
                        uint64_t hash=14695981039346656037ull;
                        for(auto w:row)hash=(hash^w)*1099511628211ull;
                        evidence.words[15]=hash;
                    }
                }
            }
            errno=saved_errno;
        }
    }
	bool handled=false;
    namespace O=Libs::LibKernel::DemonsRayOriginWatch;
    if(is_write&&O::Enabled()&&O::CandidatePage(address)){
        const int saved_errno=errno;
        O::FaultContext capture;
        capture.guest_instruction=exact;
        if(exact){
            capture.rip=regs.rip;
            std::copy(std::begin(regs.gpr),std::end(regs.gpr),capture.gpr.begin());
            capture.code_bytes=Cpu::DecodeDiagnostics::ReadSelf(Kernel::AddressFold::Fold(regs.rip),capture.code.data(),capture.code.size());
            if(regs.gpr[GuestRegisters::kRsp])
                capture.stack_bytes=Cpu::DecodeDiagnostics::ReadSelf(Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRsp]),capture.stack.data(),capture.stack.size());
            const auto dst=Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRdi]);
            const auto src=Kernel::AddressFold::Fold(regs.gpr[GuestRegisters::kRsi]);
            const auto row=O::RowOf(address);
            // Candidate for a forward copy only. The original opcode and registers
            // must independently establish source and destination semantics.
            if(dst&&src&&dst<=row&&row-dst<65536&&src<=UINT64_MAX-(row-dst)-O::W::RowBytes){
                capture.source=src+row-dst;
                capture.source_bytes=Cpu::DecodeDiagnostics::ReadSelf(capture.source,capture.source_words.data(),O::W::RowBytes);
            }
        }
        errno=saved_errno;
        O::ContextScope context(&capture);
        handled=handler(address,is_write);
    }else handled=handler(address,is_write);
	if(handled&&trace)Cpu::DemonsGuestWriteHistory::Record(address,exact?regs.rip:0,regs.gpr[GuestRegisters::kRsi],regs.gpr[GuestRegisters::kRdi],regs.gpr[GuestRegisters::kRcx],exact?regs.gpr:nullptr,&evidence);
	return handled;
}

void FexMsgHandler(LogMan::DebugLevels /*level*/, const char* message) {
    std::fputs(message, stderr);
    uint64_t rip = 0;
    if (Cpu::DecodeDiagnostics::AddressFromMessage(message, rip)) {
        Cpu::DecodeDiagnostics::Log(rip);
    }
}

void FexAssertHandler(const char* message) {
	std::fprintf(stderr, "FEX assert: %s\n", message);
	std::abort();
}

constexpr int kProbeMarker = 0x4b595054;
uint64_t g_probe_module_base = 0;
void RequestGuestProbe(uint64_t tid) {
    siginfo_t info{};
    info.si_signo = SIGURG;
    info.si_code = SI_QUEUE;
    info.si_pid = getpid();
    info.si_uid = getuid();
    info.si_value.sival_int = kProbeMarker;
    const auto result = syscall(SYS_rt_tgsigqueueinfo, getpid(), tid, SIGURG, &info);
    if (result != 0) {
        std::printf("[DS_SAMPLE] tid=%llu signal_not_delivered=%d\n",
            static_cast<unsigned long long>(tid), errno);
    }
}
bool SampleGuestThread(FEXCore::Core::InternalThreadState* thread, int sig,
                       void* raw_info, void* context) {
    const auto* info = static_cast<siginfo_t*>(raw_info);
    if (sig != SIGURG || !info || info->si_code != SI_QUEUE ||
        info->si_pid != getpid() || info->si_value.sival_int != kProbeMarker) return false;
    auto* slot = Cpu::HleDiagnostics::registered_slot;
    if (!slot || !context) return true;
    Cpu::ThreadProbe::Snapshot sample;
    sample.module_base = g_probe_module_base;
    sample.host_pc = FEX::ArchHelpers::Context::GetPc(context);
    sample.host_lr = FEX::ArchHelpers::Context::GetArmReg(context, 30);
    GuestRegisters registers{};
    sample.exact = CaptureFaultingGuestRegisters(context, &registers);
    if (sample.exact) {
        sample.rip = registers.rip;
        std::copy(std::begin(registers.gpr), std::end(registers.gpr), sample.gpr.begin());
    } else if (thread && thread->CurrentFrame) {
        // Not a JIT PC: preserve FEX's saved state, labelled non-exact.
        const auto& state = thread->CurrentFrame->State;
        sample.rip = state.rip;
        std::copy(std::begin(state.gregs), std::end(state.gregs), sample.gpr.begin());
    }
    Cpu::ThreadProbe::Publish(static_cast<size_t>(slot - Cpu::HleDiagnostics::slots.data()), sample);
    return true;
}

class KytyCodeLoader final : public FEX::CodeLoader {
public:
	// Kyty owns guest stacks and entry points; the translator's loader hooks are not used.
	uint64_t StackSize() const override {
		return 8ull << 20;
	}
	uint64_t GetStackPointer() const override {
		return 0;
	}
	uint64_t DefaultRIP() const override {
		return 0;
	}
};

void EnableHardwareTsoIfAvailable(FEXCore::Context::Context* ctx) {
	const int result = prctl(PR_GET_MEM_MODEL, 0, 0, 0, 0);
	if (result == -1) {
		return; // Kernel has no memory-model control; FEX falls back to software TSO.
	}
	FEX_CONFIG_OPT(TSOEnabled, TSOENABLED);
	if (!TSOEnabled()) {
		return;
	}
	if (result == PR_SET_MEM_MODEL_DEFAULT && prctl(PR_SET_MEM_MODEL, PR_SET_MEM_MODEL_TSO, 0, 0, 0) == 0) {
		ctx->SetHardwareTSOSupport(true);
	}
}

void SetupTranslatorConfig() {
	// Same layer setup as FEXInterpreter: directories, meta layer, then the standard FEX config files
	// and FEX_* environment overrides. Program name only selects per-app config sections.
	FEX::Config::LoadConfig("kyty-guest", environ, FEX::ReadPortabilityInformation());
	FEXCore::Config::ReloadMetaLayer();
	FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");
    if (Cpu::GuestTscPolicy::NativeCounterRequested()) {
        // Raw guest RDTSC and the imported kernel clock must share CNTFRQ units.
        FEXCore::Config::Set(FEXCore::Config::CONFIG_SMALLTSCSCALE, "0");
        std::printf("[DS_TSC] FEX SmallTSCScale=0; direct RDTSC and kernel counters use native units\n");
    }
	// Page-tracking SMC checks write-protect every translated code page, so host code writing a new stub
	// into an already-executed page (AllocateGuestCode) would fault. Kyty patches guest code before it runs
	// and never writes it afterwards, so the checks are turned off.
	FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "none");
	FEXCore::Config::Set(FEXCore::Config::CONFIG_APP_FILENAME, "kyty-guest");
	FEXCore::Config::Set(FEXCore::Config::CONFIG_APP_CONFIG_NAME, "kyty-guest");
	FEXCore::Config::Set(FEXCore::Config::CONFIG_INTERPRETER_INSTALLED, "0");
}

bool BringUpTranslator() {
	LogMan::Msg::InstallHandler(FexMsgHandler);
	LogMan::Throw::InstallHandler(FexAssertHandler);

	SetupTranslatorConfig();

	// Owned for the life of the process; FEX keeps raw pointers to these objects.
	static auto thread_handlers = FEX::LinuxEmulation::Threads::SetupThreadHandlers();
	static KytyCodeLoader loader;

	const auto host = FEX::FetchHostFeatures();
	g_runtime.sve256 = host.SupportsSVE256;

	static auto ctx = FEXCore::Context::Context::CreateNewContext(host);
	EnableHardwareTsoIfAvailable(ctx.get());

	static auto signals = FEX::HLE::CreateSignalDelegator(ctx.get(), "kyty-guest", host.SupportsAVX, host.SupportsSVE256);
	#if defined(KYTY_ANDROID)
    // FEX owns signal disposition after startup. Keep our marked seccomp traps
    // on the host; unrelated SIGSYS still follows FEX's existing routing.
    signals->RegisterHostSignalHandlerFirst(SIGSYS,
        [](FEXCore::Core::InternalThreadState* thread, int sig, void* info, void* context) {
            const auto* si = static_cast<const siginfo_t*>(info);
            if (sig == SIGSYS && si && si->si_code == 1 &&
                si->si_errno == Common::SignalOrigin::Marker && thread && thread->CurrentFrame) {
                const auto& state = thread->CurrentFrame->State;
                Common::SignalOrigin::RecordGuest(state.rip, state.gregs, std::size(state.gregs));
            }
            return Common::SignalOrigin::Handle(sig, info, context);
        }, true);
#endif
    static auto thunks  = FEX::HLE::CreateThunkHandler();
	static auto syscalls = FEX::HLE::x64::CreateHandler(ctx.get(), signals.get(), thunks.get());

	syscalls->SetCodeLoader(&loader);
	ctx->SetSignalDelegator(signals.get());
	ctx->SetSyscallHandler(syscalls.get());
	ctx->SetThunkHandler(thunks.get());

	FEX::HLE::x64::RegisterSyscall(syscalls.get(), Fex::kHleSyscallNumber, "kyty_hle", Fex::HleSyscall);

	if (!ctx->InitCore()) {
		std::fprintf(stderr, "kyty guest cpu: FEXCore failed to initialise\n");
		return false;
	}


    if (Cpu::GuestTscPolicy::NativeCounterRequested()) {
        const auto clock = ctx->RunCPUIDFunction(0x15, 0);
        std::printf("[DS_TSC] CPUID.15 denominator=%u numerator=%u crystal_hz=%u\n",
            clock.eax, clock.ebx, clock.ecx);
    }

	// The VDSO carries FEX's callback return trampoline (GetThunkCallbackRET). FEXInterpreter maps it
	// before any guest code runs; without it every host->guest callback returns to address 0.
	auto* init_thread = syscalls->TM.CreateThread();
	syscalls->TM.TrackThread(init_thread);
	// Registers both signal and thunk TLS once, including one alternate signal stack.
	syscalls->RegisterTLSState(init_thread);
	static auto vdso = FEX::VDSO::LoadVDSOThunks(init_thread->Thread, true, syscalls.get());
	thunks->AppendThunkDefinitions(FEX::VDSO::GetVDSOThunkDefinitions(true));
	signals->SetVDSOSymbols();
	syscalls->UninstallTLSState(init_thread);
	syscalls->TM.DestroyThread(init_thread);

#if defined(KYTY_ANDROID)
    if (Common::SignalOrigin::fd >= 0) {
        syscall(SYS_kill, getpid(), 0);
        dprintf(Common::SignalOrigin::fd, "FEX_DELEGATOR_PROBE_COMPLETE\n");
    }
#endif
	g_runtime.ctx      = ctx.get();
	g_runtime.signals  = signals.get();
	g_runtime.syscalls = syscalls.get();
	g_runtime.thunks   = thunks.get();
    if (Cpu::HleDiagnostics::Enabled()) {
        Dl_info module{};
        if (dladdr(reinterpret_cast<void*>(&RequestGuestProbe), &module))
            g_probe_module_base = reinterpret_cast<uint64_t>(module.dli_fbase);
        signals->RegisterHostSignalHandlerFirst(SIGURG, SampleGuestThread, true);
        Cpu::ThreadProbe::request.store(RequestGuestProbe, std::memory_order_release);
        std::printf("[DS_SAMPLE] marked SIGURG sampler installed; stale guest execution and HLE waits; bounded frame-chain reporting\n");
    }
	return true;
}

// Frame the current call should run on: the trapped guest frame inside an HLE thunk, otherwise the
// attached thread's own frame.
FEXCore::Core::CpuStateFrame* CurrentFrame() {
	if (Fex::g_hle_frame != nullptr) {
		return Fex::g_hle_frame;
	}
	if (t_attached.state == nullptr) {
		Die("guest call on a host thread that is not attached");
	}
	return t_attached.state->Thread->CurrentFrame;
}

// How an entry call treats the guest frame-pointer chain.
enum class FrameChain {
	kContinue, // nested call from an HLE thunk: keep the trapped guest RBP so walks reach the caller
	kRoot,     // outermost call on a thread: RBP points at a zeroed root frame record
};

uint64_t RunGuest(FEXCore::Core::CpuStateFrame* frame, uint64_t stack_base, uint64_t entry,
                  std::span<const uint64_t> int_args, FrameChain chain) {
	if (int_args.size() > kMaxCallArgs) {
		Die("CallGuest supports at most 6 integer arguments");
	}

	SavedGuestRegs saved;
	saved.Save(frame->State);

	auto&    gregs = frame->State.gregs;
	uint64_t top   = stack_base & ~uint64_t {15};
	if (chain == FrameChain::kRoot) {
		// Same root record as the x86 host entry paths (RunEntry, RunOnGuestStack): {saved rbp = 0,
		// return address = 0}. Guest frame-pointer walkers stop at a zero return address or a zero
		// RBP; without it the entry's saved RBP is whatever the thread started with (0), and a walk
		// that only tests the return address reads [0 + 8] (Unity's backtrace in PPSA28855).
		top -= 16;
		auto* record = reinterpret_cast<uint64_t*>(top);
		record[0]    = 0;
		record[1]    = 0;
		gregs[FEXCore::X86State::REG_RBP] = top;
	}
	// HandleCallback pushes its return trampoline below RSP; start 8 mod 16 so the callee sees a normal
	// post-call alignment.
	gregs[FEXCore::X86State::REG_RSP] = top - 8;

	constexpr uint32_t kArgRegs[kMaxCallArgs] = {
	    FEXCore::X86State::REG_RDI, FEXCore::X86State::REG_RSI, FEXCore::X86State::REG_RDX,
	    FEXCore::X86State::REG_RCX, FEXCore::X86State::REG_R8,  FEXCore::X86State::REG_R9};
	for (size_t i = 0; i < int_args.size(); i++) {
		gregs[kArgRegs[i]] = int_args[i];
	}

	g_runtime.ctx->HandleCallback(frame->Thread, entry);

	const uint64_t result = gregs[FEXCore::X86State::REG_RAX];
	saved.Restore(frame->State);
	return result;
}

} // namespace

namespace Fex {

Runtime& GetRuntime() {
	return g_runtime;
}

} // namespace Fex

bool Init() {
	static const bool ok = BringUpTranslator();
	return ok;
}

// Guest code faults must reach FEX's SIGSEGV handler. A thread that blocks a synchronous fault signal is
// killed by the kernel instead, with no handler and no tombstone, so keep these deliverable.
static void UnblockSynchronousSignals() {
#if defined(__ANDROID__)
	sigset_t set {};
	sigemptyset(&set);
	sigaddset(&set, SIGSEGV);
	sigaddset(&set, SIGBUS);
	sigaddset(&set, SIGILL);
	sigaddset(&set, SIGFPE);
	sigaddset(&set, SIGTRAP);
	pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
#endif
}

bool AttachCurrentThread(uint64_t guest_stack_top) {
	UnblockSynchronousSignals();
	if (!Init()) {
		return false;
	}
	if (t_attached.state != nullptr) {
		t_attached.stack_top = guest_stack_top;
		return true;
	}

	auto& rt = Fex::GetRuntime();
	auto* state = rt.syscalls->TM.CreateThread();
	rt.syscalls->TM.TrackThread(state);
	// SyscallHandler already registers the signal delegator and thunk handler.
	// Registering all three separately allocated and installed two signal stacks
	// per guest thread, leaking the first and desynchronizing FEX thread state.
	rt.syscalls->RegisterTLSState(state);
#if defined(KYTY_ANDROID)
    static std::atomic<bool> checked {false};
    if (Common::SignalOrigin::fd >= 0 && !checked.exchange(true)) {
        syscall(SYS_kill, getpid(), 0);
        dprintf(Common::SignalOrigin::fd, "FEX_REGISTERED_THREAD_PROBE_COMPLETE\n");
    }
#endif

	state->ThreadInfo.PID = ::getpid();
	state->ThreadInfo.TID = FHU::Syscalls::gettid();
	FEXCore::Allocator::InitializeThread();

	// ExecuteThread normally installs this; HandleCallback on its own does not.
	state->Thread->CurrentFrame->Pointers.ThunkCallbackRet = rt.signals->GetThunkCallbackRET();

	t_attached = {state, guest_stack_top};
	return true;
}

void DetachCurrentThread() {
	if (t_attached.state == nullptr) {
		return;
	}
	auto& rt = Fex::GetRuntime();
	// Release the signal stack once, before destroying the FEX thread state.
	rt.syscalls->UninstallTLSState(t_attached.state);
	rt.syscalls->TM.DestroyThread(t_attached.state);
	t_attached = {};
}

bool IsCurrentThreadAttached() {
	return t_attached.state != nullptr;
}

void SetGuestFsBase(uint64_t base) {
	CurrentFrame()->State.fs_cached = base;
}

uint64_t CallGuest(uint64_t entry, std::span<const uint64_t> int_args) {
	if (Fex::g_hle_frame != nullptr) {
		auto* frame = Fex::g_hle_frame;
		return RunGuest(frame, frame->State.gregs[FEXCore::X86State::REG_RSP] - kRedZoneSkip, entry, int_args,
		                FrameChain::kContinue);
	}
	if (t_attached.state == nullptr) {
		Die("CallGuest on a host thread that is not attached");
	}
	return RunGuest(CurrentFrame(), t_attached.stack_top - kEntryStackSlack, entry, int_args, FrameChain::kRoot);
}

uint64_t CallGuestOnStack(uint64_t stack_top, uint64_t entry, std::span<const uint64_t> int_args) {
	const FrameChain chain = Fex::g_hle_frame != nullptr ? FrameChain::kContinue : FrameChain::kRoot;
	return RunGuest(CurrentFrame(), stack_top - kEntryStackSlack, entry, int_args, chain);
}

uint64_t AllocateGuestCode(std::span<const uint8_t> code) {
	if (!Init()) {
		Die("AllocateGuestCode before translator init");
	}
	std::lock_guard lock(g_code_mutex);
	const uint64_t size = (code.size() + 15) & ~uint64_t {15};
	if (g_code_cursor == 0 || g_code_cursor + size > g_code_end) {
		const uint64_t chunk = size > kGuestCodeChunkSize ? size : kGuestCodeChunkSize;
		void* mem = mmap(nullptr, chunk, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (mem == MAP_FAILED) {
			Die("failed to map guest code memory");
		}
		// FEX only executes addresses its VMA table knows about; host mmaps bypass the syscall layer.
		auto* state = t_attached.state;
		Fex::GetRuntime().syscalls->AddVirtualPage(state != nullptr ? state->Thread : nullptr,
		                                           reinterpret_cast<uint64_t>(mem), chunk,
		                                           PROT_READ | PROT_WRITE | PROT_EXEC);
		g_code_cursor = reinterpret_cast<uint64_t>(mem);
		g_code_end    = g_code_cursor + chunk;
	}
	const uint64_t address = g_code_cursor;
	std::memcpy(reinterpret_cast<void*>(address), code.data(), code.size());
	g_code_cursor += size;
	return address;
}

void RegisterGuestCodeRange(uint64_t base, uint64_t size) {
	if (!Init()) {
		Die("RegisterGuestCodeRange before translator init");
	}
	auto* state = t_attached.state;
	Fex::GetRuntime().syscalls->AddVirtualPage(state != nullptr ? state->Thread : nullptr, base, size,
	                                           PROT_READ | PROT_WRITE | PROT_EXEC);
}

bool CaptureFaultingGuestRegisters(void* host_signal_context, GuestRegisters* out) {
	const auto* attached = t_attached.state;
	if (host_signal_context == nullptr || out == nullptr || attached == nullptr ||
	    attached->Thread == nullptr || attached->Thread->CurrentFrame == nullptr) {
		return false;
	}
	auto*      thread  = attached->Thread;
	auto&      runtime = Fex::GetRuntime();
	const auto host_pc = FEX::ArchHelpers::Context::GetPc(host_signal_context);
	if (!runtime.ctx->IsAddressInCodeBuffer(thread, host_pc)) {
		return false;
	}
	const auto& state = thread->CurrentFrame->State;
	static_assert(sizeof(out->gpr) == sizeof(state.gregs));
	std::memcpy(out->gpr, state.gregs, sizeof(out->gpr));
	// Inside JIT code the statically allocated guest registers live in host registers.
	const auto& config = runtime.signals->GetConfig();
	for (uint32_t i = 0; i < config.SRAGPRCount && i < std::size(out->gpr); i++) {
		out->gpr[i] =
		    FEX::ArchHelpers::Context::GetArmReg(host_signal_context, config.SRAGPRMapping[i]);
	}
	out->rip     = runtime.ctx->RestoreRIPFromHostPC(thread, host_pc);
	out->fs_base = state.fs_cached;
	return true;
}

bool RouteGeneratedGuestSegv(void* context, uintptr_t address) {
    if (address || !context || !t_attached.state || !t_attached.state->Thread ||
        !g_runtime.signals) return false;
    auto* frame = t_attached.state->Thread->CurrentFrame;
    if (!frame) return false;
    const auto& cfg = g_runtime.signals->GetConfig();
    const auto& fault = frame->SynchronousFaultData;
    const auto pc = FEX::ArchHelpers::Context::GetPc(context);
    const auto entry = frame->Pointers.GuestSignal_SIGSEGV;
    const auto end = cfg.ThreadPauseHandlerAddressSpillSRA;
    if (!fault.FaultToTopAndGeneratedException || !cfg.DispatcherBegin ||
        entry < cfg.DispatcherBegin || end > cfg.DispatcherEnd ||
        entry >= end || end - entry < 8 || pc != end - 4) return false;
    const int saved_errno = errno;
    std::array<uint32_t, 2> op{};
    const auto read = Cpu::DecodeDiagnostics::ReadSelf(pc - 4, op.data(), sizeof(op));
    const bool match = read == sizeof(op) && Cpu::DecodeDiagnostics::GeneratedSegv(
        address, pc, entry, end, cfg.DispatcherBegin, cfg.DispatcherEnd,
        fault.FaultToTopAndGeneratedException, static_cast<unsigned>(fault.Signal),
        op[0], op[1], FEX::ArchHelpers::Context::GetArmReg(context, 1));
    if (match) {
        // Registers have already been spilled. Do not reconstruct them from
        // the host context or suppress the architectural exception.
        const auto& s = frame->State;
        std::array<unsigned char, 32> code{};
        const auto n = Cpu::DecodeDiagnostics::ReadSelf(Kernel::AddressFold::Fold(s.rip),
                                                       code.data(), code.size());
        char hex[65]{};
        constexpr char digits[] = "0123456789abcdef";
        for (size_t i = 0; i < n && i < code.size(); ++i) {
            hex[2*i] = digits[code[i] >> 4];
            hex[2*i+1] = digits[code[i] & 15];
        }
        char line[512]{};
        const int len = std::snprintf(line, sizeof(line),
            "[FEX_GUEST_EXCEPTION] tid=%ld rip=%016llx trap=%u signal=%u code=%d error=%u "
            "rax=%016llx rsp=%016llx rbp=%016llx rdi=%016llx rsi=%016llx readable=%zu bytes=%s\n",
            syscall(SYS_gettid), static_cast<unsigned long long>(s.rip), static_cast<unsigned>(fault.TrapNo),
            static_cast<unsigned>(fault.Signal), static_cast<int>(fault.si_code),
            static_cast<unsigned>(fault.err_code),
            static_cast<unsigned long long>(s.gregs[GuestRegisters::kRax]),
            static_cast<unsigned long long>(s.gregs[GuestRegisters::kRsp]),
            static_cast<unsigned long long>(s.gregs[GuestRegisters::kRbp]),
            static_cast<unsigned long long>(s.gregs[GuestRegisters::kRdi]),
            static_cast<unsigned long long>(s.gregs[GuestRegisters::kRsi]), n, hex);
        if (len > 0) (void)::write(STDERR_FILENO, line,
            std::min<size_t>(static_cast<size_t>(len), sizeof(line)-1));
    }
    errno = saved_errno;
    return match;
}

void RegisterHostFaultHandler(HostFaultHandler handler) {
	Cpu::DemonsGuestWriteHistory::Init();
	if (!Init()) {
		Die("RegisterHostFaultHandler before translator init");
	}
	static std::once_flag once;
	g_fault_handler.store(handler, std::memory_order_release);
	std::call_once(once, [] {
		Fex::GetRuntime().signals->RegisterHostSignalHandlerFirst(SIGSEGV, HostSigsegv, true);
	});
}

} // namespace Cpu::GuestCpu
