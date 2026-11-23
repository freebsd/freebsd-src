/*-
 * Copyright (C) 1995, 1996 Wolfgang Solfrank.
 * Copyright (C) 1995, 1996 TooLs GmbH.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by TooLs GmbH.
 * 4. The name of TooLs GmbH may not be used to endorse or promote products
 *    derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY TOOLS GMBH ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL TOOLS GMBH BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 * ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * $NetBSD: trap.c,v 1.58 2002/03/04 04:07:35 dbj Exp $
 */

#include <sys/param.h>
#include <sys/kdb.h>
#include <sys/proc.h>
#include <sys/ktr.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/ptrace.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <sys/sysent.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/uio.h>
#include <sys/signalvar.h>
#include <sys/vmmeter.h>

#include <security/audit/audit.h>

#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_extern.h>
#include <vm/vm_param.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
#include <vm/vm_page.h>

#include <machine/_inttypes.h>
#include <machine/altivec.h>
#include <machine/cpu.h>
#include <machine/db_machdep.h>
#include <machine/fpu.h>
#include <machine/frame.h>
#include <machine/pcb.h>
#include <machine/psl.h>
#include <machine/slb.h>
#include <machine/spr.h>
#include <machine/sr.h>
#include <machine/trap.h>

/* Below matches setjmp.S */
#define	FAULTBUF_LR	21
#define	FAULTBUF_R1	1
#define	FAULTBUF_R2	2
#define	FAULTBUF_CR	22
#define	FAULTBUF_R14	3

#define	MOREARGS(sp)	((caddr_t)((uintptr_t)(sp) + \
    sizeof(struct callframe) - 3*sizeof(register_t))) /* more args go here */

static void	trap_fatal(struct trapframe *frame);
static void	printtrap(u_int vector, struct trapframe *frame, int isfatal,
		    int user);
static bool	trap_pfault(struct trapframe *frame, bool user, int *signo,
		    int *ucode);
static int	fix_unaligned(struct thread *td, struct trapframe *frame);
static int	handle_onfault(struct trapframe *frame);
static void	syscall(struct trapframe *frame);

#if defined(__powerpc64__) && defined(AIM)
static void	normalize_inputs(void);
#endif

extern vm_offset_t __startkernel;

extern int	copy_fault(void);
extern int	fusufault(void);

#ifdef KDB
int db_trap_glue(struct trapframe *);		/* Called from trap_subr.S */
#endif

struct powerpc_exception {
	u_int	vector;
	char	*name;
};

#ifdef KDTRACE_HOOKS
#include <sys/dtrace_bsd.h>

int (*dtrace_invop_jump_addr)(struct trapframe *);
#endif

static struct powerpc_exception powerpc_exceptions[] = {
	{ EXC_CRIT,	"critical input" },
	{ EXC_RST,	"system reset" },
	{ EXC_MCHK,	"machine check" },
	{ EXC_DSI,	"data storage interrupt" },
	{ EXC_DSE,	"data segment exception" },
	{ EXC_ISI,	"instruction storage interrupt" },
	{ EXC_ISE,	"instruction segment exception" },
	{ EXC_EXI,	"external interrupt" },
	{ EXC_ALI,	"alignment" },
	{ EXC_PGM,	"program" },
	{ EXC_HEA,	"hypervisor emulation assistance" },
	{ EXC_FPU,	"floating-point unavailable" },
	{ EXC_APU,	"auxiliary proc unavailable" },
	{ EXC_DECR,	"decrementer" },
	{ EXC_FIT,	"fixed-interval timer" },
	{ EXC_WDOG,	"watchdog timer" },
	{ EXC_SC,	"system call" },
	{ EXC_TRC,	"trace" },
	{ EXC_FPA,	"floating-point assist" },
	{ EXC_DEBUG,	"debug" },
	{ EXC_PERF,	"performance monitoring" },
	{ EXC_VEC,	"altivec unavailable" },
	{ EXC_VSX,	"vsx unavailable" },
	{ EXC_FAC,	"facility unavailable" },
	{ EXC_HFAC,	"hypervisor facility unavailable" },
	{ EXC_ITMISS,	"instruction tlb miss" },
	{ EXC_DLMISS,	"data load tlb miss" },
	{ EXC_DSMISS,	"data store tlb miss" },
	{ EXC_BPT,	"instruction breakpoint" },
	{ EXC_SMI,	"system management" },
	{ EXC_VECAST_G4,	"altivec assist" },
	{ EXC_THRM,	"thermal management" },
	{ EXC_RUNMODETRC,	"run mode/trace" },
	{ EXC_SOFT_PATCH, "soft patch exception" },
	{ EXC_HVI,	"hypervisor virtualization" },
	{ EXC_LAST,	NULL }
};

static int uprintf_signal;
SYSCTL_INT(_machdep, OID_AUTO, uprintf_signal, CTLFLAG_RWTUN,
    &uprintf_signal, 0,
    "Print debugging information on trap signal to ctty");

#define ESR_BITMASK							\
    "\20"								\
    "\040b0\037b1\036b2\035b3\034PIL\033PRR\032PTR\031FP"		\
    "\030ST\027b9\026DLK\025ILK\024b12\023b13\022BO\021PIE"		\
    "\020b16\017b17\016b18\015b19\014b20\013b21\012b22\011b23"		\
    "\010SPE\007EPID\006b26\005b27\004b28\003b29\002b30\001b31"
#define	MCSR_BITMASK							\
    "\20"								\
    "\040MCP\037ICERR\036DCERR\035TLBPERR\034L2MMU_MHIT\033b5\032b6\031b7"	\
    "\030b8\027b9\026b10\025NMI\024MAV\023MEA\022b14\021IF"		\
    "\020LD\017ST\016LDG\015b19\014b20\013b21\012b22\011b23"		\
    "\010b24\007b25\006b26\005b27\004b28\003b29\002TLBSYNC\001BSL2_ERR"
#define	MSSSR_BITMASK							\
    "\20"								\
    "\040b0\037b1\036b2\035b3\034b4\033b5\032b6\031b7"			\
    "\030b8\027b9\026b10\025b11\024b12\023L2TAG\022L2DAT\021L3TAG"	\
    "\020L3DAT\017APE\016DPE\015TEA\014b20\013b21\012b22\011b23"	\
    "\010b24\007b25\006b26\005b27\004b28\003b29\002b30\001b31"

static const char *
trapname(u_int vector)
{
	struct	powerpc_exception *pe;

	for (pe = powerpc_exceptions; pe->vector != EXC_LAST; pe++) {
		if (pe->vector == vector)
			return (pe->name);
	}

	return ("unknown");
}

