/* Mach-O image loader interface. */
#ifndef MACHO_H
#define MACHO_H

#include <stddef.h>
#include <stdint.h>

/* the image is 181 MiB: at 0x90000000 it ends below 0xa0000000 */
#define LOAD_BASE 0x90000000u

typedef struct {
	uintptr_t slide;                     /* runtime address = link address + slide */
	uintptr_t text_start, text_end;      /* runtime range of __TEXT */
	uintptr_t data_start, data_end;      /* runtime range of __DATA */
	uintptr_t main_addr;                 /* runtime, Thumb bit set when Thumb */
	const uint32_t *init_funcs;          /* __mod_init_func: runtime pointers */
	int ninit;
	int rebases, binds, lazy_binds, weak_binds, self_binds;
	int unresolved;                      /* bind names not in the import table */
} macho_image;

extern macho_image g_image;

/* Load `path` (MarvelCap2Us). Returns 0, or -1 with `err` set. */
int macho_load(const char *path, macho_image *img, char *err, size_t errlen);

/* "sub_c1e4+0x10" / "_main+0x8" (link addresses) for an address inside the
 * image, "host 0x..." otherwise. */
const char *macho_describe(uintptr_t addr, char *buf, size_t len);

/* Runtime address of a symbol the image exports or defines in its symbol
 * table (Thumb bit set for Thumb functions), or 0. */
uintptr_t macho_symbol(const char *name);

/* Section of the image by name ("__DATA,__mod_init_func"): runtime address and size, or 0. */
uintptr_t macho_section(const char *segsect, uint32_t *size);

#endif
