// SPDX-License-Identifier: GPL-2.0-only
/*
 * ARMv7-M and ARMv8-M Mainline faults.
 *
 * Copyright (C) 2026 Brad Hawthorne
 *
 * A MemManage, BusFault or UsageFault taken from user space, or a
 * HardFault from a breakpoint or an escalated fault there, becomes a
 * signal for the task that caused it. The signal is acted on by PendSV
 * on the way back to user space, at the kernel's own priority, never in
 * the fault's: the faults are at the IRQs' priority or above, so the
 * kernel cannot sleep or schedule there. Any other fault keeps the fatal
 * path in entry-v7m.S, a fault in the kernel among them: on no-MMU the
 * kernel's user accesses have no fixups, so a bad pointer passed to a
 * system call still stops the machine.
 *
 * A stacking fault (stacking, unstacking, lazy FP state preservation or
 * a stack limit) leaves no frame at the task's stack pointer, so the task
 * cannot be returned to: it is ended by a signal it cannot catch, since a
 * handler would run on the same stack.
 *
 * On ARMv8-M Mainline a stack limit violation on the main stack is a
 * kernel stack overflow, taken as a UsageFault or, with interrupts
 * masked or at an IRQ's priority, escalated to HardFault. The core
 * refuses the access or stack pointer update that would cross MSPLIM, so
 * the main stack pointer is left at or just above the limit, with no
 * room to rely on. The entry moves to a stack of its own before anything
 * is pushed, and the kernel panics.
 */
#include <linux/bits.h>
#include <linux/io.h>
#include <linux/linkage.h>
#include <linux/panic.h>
#include <linux/printk.h>
#include <linux/ptrace.h>
#include <linux/ratelimit.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <asm/v7m.h>

#define CFSR_MMARVALID		BIT(7)
#define CFSR_IMPRECISERR	BIT(10)
#define CFSR_BFARVALID		BIT(15)
#define CFSR_INVSTATE		BIT(17)
#define CFSR_INVPC		BIT(18)
#define CFSR_NOCP		BIT(19)
#define CFSR_UNALIGNED		BIT(24)
#define CFSR_DIVBYZERO		BIT(25)

#define EXC_HARDFAULT		3
#define EXC_MEMMANAGE		4
#define EXC_BUSFAULT		5

static DEFINE_RATELIMIT_STATE(v7m_user_fault_rs, DEFAULT_RATELIMIT_INTERVAL,
			      DEFAULT_RATELIMIT_BURST);

/*
 * Read by the entry in place of the task's stack after a stacking fault,
 * so that it never loads a frame from an address the task chose.
 */
u32 v7m_no_frame[8] __aligned(8);

/* The stack the entry moves to on a kernel stack overflow. */
u8 v7m_overflow_stack[V7M_OVERFLOW_STACK_SIZE] __aligned(8);

asmlinkage void v7m_user_fault(struct pt_regs *regs);
asmlinkage void __noreturn v7m_kernel_stack_overflow(unsigned long sp,
						     unsigned long limit);

/*
 * The status of the fault being taken: the active exception's own field
 * of CFSR, or for a HardFault escalated from a configurable fault, all of
 * it. Another field may belong to a fault still pending.
 */
static u32 v7m_fault_status(void __iomem *scb, u32 exception)
{
	u32 cfsr = readl(scb + V7M_SCB_CFSR);

	switch (exception) {
	case EXC_MEMMANAGE:
		return cfsr & V7M_SCB_CFSR_MMFSR;
	case EXC_BUSFAULT:
		return cfsr & V7M_SCB_CFSR_BFSR;
	case EXC_HARDFAULT:
		return cfsr;
	default:
		return cfsr & V7M_SCB_CFSR_UFSR;
	}
}