static inline bool
frame_is_trap_inst(struct trapframe *frame)
{
#ifdef AIM
	return (frame->exc == EXC_PGM && frame->srr1 & EXC_PGM_TRAP);
#else
	return ((frame->cpu.booke.esr & ESR_PTR) != 0);
#endif
}

void
trap(struct trapframe *frame)
{
	struct thread	*td;
	struct proc	*p;
#ifdef KDTRACE_HOOKS
	uint32_t inst;
#endif
	int		sig, type, user;
	u_int		ucode;
	ksiginfo_t	ksi;
	register_t 	addr, fscr;

	VM_CNT_INC(v_trap);

#ifdef KDB
	if (kdb_active) {
		kdb_reenter();
		return;
	}
#endif

	td = curthread;
	p = td->td_proc;

	type = ucode = frame->exc;
	sig = 0;
	user = frame->srr1 & PSL_PR;
	addr = 0;

	CTR3(KTR_TRAP, "trap: %s type=%s (%s)", td->td_name,
	    trapname(type), user ? "user" : "kernel");

#ifdef KDTRACE_HOOKS
	/*
	 * A trap can occur while DTrace executes a probe. Before
	 * executing the probe, DTrace blocks re-scheduling and sets
	 * a flag in its per-cpu flags to indicate that it doesn't
	 * want to fault. On returning from the probe, the no-fault
	 * flag is cleared and finally re-scheduling is enabled.
	 *
	 * If the DTrace kernel module has registered a trap handler,
	 * call it and if it returns non-zero, assume that it has
	 * handled the trap and modified the trap frame so that this
	 * function can return normally.
	 */
	if (dtrace_trap_func != NULL && (*dtrace_trap_func)(frame, type) != 0)
		return;
#endif

	if (user) {
		td->td_pticks = 0;
		td->td_frame = frame;
		addr = frame->srr0;
		if (td->td_cowgen != atomic_load_int(&p->p_cowgen))
			thread_cow_update(td);

		/* User Mode Traps */
		switch (type) {
		case EXC_RUNMODETRC:
		case EXC_TRC:
			frame->srr1 &= ~PSL_SE;
			sig = SIGTRAP;
			ucode = TRAP_TRACE;
			break;

#if defined(__powerpc64__) && defined(AIM)
		case EXC_DSE:
			addr = frame->dar;
			/* FALLTHROUGH */
		case EXC_ISE:
			/* DSE/ISE are automatically fatal with radix pmap. */
			if (radix_mmu ||
			    handle_user_slb_spill(&p->p_vmspace->vm_pmap,
			    addr) != 0){
				sig = SIGSEGV;
				ucode = SEGV_MAPERR;
			}
			break;
#endif
		case EXC_DSI:
			addr = frame->dar;
			/* FALLTHROUGH */
		case EXC_ISI:
			if (trap_pfault(frame, true, &sig, &ucode))
				sig = 0;
			break;

		case EXC_SC:
			syscall(frame);
			break;

		case EXC_FPU:
			KASSERT((td->td_pcb->pcb_flags & PCB_FPU) != PCB_FPU,
			    ("FPU already enabled for thread"));
			critical_enter();
			enable_fpu(td);
			critical_exit();
			break;

		case EXC_VEC:
			KASSERT((td->td_pcb->pcb_flags & PCB_VEC) != PCB_VEC,
			    ("Altivec already enabled for thread"));
			critical_enter();
			enable_vec(td);
			critical_exit();
			break;

		case EXC_VSX:
			KASSERT((td->td_pcb->pcb_flags & PCB_VSX) != PCB_VSX,
			    ("VSX already enabled for thread"));
			critical_enter();
			if (!(td->td_pcb->pcb_flags & PCB_VEC))
				enable_vec(td);
			if (td->td_pcb->pcb_flags & PCB_FPU)
				save_fpu(td);
			td->td_pcb->pcb_flags |= PCB_VSX;
			enable_fpu(td);
			critical_exit();
			break;

		case EXC_FAC:
			fscr = mfspr(SPR_FSCR);
			switch (fscr & FSCR_IC_MASK) {
			case FSCR_IC_HTM:
				CTR0(KTR_TRAP,
				    "Hardware Transactional Memory subsystem disabled");
				sig = SIGILL;
				ucode =	ILL_ILLOPC;
				break;
			case FSCR_IC_DSCR:
				td->td_pcb->pcb_flags |= PCB_CFSCR | PCB_CDSCR;
				fscr |= FSCR_DSCR;
				mtspr(SPR_DSCR, 0);
				break;
			case FSCR_IC_EBB:
				td->td_pcb->pcb_flags |= PCB_CFSCR;
				fscr |= FSCR_EBB;
				mtspr(SPR_EBBHR, 0);
				mtspr(SPR_EBBRR, 0);
				mtspr(SPR_BESCR, 0);
				break;
			case FSCR_IC_TAR:
				td->td_pcb->pcb_flags |= PCB_CFSCR;
				fscr |= FSCR_TAR;
				mtspr(SPR_TAR, 0);
				break;
			case FSCR_IC_LM:
				td->td_pcb->pcb_flags |= PCB_CFSCR;
				fscr |= FSCR_LM;
				mtspr(SPR_LMRR, 0);
				mtspr(SPR_LMSER, 0);
				break;
			default:
				sig = SIGILL;
				ucode =	ILL_ILLOPC;
			}
			mtspr(SPR_FSCR, fscr & ~FSCR_IC_MASK);
			break;
		case EXC_HEA:
		case EXC_HFAC:
			sig = SIGILL;
			ucode =	ILL_ILLOPC;
			break;

		case EXC_VECAST_E:
		case EXC_VECAST_G4:
		case EXC_VECAST_G5:
			/*
			 * We get a VPU assist exception for IEEE mode
			 * vector operations on denormalized floats.
			 * Emulating this is a giant pain, so for now,
			 * just switch off IEEE mode and treat them as
			 * zero.
			 */

			save_vec(td);
			td->td_pcb->pcb_vec.vscr |= ALTIVEC_VSCR_NJ;
			enable_vec(td);
			break;

		case EXC_ALI:
			if (fix_unaligned(td, frame) != 0) {
				sig = SIGBUS;
				ucode = BUS_ADRALN;
				addr = frame->dar;
			}
			else
				frame->srr0 += 4;
			break;

		case EXC_DEBUG:	/* Single stepping */
			mtspr(SPR_DBSR, mfspr(SPR_DBSR));
			frame->srr1 &= ~PSL_DE;
			frame->cpu.booke.dbcr0 &= ~(DBCR0_IDM | DBCR0_IC);
			sig = SIGTRAP;
			ucode = TRAP_TRACE;
			break;

		case EXC_PGM:
			/* Identify the trap reason */
			if (frame_is_trap_inst(frame)) {
#ifdef KDTRACE_HOOKS
				inst = fuword32((const void *)frame->srr0);
				if (inst == 0x0FFFDDDD &&
				    dtrace_pid_probe_ptr != NULL) {
					(*dtrace_pid_probe_ptr)(frame);
					break;
				}
#endif
 				sig = SIGTRAP;
				ucode = TRAP_BRKPT;
				break;
			}

			if ((frame->srr1 & EXC_PGM_FPENABLED) &&
			     (td->td_pcb->pcb_flags & PCB_FPU))
				sig = SIGFPE;
			else
				sig = ppc_instr_emulate(frame, td);

			if (sig == SIGILL) {
				if (frame->srr1 & EXC_PGM_PRIV)
					ucode = ILL_PRVOPC;
				else if (frame->srr1 & EXC_PGM_ILLEGAL)
					ucode = ILL_ILLOPC;
			} else if (sig == SIGFPE) {
				ucode = get_fpu_exception(td);
			}

			break;

		case EXC_MCHK:
			sig = cpu_machine_check(td, frame, &ucode);
			printtrap(frame->exc, frame, 0, (frame->srr1 & PSL_PR));
			break;

#if defined(__powerpc64__) && defined(AIM)
		case EXC_SOFT_PATCH:
			/*
			 * Point to the instruction that generated the exception to execute it again,
			 * and normalize the register values.
			 */
			frame->srr0 -= 4;
			normalize_inputs();
			break;
#endif

		default:
			trap_fatal(frame);
		}
	} else {
		/* Kernel Mode Traps */

		KASSERT(cold || td->td_ucred != NULL,
		    ("kernel trap doesn't have ucred"));
		switch (type) {
		case EXC_PGM:
#ifdef KDTRACE_HOOKS
			/*
			 * Let DTrace look the address up in its probe table
			 * rather than test the instruction in memory: a probe
			 * being disabled on another CPU has already put the
			 * original instruction back there.
			 */
			if (frame_is_trap_inst(frame) &&
			    dtrace_invop_jump_addr != NULL &&
			    dtrace_invop_jump_addr(frame) == 0)
				return;
#endif
#ifdef KDB
			if (db_trap_glue(frame))
				return;
#endif
			break;
#if defined(__powerpc64__) && defined(AIM)
		case EXC_DSE:
			/* DSE on radix mmu is automatically fatal. */
			if (radix_mmu)
				break;
			if (td->td_pcb->pcb_cpu.aim.usr_vsid != 0 &&
			    (frame->dar & SEGMENT_MASK) == USER_ADDR) {
				__asm __volatile ("slbmte %0, %1" ::
					"r"(td->td_pcb->pcb_cpu.aim.usr_vsid),
					"r"(USER_SLB_SLBE));
				return;
			}
			break;
#endif
		case EXC_DSI:
			if (trap_pfault(frame, false, NULL, NULL))
 				return;
			break;
		case EXC_ALI:
		case EXC_MCHK:
			if (handle_onfault(frame))
 				return;
			break;
		default:
			break;
		}
		trap_fatal(frame);
	}

	if (sig != 0) {
		ksiginfo_init_trap(&ksi);
		ksi.ksi_signo = sig;
		ksi.ksi_code = (int) ucode; /* XXX, not POSIX */
		ksi.ksi_addr = (void *)addr;
		ksi.ksi_trapno = type;
		if (uprintf_signal) {
			uprintf("pid %d comm %s: signal %d code %d type 0x%x "
				"addr 0x%lx r1 0x%lx srr0 0x%lx srr1 0x%lx\n",
			        p->p_pid, p->p_comm, sig, ucode, type,
				(u_long)addr, (u_long)frame->fixreg[1],
				(u_long)frame->srr0, (u_long)frame->srr1);
		}

		trapsignal(td, &ksi);
	}

	userret(td, frame);
}

