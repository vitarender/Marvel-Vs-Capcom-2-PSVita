/* Native ARM/Thumb function hook installer for game patches. */
#include <psp2/kernel/threadmgr.h>
#include <kubridge.h>

#include <stdlib.h>
#include <string.h>

#include "imports.h"
#include "log.h"
#include "macho.h"
#include "objc.h"
#include "services.h"
#include "sys/hle_lock.h"

_Static_assert(__builtin_offsetof(svc_hook, resume) == 0, "the trampolines read svc_hook.resume at +0");
_Static_assert(__builtin_offsetof(svc_hook, tramp) == 4, "svc_hook_entry reads svc_hook.tramp at +4");
_Static_assert(sizeof(svc_regs) == 32, "svc_hook_entry pushes 8 words");

void svc_hook_entry(void);
void svc_hook_after_thunk(void);

/* ---- the shared assembly: entry and return ----------------------------------- */

__asm__("\t.pushsection .text.svc_hook, \"ax\", %progbits\n"
        "\t.syntax unified\n"
        "\t.arm\n"
        "\t.align 2\n"
        /* r12 = the svc_hook, r0-r3 = the arguments, lr = the return address */
        "\t.global svc_hook_entry\n"
        "\t.type svc_hook_entry, %function\n"
        "svc_hook_entry:\n"
        "\tpush\t{r0-r3}\n"                 /* svc_regs.r[0..3] */
        "\tpush\t{r4, r5, r12, lr}\n"       /* svc_regs.r4, r5, hook, lr */
        "\tmov\tr5, sp\n"                   /* the frame (callee-saved) */
        "\tbic\tr4, r5, #7\n"
        "\tmov\tsp, r4\n"
        "\tmov\tr0, r12\n"
        "\tmov\tr1, r5\n"
        "\tbl\tsvc_hook_before\n"           /* 1: answer at once */
        "\tmov\tsp, r5\n"
        "\tcmp\tr0, #0\n"
        "\tpop\t{r4, r5, r12, lr}\n"
        "\tpop\t{r0-r3}\n"
        "\tbxne\tlr\n"
        "\tldr\tr12, [r12, #4]\n"           /* svc_hook.tramp */
        "\tbx\tr12\n"
        "\t.size svc_hook_entry, . - svc_hook_entry\n"
        /* the hooked function returned here: r0:r1 its result */
        "\t.global svc_hook_after_thunk\n"
        "\t.type svc_hook_after_thunk, %function\n"
        "svc_hook_after_thunk:\n"
        "\tpush\t{r0, r1, r4, r5}\n"
        "\tmov\tr5, sp\n"
        "\tbic\tr4, r5, #7\n"
        "\tmov\tsp, r4\n"
        "\tmov\tr0, r5\n"                   /* res[0], res[1] */
        "\tbl\tsvc_hook_returned\n"         /* the real return address */
        "\tmov\tr12, r0\n"
        "\tmov\tsp, r5\n"
        "\tpop\t{r0, r1, r4, r5}\n"
        "\tbx\tr12\n"
        "\t.size svc_hook_after_thunk, . - svc_hook_after_thunk\n"
        "\t.popsection\n" SVC_ASM_MODE);

/* ---- the C side ---------------------------------------------------------------- */

#define MAX_PENDING 32
#define MAX_HOOK_THREADS 8

typedef struct {
	svc_hook *h;
	uint32_t lr;      /* the real return address */
	uint32_t sp;      /* sp at the call (and at the return) */
	uint32_t user;
} pending_return;

/* A thread's pending returns. Only its own thread touches a stack it holds,
 * so they need no lock (nolock hooks push and pop them too). A stack is taken
 * with an atomic exchange of its uid: a free one, or one whose thread ended
 * with nothing pending (the PS2 game's thread is made again at each start). */
typedef struct {
	volatile SceUID uid;
	int n;
	pending_return p[MAX_PENDING];
} pending_stack;

static pending_stack stacks[MAX_HOOK_THREADS];

static int thread_ended(SceUID uid)
{
	SceKernelThreadInfo info;
	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);
	return sceKernelGetThreadInfo(uid, &info) < 0;
}

