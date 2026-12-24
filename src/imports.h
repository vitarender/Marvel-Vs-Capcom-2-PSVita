/* Import table and guest-call bridge declarations. */
#ifndef IMPORTS_H
#define IMPORTS_H

#include <stdint.h>

enum { IMPORT_FUNC = 1, IMPORT_DATA = 2, IMPORT_IMPLEMENTED = 4 };

typedef struct {
	const char *name;    /* Mach-O symbol name, with the leading '_' */
	uintptr_t addr;      /* stub (function) or host object (data) */
	uint32_t flags;
} import_def;

extern const import_def import_table[];
extern const int import_count;
extern const char *const import_libs[];   /* install name of each entry's library */

/* Builds the name index. */
void imports_init(void);
/* Address to bind for `name`, or 0 when the guest binary does not import it. Asks the
 * import_register'ed symbols and the resolvers first, then the generated
 * table. */
uintptr_t import_lookup(const char *name);
/* Bind `name` to `addr`, before the generated table (objects the runtime
 * makes, such as ___CFConstantStringClassReference). */
void import_register(const char *name, uintptr_t addr);
/* A resolver returns the address for a name, or 0 to pass (the Objective-C
 * runtime resolves _OBJC_CLASS_$_ and friends). */
typedef uintptr_t (*import_resolver)(const char *name);
void import_add_resolver(import_resolver fn);
/* Adapter of an import with no implementation: logs the first calls and
 * returns 0. */
uint64_t import_missing(int index, const uint32_t *w, uint32_t lr);
/* Missing imports that were called, with their call counts, to the log. */
void import_report(void);

/* Number of different missing imports called so far. */
int import_missing_called(void);

/* Call guest code (abi.S): `words` are the iOS argument words (r0-r3, then
 * the stack), at least 4 entries; returns r0:r1. Saves r9, which iOS code
 * may clobber. */
uint64_t guest_call(uintptr_t fn, const uint32_t *words, int nwords);

/* Convenience for up to 8 word arguments. */
uint64_t guest_call_n(uintptr_t fn, const uint32_t *args, int n);
#define GUEST_CALL(fn, ...) guest_call_n((uintptr_t)(fn), (const uint32_t[]){ __VA_ARGS__ }, \
	(int)(sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4))

#endif