static void
trap_fatal(struct trapframe *frame)
{
#ifdef KDB
	bool handled;
#endif

	printtrap(frame->exc, frame, 1, (frame->srr1 & PSL_PR));
#ifdef KDB
	if (debugger_on_trap) {
		kdb_why = KDB_WHY_TRAP;
		handled = kdb_trap(frame->exc, 0, frame);
		kdb_why = KDB_WHY_UNSET;
		if (handled)
			return;
	}
#endif
	panic("%s trap", trapname(frame->exc));
}

static void
cpu_printtrap(u_int vector, struct trapframe *frame, int isfatal, int user)
{
#ifdef AIM
	uint16_t ver;

	switch (vector) {
	case EXC_MCHK:
		ver = mfpvr() >> 16;
		if (MPC745X_P(ver))
			printf("    msssr0         = 0x%b\n",
			    (int)mfspr(SPR_MSSSR0), MSSSR_BITMASK);
	case EXC_DSE:
	case EXC_DSI:
	case EXC_DTMISS:
		printf("   dsisr           = 0x%lx\n",
		    (u_long)frame->cpu.aim.dsisr);
		break;
	}
#elif defined(BOOKE)
	vm_paddr_t pa;

	switch (vector) {
	case EXC_MCHK:
		pa = mfspr(SPR_MCARU);
		pa = (pa << 32) | (u_register_t)mfspr(SPR_MCAR);
		printf("   mcsr            = 0x%b\n",
		    (int)mfspr(SPR_MCSR), MCSR_BITMASK);
		printf("   mcar            = 0x%jx\n", (uintmax_t)pa);
	}
	printf("   esr             = 0x%b\n",
	    (int)frame->cpu.booke.esr, ESR_BITMASK);
#endif
}