static pending_stack *my_stack(int make)
{
	SceUID me = sceKernelGetThreadId();
	for (int i = 0; i < MAX_HOOK_THREADS; i++)
		if (__atomic_load_n(&stacks[i].uid, __ATOMIC_ACQUIRE) == me)
			return &stacks[i];
	if (!make)
		return NULL;
	for (int i = 0; i < MAX_HOOK_THREADS; i++) {
		SceUID u = __atomic_load_n(&stacks[i].uid, __ATOMIC_ACQUIRE);
		if (u && (stacks[i].n || !thread_ended(u)))
			continue;
		if (__atomic_compare_exchange_n(&stacks[i].uid, &u, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			stacks[i].n = 0;
			return &stacks[i];
		}
	}
	objc_fatal("services: hooked calls pending on more than %d threads", MAX_HOOK_THREADS);
	return NULL;
}

static void push_pending(svc_hook *h, svc_regs *f, uint32_t user)
{
	pending_stack *s = my_stack(1);
	if (s->n == MAX_PENDING)
		objc_fatal("services: %d nested hooked calls (%s)", MAX_PENDING, h->name);
	pending_return *p = &s->p[s->n++];
	p->h = h;
	p->lr = f->lr;
	p->sp = (uint32_t)(uintptr_t)f + sizeof(*f);
	p->user = user;
	f->lr = (uint32_t)(uintptr_t)svc_hook_after_thunk;
}

int svc_hook_before(svc_hook *h, svc_regs *f) __attribute__((used));
uint32_t svc_hook_returned(uint32_t *res) __attribute__((used));

int svc_hook_before(svc_hook *h, svc_regs *f)
{
	uint32_t user = 0;
	if (h->nolock) {   /* handlers thread-safe on their own */
		if (h->before && h->before(h, f, &user) == SVC_ANSWER)
			return 1;
		if (h->after)
			push_pending(h, f, user);
		return 0;
	}
	hle_enter();
	if (h->before && h->before(h, f, &user) == SVC_ANSWER) {
		hle_leave();
		return 1;
	}
	if (h->after)
		push_pending(h, f, user);
	hle_leave();
	return 0;
}

uint32_t svc_hook_returned(uint32_t *res)
{
	uint32_t sp = (uint32_t)(uintptr_t)res + 16;   /* the thunk pushed 4 words */
	pending_stack *s = my_stack(0);
	while (s && s->n && s->p[s->n - 1].sp < sp) {
		tlog("services: %s no normal return: after hook skipped", s->p[s->n - 1].h->name);
		s->n--;
	}
	if (!s || !s->n || s->p[s->n - 1].sp != sp)
		objc_fatal("services: a hooked function returned with sp 0x%08x and no matching call", (unsigned)sp);
	pending_return p = s->p[--s->n];
	if (p.h->nolock) {
		p.h->after(p.h, res, p.user);
		return p.lr;
	}
	hle_enter();
	p.h->after(p.h, res, p.user);
	hle_leave();
	return p.lr;
}

/* ---- installing ------------------------------------------------------------------ */

uint32_t svc_rt(uint32_t link) { return link + (uint32_t)g_image.slide; }

int svc_code_matches(uint32_t link, const char *hex)
{
	if (!g_image.text_start || svc_rt(link) < g_image.text_start || svc_rt(link) + 12 > g_image.text_end)
		return 0;
	const uint8_t *code = (const uint8_t *)(uintptr_t)svc_rt(link);
	for (int i = 0; i < 12; i++) {
		char byte[3] = { hex[2 * i], hex[2 * i + 1], 0 };
		if (!byte[0] || !byte[1])
			return 0;
		if (code[i] != (uint8_t)strtoul(byte, NULL, 16))
			return 0;
	}
	return 1;
}

int svc_hook_install(svc_hook *h)
{
	if (h->installed)
		return 0;
	uint32_t at = svc_rt(h->addr);
	if ((at & 3) || h->nreloc < 8) {
		tlog("services: hook %s at 0x%x failed: unaligned or nreloc < 8", h->name, (unsigned)h->addr);
		return -1;
	}
	h->tramp = (uint32_t)(uintptr_t)h->tramp_fn | 1;
	h->resume = (at + h->nreloc) | 1;
	/* ldr.w pc, [pc, #0] (Thumb-2: f8df f000) and the entry stub's address */
	const uint32_t patch[2] = { 0xf000f8dfu, (uint32_t)(uintptr_t)h->entry & ~1u };
	int r = kuKernelCpuUnrestrictedMemcpy((void *)(uintptr_t)at, patch, sizeof(patch));
	kuKernelFlushCaches((void *)(uintptr_t)at, sizeof(patch));
	if (r < 0 || memcmp((const void *)(uintptr_t)at, patch, sizeof(patch)) != 0) {
		tlog("services: patching %s at 0x%08x failed (0x%08x)", h->name, (unsigned)at, (unsigned)r);
		return -1;
	}
	h->installed = 1;
	return 0;
}

uint32_t svc_hook_call_original(svc_hook *h, const uint32_t *args, int n)
{
	uintptr_t fn = h->installed ? h->tramp : (svc_rt(h->addr) | 1);
	return (uint32_t)guest_call_n(fn, args, n);
}

/* ---- setup ------------------------------------------------------------------------- */

void services_image_loaded(void)
{
	static int done;
	if (done || !g_image.text_start)
		return;
	done = 1;
	mvc2_install();
}
