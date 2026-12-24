/* Direct native bindings for hot memcpy, memset, and mutex calls. */
#include <psp2/kernel/clib.h>

#include <stdint.h>

#include "imports.h"
#include "log.h"

int threads_bind_fast_mutexes(void);   /* sys/threads.c */

void fastpath_install(void)
{
	import_register("_memcpy", (uintptr_t)sceClibMemmove);
	import_register("___memcpy_chk", (uintptr_t)sceClibMemmove);
	import_register("_memset", (uintptr_t)sceClibMemset);
	int mutexes = threads_bind_fast_mutexes();
	tlog("fastpath: memcpy, memset -> sceClib%s", mutexes ? ", guest mutexes -> fast path" : "");
}
