/* Import table dispatch and host symbol binding. */
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle_types.h"
#include "imports.h"
#include "sys/hle_lock.h"
#include "log.h"
#include "macho.h"

static int *order;         /* table indices sorted by name */
static uint32_t *calls;    /* calls of each missing import */

static int cmp_order(const void *a, const void *b)
{
	return strcmp(import_table[*(const int *)a].name, import_table[*(const int *)b].name);
}

static int cmp_key(const void *key, const void *elem)
{
	return strcmp((const char *)key, import_table[*(const int *)elem].name);
}

void imports_init(void)
{
	order = malloc(import_count * sizeof(*order));
	calls = calloc(import_count, sizeof(*calls));
	int funcs = 0, impl = 0;
	for (int i = 0; i < import_count; i++) {
		order[i] = i;
		if (import_table[i].flags & IMPORT_FUNC) {
			funcs++;
			impl += (import_table[i].flags & IMPORT_IMPLEMENTED) != 0;
		}
	}
	qsort(order, import_count, sizeof(*order), cmp_order);
	tlog("imports: %d (%d functions, %d implemented; %d data)", import_count, funcs, impl, import_count - funcs);
}

#define MAX_REGISTERED 64
static struct { const char *name; uintptr_t addr; } registered[MAX_REGISTERED];
static int nregistered;
static import_resolver resolvers[8];
static int nresolvers;

void import_register(const char *name, uintptr_t addr)
{
	for (int i = 0; i < nregistered; i++)
		if (strcmp(registered[i].name, name) == 0) {
			registered[i].addr = addr;
			return;
		}
	if (nregistered == MAX_REGISTERED) {
		tlog("!! import_register: table full (%s)", name);
		return;
	}
	registered[nregistered].name = name;
	registered[nregistered].addr = addr;
	nregistered++;
}

void import_add_resolver(import_resolver fn)
{
	if (nresolvers < (int)(sizeof(resolvers) / sizeof(resolvers[0])))
		resolvers[nresolvers++] = fn;
}

uintptr_t import_lookup(const char *name)
{
	for (int i = 0; i < nregistered; i++)
		if (strcmp(registered[i].name, name) == 0)
			return registered[i].addr;
	for (int i = 0; i < nresolvers; i++) {
		uintptr_t a = resolvers[i](name);
		if (a)
			return a;
	}
	const int *p = bsearch(name, order, import_count, sizeof(*order), cmp_key);
	return p ? import_table[*p].addr : 0;
}

static const char *lib_short(int index)
{
	const char *lib = import_libs[index], *slash = strrchr(lib, '/');
	return slash ? slash + 1 : lib;
}

uint64_t import_missing(int index, const uint32_t *w, uint32_t lr)
{
	uint32_t n = ++calls[index];
	if (n <= 3) {
		char where[96];
		tlog("missing %s [%s] from %s (r0-r3 %08x %08x %08x %08x)%s", import_table[index].name, lib_short(index),
		     macho_describe(lr, where, sizeof(where)), (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3],
		     n == 3 ? "; later calls counted only" : "");
	}
	return 0;
}

int import_missing_called(void)
{
	int called = 0;
	for (int i = 0; i < import_count; i++)
		called += calls[i] != 0;
	return called;
}

void import_report(void)
{
	log_sync();   /* every caller ends the process next: the log is written at once */
	int called = 0;
	for (int i = 0; i < import_count; i++)
		if (calls[i]) {
			if (!called)
				tlog("missing imports that were called:");
			called++;
			tlog("  %6u  %s [%s]", (unsigned)calls[i], import_table[i].name, lib_short(i));
		}
	tlog("missing imports called: %d", called);
}

/* ---- the HLE lock at the guest/host boundary (sys/hle_lock.h) ---- */

typedef uint64_t (*adapter_fn)(const uint32_t *w, uint32_t lr);
uint64_t guest_call_raw(uintptr_t fn, const uint32_t *words, int nwords);

uint64_t import_dispatch(const uint32_t *w, uint32_t lr, adapter_fn adapter)
{
	hle_enter();
	uint64_t r = adapter(w, lr);
	hle_leave();
	return r;
}

uint64_t guest_call(uintptr_t fn, const uint32_t *words, int nwords)
{
	int d = hle_release_all();
	uint64_t r = guest_call_raw(fn, words, nwords);
	hle_reacquire(d);
	return r;
}

uint64_t guest_call_n(uintptr_t fn, const uint32_t *args, int n)
{
	uint32_t w[16] = { 0 };
	if (n > 16)
		n = 16;
	memcpy(w, args, n * sizeof(*w));
	return guest_call(fn, w, n < 4 ? 4 : n);
}