static void
printtrap(u_int vector, struct trapframe *frame, int isfatal, int user)
{

	printf("\n");
	printf("%s %s trap:\n", isfatal ? "fatal" : "handled",
	    user ? "user" : "kernel");
	printf("\n");
	printf("   exception       = 0x%x (%s)\n", vector, trapname(vector));
	switch (vector) {
	case EXC_DSE:
	case EXC_DSI:
	case EXC_DTMISS:
	case EXC_ALI:
	case EXC_MCHK:
		printf("   virtual address = 0x%" PRIxPTR "\n", frame->dar);
		break;
	case EXC_ISE:
	case EXC_ISI:
	case EXC_ITMISS:
		printf("   virtual address = 0x%" PRIxPTR "\n", frame->srr0);
		break;
	}
	cpu_printtrap(vector, frame, isfatal, user);
	printf("   srr0            = 0x%" PRIxPTR " (0x%" PRIxPTR ")\n",
	    frame->srr0, frame->srr0 - (register_t)(__startkernel - KERNBASE));
	printf("   srr1            = 0x%lx\n", (u_long)frame->srr1);
	printf("   current msr     = 0x%" PRIxPTR "\n", mfmsr());
	printf("   lr              = 0x%" PRIxPTR " (0x%" PRIxPTR ")\n",
	    frame->lr, frame->lr - (register_t)(__startkernel - KERNBASE));
	printf("   frame           = %p\n", frame);
	printf("   curthread       = %p\n", curthread);
	if (curthread != NULL)
		printf("          pid = %d, comm = %s\n",
		    curthread->td_proc->p_pid, curthread->td_name);
	printf("\n");
}

/*
 * Handles a fatal fault when we have onfault state to recover.  Returns
 * non-zero if there was onfault recovery state available.
 */
static int
handle_onfault(struct trapframe *frame)
{
	struct		thread *td;
	jmp_buf		*fb;

	td = curthread;
#if defined(__powerpc64__) || defined(BOOKE)
	uintptr_t dispatch = (uintptr_t)td->td_pcb->pcb_onfault;

	if (dispatch == 0)
		return (0);
	/* Short-circuit radix and Book-E paths. */
	switch (dispatch) {
		case COPYFAULT:
			frame->srr0 = (uintptr_t)copy_fault;
			return (1);
		case FUSUFAULT:
			frame->srr0 = (uintptr_t)fusufault;
			return (1);
		default:
			break;
	}
#endif
	fb = td->td_pcb->pcb_onfault;
	if (fb != NULL) {
		frame->srr0 = (*fb)->_jb[FAULTBUF_LR];
		frame->fixreg[1] = (*fb)->_jb[FAULTBUF_R1];
		frame->fixreg[2] = (*fb)->_jb[FAULTBUF_R2];
		frame->fixreg[3] = 1;
		frame->cr = (*fb)->_jb[FAULTBUF_CR];
		bcopy(&(*fb)->_jb[FAULTBUF_R14], &frame->fixreg[14],
		    18 * sizeof(register_t));
		td->td_pcb->pcb_onfault = NULL; /* Returns twice, not thrice */
		return (1);
	}
	return (0);
}

int
cpu_fetch_syscall_args(struct thread *td)
{
	struct proc *p;
	struct trapframe *frame;
	struct syscall_args *sa;
	caddr_t	params;
	size_t argsz;
	int error, n, narg, i;

	p = td->td_proc;
	frame = td->td_frame;
	sa = &td->td_sa;

	sa->code = frame->fixreg[0];
	sa->original_code = sa->code;
	params = (caddr_t)(frame->fixreg + FIRSTARG);
	n = NARGREG;

	if (sa->code == SYS_syscall) {
		/*
		 * code is first argument,
		 * followed by actual args.
		 */
		sa->code = *(register_t *) params;
		params += sizeof(register_t);
		n -= 1;
	} else if (sa->code == SYS___syscall) {
		/*
		 * Like syscall, but code is a quad,
		 * so as to maintain quad alignment
		 * for the rest of the args.
		 */
		if (SV_PROC_FLAG(p, SV_ILP32)) {
			params += sizeof(register_t);
			sa->code = *(register_t *) params;
			params += sizeof(register_t);
			n -= 2;
		} else {
			sa->code = *(register_t *) params;
			params += sizeof(register_t);
			n -= 1;
		}
	}

	if (sa->code >= p->p_sysent->sv_size)
		sa->callp = &nosys_sysent;
	else
		sa->callp = &p->p_sysent->sv_table[sa->code];

	narg = sa->callp->sy_narg;

	if (SV_PROC_FLAG(p, SV_ILP32)) {
		argsz = sizeof(uint32_t);

		for (i = 0; i < n; i++)
			sa->args[i] = ((u_register_t *)(params))[i] &
			    0xffffffff;
	} else {
		argsz = sizeof(uint64_t);

		for (i = 0; i < n; i++)
			sa->args[i] = ((u_register_t *)(params))[i];
	}

	if (narg > n) {
		caddr_t morestack;

		/*
		 * A 32-bit process passes the arguments that don't fit in
		 * registers at sp + 8 (SVR4 ABI).
		 */
		if (SV_PROC_FLAG(p, SV_ILP32))
			morestack = (caddr_t)(uintptr_t)(frame->fixreg[1] + 8);
		else
			morestack = MOREARGS(frame->fixreg[1]);
		error = copyin(morestack, sa->args + n, (narg - n) * argsz);
	} else
		error = 0;

#ifdef __powerpc64__
	if (SV_PROC_FLAG(p, SV_ILP32) && narg > n) {
		/* Expand the size of arguments copied from the stack */

		for (i = narg - 1; i >= n; i--)
			sa->args[i] = ((uint32_t *)(&sa->args[n]))[i-n];
	}
#endif

	if (error == 0) {
		td->td_retval[0] = 0;
		td->td_retval[1] = frame->fixreg[FIRSTARG + 1];
	}
	return (error);
}

#include "../../kern/subr_syscall.c"

void
syscall(struct trapframe *frame)
{
	struct thread *td;

	td = curthread;
	td->td_frame = frame;

#if defined(__powerpc64__) && defined(AIM)
	/*
	 * Speculatively restore last user SLB segment, which we know is
	 * invalid already, since we are likely to do copyin()/copyout().
	 */
	if (td->td_pcb->pcb_cpu.aim.usr_vsid != 0)
		__asm __volatile ("slbmte %0, %1; isync" ::
		    "r"(td->td_pcb->pcb_cpu.aim.usr_vsid), "r"(USER_SLB_SLBE));
#endif

	syscallenter(td);
	syscallret(td);
}

