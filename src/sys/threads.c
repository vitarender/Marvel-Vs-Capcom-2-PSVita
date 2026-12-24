/* POSIX threads, mutexes, semaphores, and sleep HLE on PS Vita threads. */
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle_lock.h"
#include "imports.h"
#include "log.h"
#include "macho.h"
#include "objc.h"

void objc_thread_end(void);

enum { IOS_EINVAL = 22, IOS_EBUSY = 16, IOS_EAGAIN = 35, IOS_ESRCH = 3, IOS_EDEADLK = 11 };

#define MUTEX_MAGIC 0x58544d56u      /* "VMTX" */
#define ATTR_MAGIC 0x54484441u       /* "THDA" */

#define CORE_GAME SCE_KERNEL_CPU_MASK_USER_1
#define CORE_PS2 SCE_KERNEL_CPU_MASK_USER_0
#define CORE_OTHER SCE_KERNEL_CPU_MASK_USER_2
#define THREAD_PRIORITY 0x60         /* one step below the main thread's (main.c) */
#define PS2_GAME_ENTRY 0x226eec      /* the PS2 game's pthread (FUN_00226c0c starts it) */
#define DEFAULT_STACK (512 * 1024)

/* ---- threads ------------------------------------------------------------------------------ */

typedef struct host_thread {
	SceUID uid;
	void (*fn)(struct host_thread *);
	uint32_t start, arg;         /* pthread: the guest start routine and its argument */
	id target, object;           /* NSThread: the message */
	SEL sel;
	uint32_t result;
	int detached;
} host_thread;

static SceUID main_tid;
static int nthreads;

static int thread_entry(SceSize args, void *argp)
{
	(void)args;
	host_thread *t = *(host_thread **)argp;
	hle_enter();
	t->fn(t);
	objc_thread_end();
	int detached = t->detached;
	hle_leave();
	if (detached)
		free(t);
	return 0;
}

/* Starts t->fn(t) on a new Vita thread; the thread runs host code under the
 * HLE lock. NULL (and t freed) when the thread cannot be made. */
static host_thread *spawn(host_thread *t, const char *name, unsigned int stack, int affinity, int priority)
{
	if (stack < 64 * 1024)
		stack = 64 * 1024;
	t->uid = sceKernelCreateThread(name, thread_entry, priority, (stack + 0xfff) & ~0xfffu, 0, affinity, NULL);
	if (t->uid < 0) {
		tlog("threads: %s: sceKernelCreateThread failed (0x%08x)", name, (unsigned)t->uid);
		free(t);
		return NULL;
	}
	nthreads++;
	host_thread *tp = t;
	sceKernelStartThread(t->uid, sizeof(tp), &tp);
	return t;
}

int threads_is_main(void)
{
	return sceKernelGetThreadId() == main_tid;
}

/* ---- pthread_attr_t: magic, stack size, priority, policy, inherit, detach ------------------ */

int ios_pthread_attr_init(uint32_t *a)
{
	memset(a, 0, 40);
	a[0] = ATTR_MAGIC;
	a[1] = DEFAULT_STACK;
	a[2] = 31;
	a[3] = 1;   /* SCHED_OTHER */
	return 0;
}

int ios_pthread_attr_destroy(uint32_t *a) { a[0] = 0; return 0; }
int ios_pthread_attr_getschedparam(uint32_t *a, uint32_t *param) { param[0] = a[2]; return 0; }
int ios_pthread_attr_setschedparam(uint32_t *a, const uint32_t *param) { a[2] = param[0]; return 0; }
int ios_pthread_attr_setinheritsched(uint32_t *a, int v) { a[4] = (uint32_t)v; return 0; }
int ios_pthread_attr_setschedpolicy(uint32_t *a, int v) { a[3] = (uint32_t)v; return 0; }
int ios_pthread_attr_setstacksize(uint32_t *a, size_t v) { a[1] = (uint32_t)v; return 0; }
int ios_pthread_attr_setdetachstate(uint32_t *a, int v) { a[5] = (uint32_t)(v == 2); return 0; }   /* PTHREAD_CREATE_DETACHED */

