/* CoreFoundation allocator, CFArray, CFDictionary, CFNumber, and CFData HLE. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "objc.h"

/* CFBooleanRef variables; `char` arrays because the generated table declares them so */
char cfc_kCFBooleanTrue[4] __attribute__((aligned(4)));
char cfc_kCFBooleanFalse[4] __attribute__((aligned(4)));

void cfc_init(void)
{
	id yes = MSG(CLS("NSNumber"), S("numberWithBool:"), 1);
	id no = MSG(CLS("NSNumber"), S("numberWithBool:"), 0);
	memcpy(cfc_kCFBooleanTrue, &yes, sizeof(yes));
	memcpy(cfc_kCFBooleanFalse, &no, sizeof(no));
}

/* ---- memory management ---------------------------------------------------------- */

id hle_CFRetain(id o)
{
	if (!o)
		objc_fatal("CFRetain(NULL)");
	return objc_retain(o);
}

void hle_CFRelease(id o)
{
	if (!o)
		objc_fatal("CFRelease(NULL)");
	objc_release(o);
}

/* no garbage collector: returns its argument */
id hle_CFMakeCollectable(id o) { return o; }

/* ---- arrays and numbers (toll-free bridged) ----------------------------------------- */

id hle_CFArrayGetValueAtIndex(id a, int i)
{
	uint32_t n = MSG(a, S("count"));
	if (i < 0 || (uint32_t)i >= n) {
		char key[48];
		snprintf(key, sizeof(key), "cfarray%d", i);
		objc_warn_once(key, "CFArrayGetValueAtIndex: index %d out of bounds (count %u)", i, (unsigned)n);
		return 0;
	}
	return MSG(a, S("objectAtIndex:"), (uint32_t)i);
}

/* CFNumberType of the storage type; CFBooleans answer kCFNumberCharType (7) */
int hle_CFNumberGetType(id n)
{
	if (objc_is_kind(n, CLS("__NSCFBoolean")))
		return 7;
	if (!objc_is_kind(n, CLS("NSNumber")))
		return 3;
	const char *t = (const char *)(uintptr_t)MSG(n, S("objCType"));
	switch (t ? t[0] : 'i') {
	case 'c': return 1;   /* kCFNumberSInt8Type */
	case 's': return 2;   /* kCFNumberSInt16Type */
	case 'q': case 'Q': return 4;   /* kCFNumberSInt64Type */
	case 'f': return 5;   /* kCFNumberFloat32Type */
	case 'd': return 6;   /* kCFNumberFloat64Type */
	default: return 3;    /* kCFNumberSInt32Type */
	}
}