static bool
trap_pfault(struct trapframe *frame, bool user, int *signo, int *ucode)
{
	vm_offset_t	eva;
	struct		thread *td;
	struct		proc *p;
	vm_map_t	map;
	vm_prot_t	ftype;
	int		rv, is_user;

	td = curthread;
	p = td->td_proc;
	if (frame->exc == EXC_ISI) {
		eva = frame->srr0;
		ftype = VM_PROT_EXECUTE;
		if (frame->srr1 & SRR1_ISI_PFAULT)
			ftype |= VM_PROT_READ;
	} else {
		eva = frame->dar;
#ifdef BOOKE
		if (frame->cpu.booke.esr & ESR_ST)
#else
		if (frame->cpu.aim.dsisr & DSISR_STORE)
#endif
			ftype = VM_PROT_WRITE;
		else
			ftype = VM_PROT_READ;
	}
#if defined(__powerpc64__) && defined(AIM)
	if (radix_mmu && eva < VM_MAXUSER_ADDRESS &&
	    pmap_nofault(&p->p_vmspace->vm_pmap, eva, ftype) == 0)
		return (true);
#endif

	if (__predict_true((td->td_pflags & TDP_NOFAULTING) == 0)) {
		/*
		 * If we get a page fault while in a critical section, then
		 * it is most likely a fatal kernel page fault.  The kernel
		 * is already going to panic trying to get a sleep lock to
		 * do the VM lookup, so just consider it a fatal trap so the
		 * kernel can print out a useful trap message and even get
		 * to the debugger.
		 *
		 * If we get a page fault while holding a non-sleepable
		 * lock, then it is most likely a fatal kernel page fault.
		 * If WITNESS is enabled, then it's going to whine about
		 * bogus LORs with various VM locks, so just skip to the
		 * fatal trap handling directly.
		 */
		if (td->td_critnest != 0 ||
			WITNESS_CHECK(WARN_SLEEPOK | WARN_GIANTOK, NULL,
				"Kernel page fault") != 0) {
			trap_fatal(frame);
			return (false);
		}
	}
	if (user) {
		KASSERT(p->p_vmspace != NULL, ("trap_pfault: vmspace  NULL"));
		map = &p->p_vmspace->vm_map;
	} else {
		rv = pmap_decode_kernel_ptr(eva, &is_user, &eva);
		if (rv != 0)
			return (false);

		if (is_user)
			map = &p->p_vmspace->vm_map;
		else
			map = kernel_map;
	}

	/* Fault in the page. */
	rv = vm_fault_trap(map, eva, ftype, VM_FAULT_NORMAL, signo, ucode);
	/*
	 * XXXDTRACE: add dtrace_doubletrap_func here?
	 */

	if (rv == KERN_SUCCESS)
		return (true);

	if (!user && handle_onfault(frame))
		return (true);

	return (false);
}

/*
 * Primary opcodes.  Opcodes 57 and 61 are shared by several instruction
 * forms, picked apart by their low order bits below.
 */
#define	OP_XFORM_31		(31)
#define	OP_DFORM_LWZ		(32)
#define	OP_DFORM_LWZU		(33)
#define	OP_DFORM_STW		(36)
#define	OP_DFORM_STWU		(37)
#define	OP_DFORM_LHZ		(40)
#define	OP_DFORM_LHZU		(41)
#define	OP_DFORM_LHA		(42)
#define	OP_DFORM_LHAU		(43)
#define	OP_DFORM_STH		(44)
#define	OP_DFORM_STHU		(45)
#define	OP_DFORM_LFD		(50)
#define	OP_DFORM_LFDU		(51)
#define	OP_DFORM_STFD		(54)
#define	OP_DFORM_STFDU		(55)
#define	OP_DSFORM_LXSD		(57)
#define	OP_DFORM_LD		(58)
#define	OP_DQFORM_STXV		(61)
#define	OP_DFORM_STD		(62)

/* Extended opcodes of the X-form loads and stores. */
#define	OP_XFORM_XO_LDX		(21)
#define	OP_XFORM_XO_LWZX	(23)
#define	OP_XFORM_XO_LDUX	(53)
#define	OP_XFORM_XO_LWZUX	(55)
#define	OP_XFORM_XO_STDX	(149)
#define	OP_XFORM_XO_STWX	(151)
#define	OP_XFORM_XO_STDUX	(181)
#define	OP_XFORM_XO_STWUX	(183)
#define	OP_XFORM_XO_LHZX	(279)
#define	OP_XFORM_XO_LHZUX	(311)
#define	OP_XFORM_XO_LWAX	(341)
#define	OP_XFORM_XO_LHAX	(343)
#define	OP_XFORM_XO_LWAUX	(373)
#define	OP_XFORM_XO_LHAUX	(375)
#define	OP_XFORM_XO_STHX	(407)
#define	OP_XFORM_XO_STHUX	(439)
#define	OP_XFORM_XO_LXVX	(268)
#define	OP_XFORM_XO_STXVX	(396)
#define	OP_XFORM_XO_LXSDX	(588)
#define	OP_XFORM_XO_LFDX	(599)
#define	OP_XFORM_XO_LFDUX	(631)
#define	OP_XFORM_XO_STXSDX	(716)
#define	OP_XFORM_XO_STFDX	(727)
#define	OP_XFORM_XO_STFDUX	(759)
#define	OP_XFORM_XO_LXVW4X	(780)
#define	OP_XFORM_XO_LXVH8X	(812)
#define	OP_XFORM_XO_LXVD2X	(844)
#define	OP_XFORM_XO_LXVB16X	(876)
#define	OP_XFORM_XO_STXVW4X	(908)
#define	OP_XFORM_XO_STXVH8X	(940)
#define	OP_XFORM_XO_STXVD2X	(972)
#define	OP_XFORM_XO_STXVB16X	(1004)

/* Extended opcodes of the DS-form loads and stores. */
#define	OP_DSFORM_XO_LD		(0)
#define	OP_DSFORM_XO_LDU	(1)
#define	OP_DSFORM_XO_LWA	(2)
#define	OP_DSFORM_XO_LXSD	(2)

/* Extended opcodes of the DQ-form loads and stores. */
#define	OP_DQFORM_XO_LXV	(1)
#define	OP_DQFORM_XO_STXV	(5)

/* Instruction decode */
static uint8_t
instr_opcode(uint32_t instr)
{
	return (instr >> 26);
}

static uint32_t
instr_xo(uint32_t instr)
{
	return ((instr >> 1) & 0x3ff);
}

static uint32_t
instr_ds_xo(uint32_t instr)
{
	return (instr & 0x3);
}

static uint32_t
instr_dq_xo(uint32_t instr)
{
	return (instr & 0x7);
}

static uint32_t
instr_ra(uint32_t instr)
{
	return ((instr >> 16) & 0x1f);
}

/*
 * VSX register numbers are six bits wide.  The X-form accesses hold the high
 * bit in bit 31, and the DQ-form lxv and stxv hold it in bit 28.
 */