/* ---- pthreads ----------------------------------------------------------------------------- */

static void run_pthread(host_thread *t)
{
	t->result = (uint32_t)GUEST_CALL(t->start, t->arg);
}

int ios_pthread_create(uint32_t *thread, const uint32_t *attr, uint32_t start, uint32_t arg)
{
	int ours = attr && attr[0] == ATTR_MAGIC;
	unsigned int stack = ours ? attr[1] : DEFAULT_STACK;
	char name[32], where[96];
	macho_describe(start, where, sizeof(where));
	snprintf(name, sizeof(name), "pthread %d", nthreads + 1);
	/* the first one is the PS2 system loop, then the PS2 game: a core each */
	int ps2 = (start & ~1u) - (uint32_t)g_image.slide == PS2_GAME_ENTRY;
	int affinity = ps2 ? CORE_PS2 : nthreads == 0 ? CORE_GAME : CORE_OTHER;
	int priority = ps2 ? THREAD_PRIORITY + 1 : THREAD_PRIORITY;
	host_thread *t = calloc(1, sizeof(*t));
	t->fn = run_pthread;
	t->start = start;
	t->arg = arg;
	t->detached = ours && attr[5];
	tlog("threads: pthread_create %s -> %s (stack %u KiB, priority %u, cores 0x%x, Vita priority 0x%x)", where, name,
	     stack >> 10, ours ? (unsigned)attr[2] : 31u, (unsigned)affinity, (unsigned)priority);
	if (thread)
		*thread = (uint32_t)(uintptr_t)t;
	if (!spawn(t, name, stack, affinity, priority)) {
		if (thread)
			*thread = 0;
		return IOS_EAGAIN;
	}
	return 0;
}

int ios_pthread_join(host_thread *t, uint32_t *value)
{
	if (!t)
		return IOS_ESRCH;
	int stat = 0;
	HLE_BLOCKING(sceKernelWaitThreadEnd(t->uid, &stat, NULL));
	if (value)
		*value = t->result;
	sceKernelDeleteThread(t->uid);
	free(t);
	return 0;
}

int ios_pthread_detach(host_thread *t)
{
	if (t)
		t->detached = 1;
	return 0;
}

void *ios_pthread_self(void) { return (void *)(uintptr_t)sceKernelGetThreadId(); }

/* ---- mutexes ------------------------------------------------------------------------------ */

/*
 * A guest mutex is a count of the threads that hold or want it, and a Vita
 * semaphore the waiters sleep on: taking a free mutex or giving back an
 * uncontended one is one atomic operation, with no system call. Nothing
 * records an owner, because the game unlocks some of its mutexes on another
 * thread than the one that locked them: a lightweight mutex
 * refuses that, and its owner's next lock then fails at once instead of
 * waiting. The functions are nolock imports (threads.def): they run without
 * the HLE lock, except to make a mutex.
 */
typedef struct {
	volatile int count;          /* 0 free, 1 held, n > 1: held with n - 1 waiters */
	SceUID sema;
} guest_mutex;

static guest_mutex *mutex_of(uint32_t *m)
{
	if (!m)
		return NULL;
	/* m[1] is written once, after the mutex is made, and before m[0] */
	guest_mutex *g = (guest_mutex *)(uintptr_t)m[1];
	if (g && m[0] == MUTEX_MAGIC)
		return g;
	/* zero-filled, PTHREAD_MUTEX_INITIALIZER: made now, by one thread */
	hle_enter();
	if (m[0] != MUTEX_MAGIC) {
		g = memalign(8, sizeof(*g));
		g->count = 0;
		g->sema = sceKernelCreateSema("guest mutex", 0, 0, 0x7fffffff, NULL);
		__sync_synchronize();
		m[1] = (uint32_t)(uintptr_t)g;
		__sync_synchronize();
		m[0] = MUTEX_MAGIC;
	}
	g = (guest_mutex *)(uintptr_t)m[1];
	hle_leave();
	return g;
}