asmlinkage void v7m_user_fault(struct pt_regs *regs)
{
	void __iomem *scb = BASEADDR_V7M_SCB;
	u32 exception = readl(scb + V7M_SCB_ICSR) & V7M_SCB_ICSR_VECTACTIVE;
	unsigned long addr = regs->ARM_pc;
	u32 hfsr = 0, mmfar, bfar, status;
	int sig, code;

	if (exception == EXC_HARDFAULT) {
		u32 dfsr = readl(scb + V7M_SCB_DFSR);

		hfsr = readl(scb + V7M_SCB_HFSR);
		writel(hfsr, scb + V7M_SCB_HFSR);
		writel(dfsr, scb + V7M_SCB_DFSR);
		if ((hfsr & V7M_SCB_HFSR_DEBUGEVT) ||
		    (dfsr & V7M_SCB_DFSR_BKPT)) {
			/*
			 * A BKPT with no debugger to take it: the only debug
			 * event a task can raise with debug disabled.
			 */
			status = 0;
			sig = SIGTRAP;
			code = TRAP_BRKPT;
			goto signal;
		}
		if (!(hfsr & V7M_SCB_HFSR_FORCED) ||
		    !v7m_fault_status(scb, exception)) {
			/*
			 * Nothing says what the task did, so it cannot be
			 * returned to: it would take the same fault again.
			 */
			printk_deferred(KERN_ERR "%s[%d]: unknown HardFault at pc %08lx hfsr %08x dfsr %08x\n",
					current->comm, task_pid_nr(current),
					regs->ARM_pc, hfsr, dfsr);
			force_fatal_sig(SIGILL);
			return;
		}
	}

	status = v7m_fault_status(scb, exception);
	/* Read before the status is cleared: the valid bits guard them. */
	mmfar = readl(scb + V7M_SCB_MMFAR);
	bfar = readl(scb + V7M_SCB_BFAR);
	/*
	 * The status bits stay set until written back as ones. After a
	 * stacking fault the entry has cleared the faults left pending for
	 * the task, and their status goes with them.
	 */
	if (status & V7M_SCB_CFSR_STACKING)
		writel(readl(scb + V7M_SCB_CFSR), scb + V7M_SCB_CFSR);
	else
		writel(status, scb + V7M_SCB_CFSR);

	if (status & V7M_SCB_CFSR_MMFSR) {
		sig = SIGSEGV;
		code = SEGV_ACCERR;
		if (status & CFSR_MMARVALID)
			addr = mmfar;
	} else if (status & V7M_SCB_CFSR_BFSR) {
		sig = SIGBUS;
		code = BUS_ADRERR;
		if (status & CFSR_BFARVALID)
			addr = bfar;
		else if (status & CFSR_IMPRECISERR)
			/*
			 * Asynchronous: no address, and the store may have
			 * been issued before the task last entered user space.
			 */
			addr = 0;
	} else if (status & V7M_SCB_CFSR_STKOF) {
		sig = SIGSEGV;
		code = SEGV_ACCERR;
	} else if (status & CFSR_DIVBYZERO) {
		sig = SIGFPE;
		code = FPE_INTDIV;
	} else if (status & CFSR_UNALIGNED) {
		sig = SIGBUS;
		code = BUS_ADRALN;
	} else if (status & CFSR_NOCP) {
		sig = SIGILL;
		code = ILL_COPROC;
	} else if (status & (CFSR_INVSTATE | CFSR_INVPC)) {
		sig = SIGILL;
		code = ILL_ILLOPN;
	} else if (status) {
		sig = SIGILL;
		code = ILL_ILLOPC;
	} else {
		/*
		 * No status for this fault: the stacking fault that ended
		 * the task it belonged to has already cleared it.
		 */
		return;
	}

signal:
	/* Deferred: the console must not run at this exception's priority. */
	if (((status & V7M_SCB_CFSR_STACKING) || unhandled_signal(current, sig)) &&
	    __ratelimit(&v7m_user_fault_rs))
		printk_deferred(KERN_INFO "%s[%d]: signal %d code %d at pc %08lx addr %08lx cfsr %08x hfsr %08x\n",
				current->comm, task_pid_nr(current), sig, code,
				regs->ARM_pc, addr, status, hfsr);

	if (status & V7M_SCB_CFSR_STACKING)
		force_fatal_sig(sig);
	else
		force_sig_fault(sig, code, (void __user *)addr);
}

/*
 * SP is the main stack pointer the fault left. Above the limit, the core
 * stacked the fault's frame there: the overflow was an instruction's (a
 * push or an sp update) and the frame names it. At the limit, stacking was
 * what overflowed, and nothing was stored.
 */
asmlinkage void __noreturn v7m_kernel_stack_overflow(unsigned long sp,
						     unsigned long limit)
{
	void __iomem *scb = BASEADDR_V7M_SCB;
	u32 cfsr = readl(scb + V7M_SCB_CFSR);
	u32 hfsr = readl(scb + V7M_SCB_HFSR);

	if (sp > limit) {
		const u32 *frame = (const u32 *)sp;

		pr_emerg("kernel stack overflow at pc %pS lr %pS\n",
			 (void *)(unsigned long)frame[6],
			 (void *)(unsigned long)frame[5]);
	}
	panic("kernel stack overflow: sp %08lx limit %08lx cfsr %08x hfsr %08x in %s[%d]\n",
	      sp, limit, cfsr, hfsr, current->comm, task_pid_nr(current));
}