static uint32_t
instr_xform_vsr(uint32_t instr)
{
	return (EXC_ALI_INST_RST(instr) | ((instr & 0x1) << 5));
}

static uint32_t
instr_dqform_vsr(uint32_t instr)
{
	return (EXC_ALI_INST_RST(instr) | (((instr >> 3) & 0x1) << 5));
}

#define	VSR_BYTES	16

/* A storage operand's memory image, aligned well enough to access in pieces. */
union operand {
	uint8_t		b[VSR_BYTES];
	uint16_t	h[VSR_BYTES / sizeof(uint16_t)];
	uint32_t	w[VSR_BYTES / sizeof(uint32_t)];
	uint64_t	dw[VSR_BYTES / sizeof(uint64_t)];
};

/*
 * A decoded access.  'size' bytes move between memory and either a GPR or a
 * VSX register, and 'esize' is the element size whose bytes a little-endian
 * access reverses.
 */
struct align_access {
	size_t		size;
	size_t		esize;
	u_int		reg;		/* GPR, or VSX register number */
	u_int		ra;		/* base register, for the update forms */
	bool		store;
	bool		update;
	bool		sext;		/* a load sign-extends into the GPR */
	bool		vsr;		/* reg names a VSX register, not a GPR */
};

/*
 * Move a storage operand's memory image to or from the address the access
 * faulted on, in the widest naturally aligned pieces the address, the length
 * and the kernel's user access primitives allow.
 *
 * A sub-word aligned operand leaves nothing to split, so move it a byte at a
 * time.  That has to be done with subyte() and fubyte(): copyin() and
 * copyout() pick their access width from the length alone, so they would
 * reissue the very access that faulted and take a second, fatal, alignment
 * exception in the kernel.
 */
static int
fix_unaligned_io(char *ea, union operand *op, size_t len, bool store)
{
	size_t		i;
	int		val;

	/* suword64() and fueword64() do not exist on 32-bit kernels. */
#ifdef __powerpc64__
	if ((((uintptr_t)ea | len) & (sizeof(op->dw[0]) - 1)) == 0) {
		for (i = 0; i < len / sizeof(op->dw[0]); i++) {
			if (store) {
				if (suword64(ea + i * sizeof(op->dw[0]),
				    op->dw[i]) != 0)
					return (-1);
			} else if (fueword64(ea + i * sizeof(op->dw[0]),
			    &op->dw[i]) != 0)
				return (-1);
		}
		return (0);
	}
#endif

	if ((((uintptr_t)ea | len) & (sizeof(op->w[0]) - 1)) == 0) {
		for (i = 0; i < len / sizeof(op->w[0]); i++) {
			if (store) {
				if (suword32(ea + i * sizeof(op->w[0]),
				    op->w[i]) != 0)
					return (-1);
			} else if (fueword32(ea + i * sizeof(op->w[0]),
			    (int32_t *)&op->w[i]) != 0)
				return (-1);
		}
		return (0);
	}

	if ((((uintptr_t)ea | len) & (sizeof(op->h[0]) - 1)) == 0) {
		for (i = 0; i < len / sizeof(op->h[0]); i++) {
			if (store) {
				if (suword16(ea + i * sizeof(op->h[0]),
				    op->h[i]) != 0)
					return (-1);
			} else {
				val = fuword16(ea + i * sizeof(op->h[0]));
				if (val < 0)
					return (-1);
				op->h[i] = val;
			}
		}
		return (0);
	}

	for (i = 0; i < len; i++) {
		if (store) {
			if (subyte(ea + i, op->b[i]) != 0)
				return (-1);
		} else {
			val = fubyte(ea + i);
			if (val < 0)
				return (-1);
			op->b[i] = val;
		}
	}

	return (0);
}

/*
 * Reverse each esize-byte element of an operand image, converting between the
 * big-endian byte image of a register and the memory image of an access with
 * that element size.  The two are the same in big-endian mode.
 */
static void
reverse_elements(uint8_t *img, size_t len, size_t esize)
{
#if _BYTE_ORDER == _LITTLE_ENDIAN
	uint8_t		b;
	size_t		i, j;

	for (i = 0; i < len; i += esize)
		for (j = 0; j < esize / 2; j++) {
			b = img[i + j];
			img[i + j] = img[i + esize - 1 - j];
			img[i + esize - 1 - j] = b;
		}
#endif
}

/* Decode the X-form integer accesses. */
static bool
instr_decode_xform_gpr(uint32_t inst, struct align_access *acc)
{
	switch (instr_xo(inst)) {
#ifdef __powerpc64__
	case OP_XFORM_XO_LDUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LDX:
		return (true);
	case OP_XFORM_XO_STDUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_STDX:
		acc->store = true;
		return (true);
	case OP_XFORM_XO_LWAUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LWAX:
		acc->sext = true;
		acc->size = acc->esize = sizeof(uint32_t);
		return (true);
#endif
	case OP_XFORM_XO_LWZUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LWZX:
		acc->size = acc->esize = sizeof(uint32_t);
		return (true);
	case OP_XFORM_XO_STWUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_STWX:
		acc->store = true;
		acc->size = acc->esize = sizeof(uint32_t);
		return (true);
	case OP_XFORM_XO_LHAUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LHAX:
		acc->sext = true;
		acc->size = acc->esize = sizeof(uint16_t);
		return (true);
	case OP_XFORM_XO_LHZUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LHZX:
		acc->size = acc->esize = sizeof(uint16_t);
		return (true);
	case OP_XFORM_XO_STHUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_STHX:
		acc->store = true;
		acc->size = acc->esize = sizeof(uint16_t);
		return (true);
	}

	return (false);
}

/* Decode the X-form floating point and VSX accesses. */
static bool
instr_decode_xform_vsr(uint32_t inst, struct align_access *acc)
{
	acc->vsr = true;

	switch (instr_xo(inst)) {
	case OP_XFORM_XO_LFDUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LFDX:
		return (true);
	case OP_XFORM_XO_STFDUX:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_STFDX:
		acc->store = true;
		return (true);
	case OP_XFORM_XO_STXSDX:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LXSDX:
		acc->reg = instr_xform_vsr(inst);
		return (true);
	case OP_XFORM_XO_STXVD2X:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LXVD2X:
		acc->reg = instr_xform_vsr(inst);
		acc->size = VSR_BYTES;
		return (true);
	case OP_XFORM_XO_STXVW4X:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LXVW4X:
		acc->reg = instr_xform_vsr(inst);
		acc->size = VSR_BYTES;
		acc->esize = sizeof(uint32_t);
		return (true);
	case OP_XFORM_XO_STXVH8X:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LXVH8X:
		acc->reg = instr_xform_vsr(inst);
		acc->size = VSR_BYTES;
		acc->esize = sizeof(uint16_t);
		return (true);
	case OP_XFORM_XO_STXVB16X:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LXVB16X:
		acc->reg = instr_xform_vsr(inst);
		acc->size = VSR_BYTES;
		acc->esize = sizeof(uint8_t);
		return (true);
	case OP_XFORM_XO_STXVX:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_XFORM_XO_LXVX:
		acc->reg = instr_xform_vsr(inst);
		acc->size = VSR_BYTES;
		acc->esize = VSR_BYTES;
		return (true);
	}

	acc->vsr = false;
	return (false);
}