int ios_pthread_mutex_init(uint32_t *m, const uint32_t *attr)
{
	(void)attr;
	if (!m)
		return IOS_EINVAL;
	m[0] = 0;
	m[1] = 0;
	mutex_of(m);
	return 0;
}

int ios_pthread_mutex_destroy(uint32_t *m)
{
	if (!m || m[0] != MUTEX_MAGIC)
		return IOS_EINVAL;
	guest_mutex *g = (guest_mutex *)(uintptr_t)m[1];
	m[0] = 0;
	m[1] = 0;
	sceKernelDeleteSema(g->sema);
	free(g);
	return 0;
}

int ios_pthread_mutex_lock(uint32_t *m)
{
	guest_mutex *g = mutex_of(m);
	if (!g)
		return IOS_EINVAL;
	if (__atomic_fetch_add(&g->count, 1, __ATOMIC_ACQUIRE) > 0)
		HLE_BLOCKING(sceKernelWaitSema(g->sema, 1, NULL));
	return 0;
}

int ios_pthread_mutex_trylock(uint32_t *m)
{
	guest_mutex *g = mutex_of(m);
	if (!g)
		return IOS_EINVAL;
	int free_ = 0;
	return __atomic_compare_exchange_n(&g->count, &free_, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED) ? 0 : IOS_EBUSY;
}

int ios_pthread_mutex_unlock(uint32_t *m)
{
	guest_mutex *g = mutex_of(m);
	if (!g)
		return IOS_EINVAL;
	if (__atomic_fetch_sub(&g->count, 1, __ATOMIC_RELEASE) > 1)
		sceKernelSignalSema(g->sema, 1);
	return 0;
}

/*
 * The same three functions as the guest's lazy pointers call them, without
 * the bridge (sys/fastpath.c): ARM code entered from the game's import stubs
 * (`ldr pc` interworks), r0 the guest pthread_mutex_t. A made mutex (m[1] set,
 * m[0] the magic) is taken or given back with one ldrex/strex loop and the
 * barrier the C versions have. A contended one calls threads_mutex_wait /
 * threads_mutex_wake with sp aligned to 8 for AAPCS (iOS keeps it aligned
 * to 4). Anything else (NULL, a mutex not made yet) goes to the import's own
 * stub, which runs the C version above.
 */
_Static_assert(__builtin_offsetof(guest_mutex, count) == 0 && __builtin_offsetof(guest_mutex, sema) == 4,
               "the fast paths read count at +0 and sema at +4");

uint32_t fast_slow_lock, fast_slow_trylock, fast_slow_unlock;   /* the imports' stubs */
void fast_mutex_lock(void);
void fast_mutex_trylock(void);
void fast_mutex_unlock(void);
void threads_mutex_wait(guest_mutex *g) __attribute__((used));
void threads_mutex_wake(guest_mutex *g) __attribute__((used));

void threads_mutex_wait(guest_mutex *g)
{
	HLE_BLOCKING(sceKernelWaitSema(g->sema, 1, NULL));
}

void threads_mutex_wake(guest_mutex *g)
{
	sceKernelSignalSema(g->sema, 1);
}

#ifdef __thumb__
#define THREADS_ASM_MODE "\t.thumb\n"
#else
#define THREADS_ASM_MODE "\t.arm\n"
#endif

/* r1 = the guest_mutex of the pthread_mutex_t in r0; else to label 9 */
#define FAST_MUTEX_OF                                                              \
	"\tcmp\tr0, #0\n"                                                          \
	"\tbeq\t9f\n"                                                              \
	"\tldr\tr1, [r0, #4]\n"                                                    \
	"\tcmp\tr1, #0\n"                                                          \
	"\tbeq\t9f\n"                                                              \
	"\tldr\tr2, [r0]\n"                                                        \
	"\tmovw\tr3, #0x4d56\n"                                                    \
	"\tmovt\tr3, #0x5854\n"   /* MUTEX_MAGIC */                                \
	"\tcmp\tr2, r3\n"                                                          \
	"\tbne\t9f\n"