/*
 * Decode the faulting instruction.  The default is a doubleword access to a
 * GPR; each arm overrides what differs.
 */
static bool
instr_decode(uint32_t inst, struct align_access *acc)
{
	memset(acc, 0, sizeof(*acc));
	acc->size = sizeof(uint64_t);
	acc->esize = sizeof(uint64_t);
	acc->reg = EXC_ALI_INST_RST(inst);
	acc->ra = instr_ra(inst);

	switch (instr_opcode(inst)) {
	case OP_XFORM_31:
		return (instr_decode_xform_gpr(inst, acc) ||
		    instr_decode_xform_vsr(inst, acc));
#ifdef __powerpc64__
	case OP_DFORM_STD:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LD:
		switch (instr_ds_xo(inst)) {
		case OP_DSFORM_XO_LDU:		/* ldu, stdu */
			acc->update = true;
			/* FALLTHROUGH */
		case OP_DSFORM_XO_LD:		/* ld, std */
			return (true);
		case OP_DSFORM_XO_LWA:
			/*
			 * lwa, or stq arriving through OP_DFORM_STD above.
			 * stq moves a quadword from a GPR pair, so it is not
			 * handled.
			 */
			if (acc->store)
				return (false);
			acc->sext = true;
			acc->size = acc->esize = sizeof(uint32_t);
			return (true);
		}
		return (false);
#endif
	case OP_DFORM_STWU:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LWZU:
		acc->update = true;
		acc->size = acc->esize = sizeof(uint32_t);
		return (true);
	case OP_DFORM_STW:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LWZ:
		acc->size = acc->esize = sizeof(uint32_t);
		return (true);
	case OP_DFORM_LHAU:
		acc->update = true;
		/* FALLTHROUGH */
	case OP_DFORM_LHA:
		acc->sext = true;
		acc->size = acc->esize = sizeof(uint16_t);
		return (true);
	case OP_DFORM_STHU:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LHZU:
		acc->update = true;
		acc->size = acc->esize = sizeof(uint16_t);
		return (true);
	case OP_DFORM_STH:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LHZ:
		acc->size = acc->esize = sizeof(uint16_t);
		return (true);
	case OP_DFORM_STFDU:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LFDU:
		acc->update = true;
		acc->vsr = true;
		return (true);
	case OP_DFORM_STFD:
		acc->store = true;
		/* FALLTHROUGH */
	case OP_DFORM_LFD:
		acc->vsr = true;
		return (true);
	case OP_DSFORM_LXSD:
		/* XO 0 is lfdp, XO 3 is lxssp; neither is handled. */
		if (instr_ds_xo(inst) != OP_DSFORM_XO_LXSD)
			return (false);
		acc->reg += 32;			/* lxsd addresses VSR32-63 */
		acc->vsr = true;
		return (true);
	case OP_DQFORM_STXV:
		/*
		 * Opcode 61 holds the DQ-form lxv and stxv alongside the
		 * DS-form stfdp, stxsd and stxssp.  Of the latter only stxsd
		 * is handled.
		 */
		switch (instr_dq_xo(inst)) {
		case OP_DQFORM_XO_STXV:
			acc->store = true;
			/* FALLTHROUGH */
		case OP_DQFORM_XO_LXV:
			acc->reg = instr_dqform_vsr(inst);
			acc->size = VSR_BYTES;
			acc->esize = VSR_BYTES;
			acc->vsr = true;
			return (true);
		}
		if (instr_ds_xo(inst) != OP_DSFORM_XO_LXSD)
			return (false);
		acc->store = true;		/* stxsd */
		acc->reg += 32;
		acc->vsr = true;
		return (true);
	}

	return (false);
}

/*
 * Emulate an integer load or store with a misaligned storage operand.  The
 * union member names the low-addressed unit of the operand in either byte
 * order, so a narrow access needs no shifting, only the right width.
 */
static int
fix_unaligned_gpr(struct trapframe *frame, struct align_access *acc)
{
	union operand	op;
	char		*ea;

	ea = (char *)frame->dar;

	if (acc->store) {
		switch (acc->size) {
		case sizeof(uint16_t):
			op.h[0] = frame->fixreg[acc->reg];
			break;
		case sizeof(uint32_t):
			op.w[0] = frame->fixreg[acc->reg];
			break;
		default:
			op.dw[0] = frame->fixreg[acc->reg];
			break;
		}
	}

	if (fix_unaligned_io(ea, &op, acc->size, acc->store) != 0)
		return (-1);

	/*
	 * Read back through the member of the operand's own width; the bytes
	 * above it were never filled in.
	 */
	if (!acc->store) {
		switch (acc->size) {
		case sizeof(uint16_t):
			frame->fixreg[acc->reg] = acc->sext ?
			    (register_t)(int16_t)op.h[0] : op.h[0];
			break;
		case sizeof(uint32_t):
			frame->fixreg[acc->reg] = acc->sext ?
			    (register_t)(int32_t)op.w[0] : op.w[0];
			break;
		default:
			frame->fixreg[acc->reg] = op.dw[0];
			break;
		}
	}

	return (0);
}

/*
 * Read VSX register 'reg' out of the thread's saved state as the register's
 * big-endian byte image, which is the order the storage operand images are
 * expressed in.
 *
 * The saved copy is in the layout its save instruction produces, which in
 * little-endian mode is not that image: save_fpu() uses stxvd2x, which
 * reverses each doubleword of VSR0-31, and save_vec() uses stvx, which
 * reverses the whole quadword of the vector registers aliased by VSR32-63.
 */