/* label 9: on to the import's stub, r0 and lr untouched */
#define FAST_MUTEX_SLOW(slow)                                                      \
	"9:\tldr\tr12, =" slow "\n"                                                \
	"\tldr\tr12, [r12]\n"                                                      \
	"\tbx\tr12\n"

__asm__("\t.pushsection .text.fast_mutex, \"ax\", %progbits\n"
        "\t.syntax unified\n"
        "\t.arm\n"
        "\t.align 2\n"
        "\t.global fast_mutex_lock\n"
        "\t.type fast_mutex_lock, %function\n"
        "fast_mutex_lock:\n"
        FAST_MUTEX_OF
        "1:\tldrex\tr2, [r1]\n"
        "\tadd\tr3, r2, #1\n"
        "\tstrex\tr12, r3, [r1]\n"
        "\tcmp\tr12, #0\n"
        "\tbne\t1b\n"
        "\tdmb\tish\n"
        "\tcmp\tr2, #0\n"   /* waits when the old count was above 0, as the C version */
        "\tmovle\tr0, #0\n"
        "\tbxle\tlr\n"
        "\tmov\tr0, r1\n"
        "\tldr\tr12, =threads_mutex_wait\n"
        "\tb\tfast_mutex_call\n"
        FAST_MUTEX_SLOW("fast_slow_lock")
        "\t.size fast_mutex_lock, . - fast_mutex_lock\n"

        "\t.global fast_mutex_trylock\n"
        "\t.type fast_mutex_trylock, %function\n"
        "fast_mutex_trylock:\n"
        FAST_MUTEX_OF
        "1:\tldrex\tr2, [r1]\n"
        "\tcmp\tr2, #0\n"
        "\tbne\t2f\n"
        "\tmov\tr3, #1\n"
        "\tstrex\tr12, r3, [r1]\n"
        "\tcmp\tr12, #0\n"
        "\tbne\t1b\n"
        "\tdmb\tish\n"
        "\tmov\tr0, #0\n"
        "\tbx\tlr\n"
        "2:\tclrex\n"
        "\tmov\tr0, #16\n"   /* IOS_EBUSY */
        "\tbx\tlr\n"
        FAST_MUTEX_SLOW("fast_slow_trylock")
        "\t.size fast_mutex_trylock, . - fast_mutex_trylock\n"

        "\t.global fast_mutex_unlock\n"
        "\t.type fast_mutex_unlock, %function\n"
        "fast_mutex_unlock:\n"
        FAST_MUTEX_OF
        "\tdmb\tish\n"
        "1:\tldrex\tr2, [r1]\n"
        "\tsub\tr3, r2, #1\n"
        "\tstrex\tr12, r3, [r1]\n"
        "\tcmp\tr12, #0\n"
        "\tbne\t1b\n"
        "\tcmp\tr2, #1\n"
        "\tmovle\tr0, #0\n"
        "\tbxle\tlr\n"
        "\tmov\tr0, r1\n"
        "\tldr\tr12, =threads_mutex_wake\n"
        "\tb\tfast_mutex_call\n"
        FAST_MUTEX_SLOW("fast_slow_unlock")
        "\t.size fast_mutex_unlock, . - fast_mutex_unlock\n"

        /* calls r12(r0) with sp aligned to 8 and returns 0 to the guest; the
         * C code keeps r4-r11 and d8-d15, as iOS code expects too */
        "fast_mutex_call:\n"
        "\tpush\t{r4, lr}\n"
        "\tmov\tr4, sp\n"
        "\tbic\tsp, sp, #7\n"
        "\tblx\tr12\n"
        "\tmov\tsp, r4\n"
        "\tmov\tr0, #0\n"
        "\tpop\t{r4, pc}\n"
        "\t.ltorg\n"
        "\t.popsection\n" THREADS_ASM_MODE);

/* Binds the three imports to the fast paths (before macho_load); 0 when a
 * stub is not found. */