static void
vsr_save(struct thread *td, u_int reg, union operand *op)
{
	struct pcb	*pcb;

	pcb = td->td_pcb;
	if (reg < 32) {
		KASSERT(PCPU_GET(fputhread) == td, ("FPU not owned by td"));
		save_fpu_nodrop(td);
		memcpy(op->b, &pcb->pcb_fpu.fpr[reg], VSR_BYTES);
		reverse_elements(op->b, VSR_BYTES, sizeof(uint64_t));
	} else {
		KASSERT(PCPU_GET(vecthread) == td, ("VMX not owned by td"));
		save_vec_nodrop(td);
		memcpy(op->b, pcb->pcb_vec.vr[reg - 32], VSR_BYTES);
		reverse_elements(op->b, VSR_BYTES, VSR_BYTES);
	}
}

/* Put a register's big-endian byte image back, and reload the unit from it. */
static void
vsr_restore(struct thread *td, u_int reg, union operand *op)
{
	struct pcb	*pcb;

	pcb = td->td_pcb;
	if (reg < 32) {
		reverse_elements(op->b, VSR_BYTES, sizeof(uint64_t));
		memcpy(&pcb->pcb_fpu.fpr[reg], op->b, VSR_BYTES);
		enable_fpu(td);
	} else {
		reverse_elements(op->b, VSR_BYTES, VSR_BYTES);
		memcpy(pcb->pcb_vec.vr[reg - 32], op->b, VSR_BYTES);
		enable_vec(td);
	}
}

/*
 * Emulate a floating point or VSX load or store with a misaligned storage
 * operand.
 */
static int
fix_unaligned_vsr(struct thread *td, struct trapframe *frame,
    struct align_access *acc)
{
	union operand	op, mem;
	char		*ea;

	/*
	 * The storage operand of a doubleword access is the register's first
	 * doubleword, so a load leaves the rest of the register alone.
	 */
	ea = (char *)frame->dar;
	if (acc->store) {
		critical_enter();
		vsr_save(td, acc->reg, &op);
		/* v0 and f0 are trashed at save so must be restored. */
		if (acc->reg < 32)
			enable_fpu(td);
		else
			enable_vec(td);
		critical_exit();
		reverse_elements(op.b, acc->size, acc->esize);
		return (fix_unaligned_io(ea, &op, acc->size, true));
	}

	if (fix_unaligned_io(ea, &mem, acc->size, false) != 0)
		return (-1);
	reverse_elements(mem.b, acc->size, acc->esize);

	/*
	 * The user read above can fault and sleep, so it stays outside the
	 * critical section.  Without the section, a context switch between
	 * the PCB update and the reload would save the live registers, still
	 * holding the pre-fault value, back over the PCB.
	 */
	critical_enter();
	vsr_save(td, acc->reg, &op);
	memcpy(op.b, mem.b, acc->size);
	vsr_restore(td, acc->reg, &op);
	critical_exit();

	return (0);
}

/*
 * Emulate an access whose storage operand is misaligned, by splitting it into
 * naturally aligned pieces.  Only the cases seen in the wild are decoded; more
 * can be added as necessary.
 *
 * The architecture raises this interrupt for any unaligned access to
 * caching-inhibited or write-through storage, which is how a compiler merging
 * adjacent device accesses trips over it, and for floating point and VSX
 * accesses whose operand is not word aligned, which happens to ordinary
 * memory.
 */
static int
fix_unaligned(struct thread *td, struct trapframe *frame)
{
	struct align_access	acc;
	uint32_t		inst;
	int			error;

	if (fueword32((const void *)frame->srr0, (int32_t *)&inst) != 0)
		return (-1);
	if (!instr_decode(inst, &acc))
		return (-1);

	if (acc.vsr)
		error = fix_unaligned_vsr(td, frame, &acc);
	else
		error = fix_unaligned_gpr(frame, &acc);
	if (error != 0)
		return (error);

	if (acc.update)
		frame->fixreg[acc.ra] = frame->dar;

	return (0);
}

#if defined(__powerpc64__) && defined(AIM)
#define MSKNSHL(x, m, n) "(((" #x ") & " #m ") << " #n ")"
#define MSKNSHR(x, m, n) "(((" #x ") & " #m ") >> " #n ")"

/* xvcpsgndp instruction, built in opcode format.
 * This can be changed to use mnemonic after a toolchain update.
 */
#define XVCPSGNDP(xt, xa, xb) \
	__asm __volatile(".long (" \
		MSKNSHL(60, 0x3f, 26) " | " \
		MSKNSHL(xt, 0x1f, 21) " | " \
		MSKNSHL(xa, 0x1f, 16) " | " \
		MSKNSHL(xb, 0x1f, 11) " | " \
		MSKNSHL(240, 0xff, 3) " | " \
		MSKNSHR(xa,  0x20, 3) " | " \
		MSKNSHR(xa,  0x20, 4) " | " \
		MSKNSHR(xa,  0x20, 5) ")")

/* Macros to normalize 1 or 10 VSX registers */
#define NORM(x)	XVCPSGNDP(x, x, x)
#define NORM10(x) \
	NORM(x ## 0); NORM(x ## 1); NORM(x ## 2); NORM(x ## 3); NORM(x ## 4); \
	NORM(x ## 5); NORM(x ## 6); NORM(x ## 7); NORM(x ## 8); NORM(x ## 9)

static void
normalize_inputs(void)
{
	register_t msr;

	/* enable VSX */
	msr = mfmsr();
	mtmsr(msr | PSL_VSX);

	NORM(0);   NORM(1);   NORM(2);   NORM(3);   NORM(4);
	NORM(5);   NORM(6);   NORM(7);   NORM(8);   NORM(9);
	NORM10(1); NORM10(2); NORM10(3); NORM10(4); NORM10(5);
	NORM(60);  NORM(61);  NORM(62);  NORM(63);

	/* restore MSR */
	mtmsr(msr);
}
#endif

#ifdef KDB
int
db_trap_glue(struct trapframe *frame)
{

	if (!(frame->srr1 & PSL_PR)
	    && (frame->exc == EXC_TRC || frame->exc == EXC_RUNMODETRC
	    	|| frame_is_trap_inst(frame)
		|| frame->exc == EXC_BPT
		|| frame->exc == EXC_DEBUG
		|| frame->exc == EXC_DSI)) {
		int type = frame->exc;

		/* Ignore DTrace traps. */
		if (*(uint32_t *)frame->srr0 == EXC_DTRACE)
			return (0);
		if (frame_is_trap_inst(frame)) {
			type = T_BREAKPOINT;
		}
		return (kdb_trap(type, 0, frame));
	}

	return (0);
}
#endif