int threads_bind_fast_mutexes(void)
{
	fast_slow_lock = (uint32_t)import_lookup("_pthread_mutex_lock");
	fast_slow_trylock = (uint32_t)import_lookup("_pthread_mutex_trylock");
	fast_slow_unlock = (uint32_t)import_lookup("_pthread_mutex_unlock");
	if (!fast_slow_lock || !fast_slow_trylock || !fast_slow_unlock)
		return 0;
	import_register("_pthread_mutex_lock", (uintptr_t)fast_mutex_lock);
	import_register("_pthread_mutex_trylock", (uintptr_t)fast_mutex_trylock);
	import_register("_pthread_mutex_unlock", (uintptr_t)fast_mutex_unlock);
	return 1;
}

/* ---- sleeping ----------------------------------------------------------------------------- */

/* The game's threads wait for each other's frames by calling sched_yield in a
 * loop (services/mvc2_perf.c now answers the frame handshake's
 * two loops with semaphores). */
int ios_sched_yield(void)
{
	HLE_BLOCKING(sceKernelDelayThread(100));
	return 0;
}

int ios_usleep(unsigned int us)
{
	HLE_BLOCKING(sceKernelDelayThread(us ? us : 1));
	return 0;
}

unsigned int ios_sleep(unsigned int s)
{
	HLE_BLOCKING(sceKernelDelayThread(s * 1000000u));
	return 0;
}

/* ---- NSThread +detachNewThreadSelector:toTarget:withObject: (foundation/thread.c) ---------- */

static void run_detached(host_thread *t)
{
	uint32_t pool = objc_pool_push();
	MSG(t->target, t->sel, t->object);
	objc_pool_pop(pool);
	objc_release(t->target);
	objc_release(t->object);
}

void threads_detach(SEL sel, id target, id object)
{
	host_thread *t = calloc(1, sizeof(*t));
	t->fn = run_detached;
	t->target = objc_retain(target);
	t->object = objc_retain(object);
	t->sel = sel;
	t->detached = 1;
	char name[32];
	snprintf(name, sizeof(name), "NSThread %d", nthreads + 1);
	tlog("threads: -[%s %s] on %s", object_class_name(target), sel_name(sel), name);
	spawn(t, name, DEFAULT_STACK, CORE_OTHER, THREAD_PRIORITY);
}

/* ---- NSLock ------------------------------------------------------------------------------- */

static SceKernelLwMutexWork *lock_of(id self)
{
	SceKernelLwMutexWork *w = objc_state(self);
	if (!w) {
		w = memalign(8, sizeof(*w));
		sceKernelCreateLwMutex(w, "NSLock", 0, 0, NULL);
		objc_set_state(self, w, NULL);
	}
	return w;
}

id lock_m_init(id self, SEL _cmd) { (void)_cmd; lock_of(self); return self; }

void lock_m_lock(id self, SEL _cmd)
{
	(void)_cmd;
	SceKernelLwMutexWork *w = lock_of(self);
	if (sceKernelTryLockLwMutex(w, 1) < 0)
		HLE_BLOCKING(sceKernelLockLwMutex(w, 1, NULL));
}

void lock_m_unlock(id self, SEL _cmd) { (void)_cmd; sceKernelUnlockLwMutex(lock_of(self), 1); }
signed char lock_m_try(id self, SEL _cmd) { (void)_cmd; return sceKernelTryLockLwMutex(lock_of(self), 1) >= 0; }

signed char lock_m_before_date(id self, SEL _cmd, id date)
{
	(void)date;
	lock_m_lock(self, _cmd);
	return 1;
}

void lock_m_dealloc(id self, SEL _cmd)
{
	SceKernelLwMutexWork *w = objc_state(self);
	if (w) {
		objc_set_state(self, NULL, NULL);
		sceKernelDeleteLwMutex(w);
		free(w);
	}
	SUPER("NSLock", self, _cmd);
}

/* ---- setup -------------------------------------------------------------------------------- */

void threads_init(void)
{
	main_tid = sceKernelGetThreadId();
}
