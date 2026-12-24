/* ARMv7 Mach-O loader (kubridge memory mapping, rebases, and binds). */
#include <psp2/kernel/sysmem.h>
#include <kubridge.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "imports.h"
#include "log.h"
#include "macho.h"

#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RX 0x0C20D050
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))

enum {
	LC_SEGMENT = 0x1, LC_SYMTAB = 0x2, LC_UNIXTHREAD = 0x5, LC_UUID = 0x1b, LC_FUNCTION_STARTS = 0x26,
	LC_DYLD_INFO = 0x22, LC_DYLD_INFO_ONLY = 0x80000022, LC_MAIN = 0x80000028,
};
enum { MH_PIE = 0x200000 };

/* the build the game patches were made for (MarvelCap2Us 1.00.00) */
static const uint8_t expected_uuid[16] = {
	0xb5, 0x8c, 0x5f, 0x30, 0x3c, 0x03, 0x3e, 0x1a, 0x9d, 0x46, 0x7f, 0x34, 0x38, 0x7f, 0xb9, 0xe6,
};
enum { VM_PROT_EXECUTE = 4 };
enum { N_STAB = 0xe0, N_TYPE = 0x0e, N_SECT = 0x0e, N_ARM_THUMB_DEF = 0x0008 };

typedef struct {
	char name[17];
	uint32_t vmaddr, vmsize, fileoff, filesize, initprot;
	uint32_t sect_off, nsects;   /* section headers in the file */
	uint8_t *mem;                /* where its bytes are prepared (heap copy for __TEXT) */
	SceUID block;
} segment;

typedef struct { const char *name; uint32_t offset; } export_entry;
typedef struct { uint32_t addr; const char *name; } sym_entry;

macho_image g_image;

static uint8_t *file;
static size_t file_size;
static segment segs[8];
static int nsegs;
static uint32_t dyld[10];            /* rebase off/size, bind, weak, lazy, export */
static uint32_t symoff, nsyms, stroff, strsize, fstarts_off, fstarts_size;
static uint64_t main_entryoff;
static int have_main, have_uuid;
static uint32_t mh_flags, main_sym;  /* main_sym: _main from the symbol table, Thumb bit set */
static uint32_t thread_pc;           /* LC_UNIXTHREAD: crt1's start */
static uint8_t uuid[16];
static export_entry *exports;
static int nexports;
static sym_entry *syms;              /* defined nlist symbols + function starts, by address */
static int nsymsorted;

/* ---- helpers --------------------------------------------------------- */

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static uint32_t uleb(const uint8_t **p, const uint8_t *end)
{
	uint64_t v = 0;
	int shift = 0;
	while (*p < end) {
		uint8_t b = *(*p)++;
		if (shift < 64)
			v |= (uint64_t)(b & 0x7f) << shift;
		shift += 7;
		if (!(b & 0x80))
			break;
	}
	return (uint32_t)v;   /* modulo 2^32 */
}

static int32_t sleb(const uint8_t **p, const uint8_t *end)
{
	int64_t v = 0;
	int shift = 0;
	uint8_t b = 0;
	while (*p < end) {
		b = *(*p)++;
		if (shift < 64)
			v |= (int64_t)(b & 0x7f) << shift;
		shift += 7;
		if (!(b & 0x80))
			break;
	}
	if (shift < 64 && (b & 0x40))
		v |= -((int64_t)1 << shift);
	return (int32_t)v;
}

/* Pointer to the prepared bytes of link address `va`, or NULL. */
static uint8_t *at(uint32_t va, uint32_t len)
{
	for (int i = 0; i < nsegs; i++) {
		segment *s = &segs[i];
		if (s->mem && va >= s->vmaddr && va + len <= s->vmaddr + s->vmsize)
			return s->mem + (va - s->vmaddr);
	}
	return NULL;
}

static int export_cmp(const void *a, const void *b)
{
	return strcmp(((const export_entry *)a)->name, ((const export_entry *)b)->name);
}

static int sym_cmp(const void *a, const void *b)
{
	uint32_t x = ((const sym_entry *)a)->addr, y = ((const sym_entry *)b)->addr;
	return x < y ? -1 : x > y;
}

/* ---- export trie ----------------------------------------------------- */

static void trie_walk(const uint8_t *base, const uint8_t *end, const uint8_t *node, char *prefix, int plen, int cap)
{
	if (node < base || node >= end)
		return;
	const uint8_t *p = node;
	uint32_t tsize = uleb(&p, end);
	const uint8_t *children = p + tsize;
	if (tsize) {
		uint32_t flags = uleb(&p, end);
		if (!(flags & 0x08)) {   /* not a re-export */
			uint32_t off = uleb(&p, end);
			if (nexports % 1024 == 0)
				exports = realloc(exports, (nexports + 1024) * sizeof(*exports));
			exports[nexports].name = strdup(prefix);
			exports[nexports].offset = off;
			nexports++;
		}
	}
	if (children >= end)
		return;
	p = children;
	uint8_t count = *p++;
	for (int i = 0; i < count && p < end; i++) {
		const char *edge = (const char *)p;
		size_t elen = strnlen(edge, end - p);
		p += elen + 1;
		uint32_t child = uleb(&p, end);
		if (plen + (int)elen < cap) {
			memcpy(prefix + plen, edge, elen + 1);
			trie_walk(base, end, base + child, prefix, plen + (int)elen, cap);
			prefix[plen] = 0;
		}
	}
}

static uint32_t export_offset(const char *name, int *found)
{
	export_entry key = { name, 0 };
	export_entry *e = nexports ? bsearch(&key, exports, nexports, sizeof(*exports), export_cmp) : NULL;
	*found = e != NULL;
	return e ? e->offset : 0;
}

/* ---- binds ----------------------------------------------------------- */

enum { BIND_KIND_NORMAL, BIND_KIND_LAZY, BIND_KIND_WEAK };

/* dyld's lazy binder: every lazy pointer is bound here at load, so the game
 * never calls it */
static void stub_binder_trap(void)
{
	tlog("!! dyld_stub_binder called: unbound lazy pointer");
	import_report();
}

static void bind_one(uint32_t va, const char *name, int32_t addend, int ordinal, int kind)
{
	uint8_t *p = at(va, 4);
	if (!p) {
		tlog("macho: bind of %s outside the image (0x%08x)", name, (unsigned)va);
		return;
	}
	uintptr_t value = 0;
	int self = 0;
	if (kind == BIND_KIND_WEAK || ordinal <= 0) {
		int found;
		uint32_t off = export_offset(name, &found);
		if (found) {
			value = segs[1].vmaddr + g_image.slide + off;   /* mach header = start of __TEXT */
			self = 1;
		}
	}
	if (!self)
		value = import_lookup(name);
	if (!value && strcmp(name, "dyld_stub_binder") == 0)
		value = (uintptr_t)stub_binder_trap;
	if (!value) {
		if (kind == BIND_KIND_WEAK)
			return;   /* a weak definition with nothing to override it: keep the image's own */
		g_image.unresolved++;
		tlog("macho: unresolved bind %s (ordinal %d)", name, ordinal);
		return;
	}
	value += addend;
	memcpy(p, &value, 4);
	if (self)
		g_image.self_binds++;
	if (kind == BIND_KIND_LAZY)
		g_image.lazy_binds++;
	else if (kind == BIND_KIND_WEAK)
		g_image.weak_binds++;
	else
		g_image.binds++;
}

static void run_binds(uint32_t off, uint32_t size, int kind)
{
	if (!size)
		return;
	const uint8_t *p = file + off, *end = file + off + size;
	const char *name = "";
	int ordinal = 0;
	int32_t addend = 0;
	uint32_t va = 0;
	while (p < end) {
		uint8_t b = *p++, op = b & 0xf0, imm = b & 0x0f;
		switch (op) {
		case 0x00: /* DONE: ends a record in the lazy stream, the stream otherwise */
			if (kind != BIND_KIND_LAZY)
				return;
			break;
		case 0x10: ordinal = imm; break;
		case 0x20: ordinal = (int)uleb(&p, end); break;
		case 0x30: ordinal = imm ? (int)(int8_t)(0xf0 | imm) : 0; break;
		case 0x40:
			name = (const char *)p;
			p += strnlen(name, end - p) + 1;
			break;
		case 0x50: break;   /* type: always pointer */
		case 0x60: addend = sleb(&p, end); break;
		case 0x70: va = segs[imm].vmaddr + uleb(&p, end); break;
		case 0x80: va += uleb(&p, end); break;
		case 0x90: bind_one(va, name, addend, ordinal, kind); va += 4; break;
		case 0xa0: bind_one(va, name, addend, ordinal, kind); va += 4 + uleb(&p, end); break;
		case 0xb0: bind_one(va, name, addend, ordinal, kind); va += 4 + imm * 4; break;
		case 0xc0: {
			uint32_t count = uleb(&p, end), skip = uleb(&p, end);
			for (uint32_t i = 0; i < count; i++) {
				bind_one(va, name, addend, ordinal, kind);
				va += 4 + skip;
			}
			break;
		}
		default:
			tlog("macho: unknown bind opcode 0x%02x", b);
			return;
		}
	}
}

static void run_rebases(uint32_t off, uint32_t size)
{
	const uint8_t *p = file + off, *end = file + off + size;
	uint32_t va = 0;
	while (p < end) {
		uint8_t b = *p++, op = b & 0xf0, imm = b & 0x0f;
		uint32_t count = 0, skip = 0;
		switch (op) {
		case 0x00: return;
		case 0x10: continue;   /* type: pointer or text absolute, both 32-bit adds */
		case 0x20: va = segs[imm].vmaddr + uleb(&p, end); continue;
		case 0x30: va += uleb(&p, end); continue;
		case 0x40: va += imm * 4; continue;
		case 0x50: count = imm; break;
		case 0x60: count = uleb(&p, end); break;
		case 0x70: count = 1; skip = uleb(&p, end); break;
		case 0x80: count = uleb(&p, end); skip = uleb(&p, end); break;
		default:
			tlog("macho: unknown rebase opcode 0x%02x", b);
			return;
		}
		for (uint32_t i = 0; i < count; i++) {
			uint8_t *q = at(va, 4);
			if (q) {
				uint32_t v = rd32(q) + (uint32_t)g_image.slide;
				memcpy(q, &v, 4);
				g_image.rebases++;
			} else {
				tlog("macho: rebase outside the image (0x%08x)", (unsigned)va);
			}
			va += 4 + skip;
		}
	}
}

/* ---- symbols for logs -------------------------------------------------- */

static void build_symbols(void)
{
	int cap = (int)nsyms + 16384;
	syms = malloc(cap * sizeof(*syms));
	nsymsorted = 0;
	if (symoff && stroff) {
		for (uint32_t i = 0; i < nsyms; i++) {
			const uint8_t *e = file + symoff + i * 12;
			uint32_t strx = rd32(e), value = rd32(e + 8);
			uint8_t type = e[4];
			uint16_t desc = (uint16_t)(e[6] | (e[7] << 8));
			if ((type & N_STAB) || (type & N_TYPE) != N_SECT || strx >= strsize)
				continue;
			const char *name = (const char *)file + stroff + strx;
			if (!*name)
				continue;
			if (strcmp(name, "_main") == 0)
				main_sym = value | ((desc & N_ARM_THUMB_DEF) ? 1 : 0);
			syms[nsymsorted].addr = value;
			syms[nsymsorted].name = name;
			nsymsorted++;
		}
	}
	if (fstarts_off) {
		const uint8_t *p = file + fstarts_off, *end = p + fstarts_size;
		uint32_t va = segs[1].vmaddr;
		while (p < end && nsymsorted < cap) {
			uint32_t d = uleb(&p, end);
			if (!d)
				break;
			va += d;
			syms[nsymsorted].addr = va & ~1u;
			syms[nsymsorted].name = NULL;   /* "sub_<addr>" */
			nsymsorted++;
		}
	}
	qsort(syms, nsymsorted, sizeof(*syms), sym_cmp);
}

const char *macho_describe(uintptr_t addr, char *buf, size_t len)
{
	uintptr_t link = addr - g_image.slide;
	if (!g_image.slide || link < segs[1].vmaddr || link >= segs[2].vmaddr + segs[2].vmsize) {
		snprintf(buf, len, "host 0x%08x", (unsigned)addr);
		return buf;
	}
	link &= ~1u;
	int lo = 0, hi = nsymsorted - 1, best = -1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (syms[mid].addr <= link) { best = mid; lo = mid + 1; } else hi = mid - 1;
	}
	/* prefer a named symbol at the same address over "sub_" */
	while (best > 0 && syms[best - 1].addr == syms[best].addr && !syms[best].name)
		best--;
	if (best < 0)
		snprintf(buf, len, "0x%x", (unsigned)link);
	else if (syms[best].name)
		snprintf(buf, len, "%s+0x%x", syms[best].name, (unsigned)(link - syms[best].addr));
	else
		snprintf(buf, len, "sub_%x+0x%x", (unsigned)syms[best].addr, (unsigned)(link - syms[best].addr));
	return buf;
}

uintptr_t macho_symbol(const char *name)
{
	int found;
	uint32_t off = export_offset(name, &found);
	if (found)
		return segs[1].vmaddr + g_image.slide + off;
	for (int i = 0; i < nsymsorted; i++)
		if (syms[i].name && strcmp(syms[i].name, name) == 0)
			return syms[i].addr + g_image.slide;
	return 0;
}

/* The 68-byte section header of "__SEG,__sect" in the file, or NULL
 * (+32 link address, +36 size, +64 reserved2 = stub size). */
static const uint8_t *section_header(const char *segsect)
{
	const char *comma = strchr(segsect, ',');
	if (!comma)
		return NULL;
	for (int i = 0; i < nsegs; i++) {
		if (strlen(segs[i].name) != (size_t)(comma - segsect) || strncmp(segs[i].name, segsect, comma - segsect) != 0)
			continue;
		for (uint32_t k = 0; k < segs[i].nsects; k++) {
			const uint8_t *h = file + segs[i].sect_off + k * 68;
			char sect[17] = { 0 };
			memcpy(sect, h, 16);
			if (strcmp(sect, comma + 1) == 0)
				return h;
		}
	}
	return NULL;
}

uintptr_t macho_section(const char *segsect, uint32_t *size)
{
	const uint8_t *h = section_header(segsect);
	if (!h)
		return 0;
	if (size)
		*size = rd32(h + 36);
	return rd32(h + 32) + g_image.slide;
}

/* Every lazy pointer must be bound at load: an unbound one still holds the
 * unslid address of its __stub_helper entry, and dyld's helper is never set
 * up. Such a pointer goes to the binder trap, which logs. */
static void check_lazy_pointers(void)
{
	const uint8_t *la = section_header("__DATA,__la_symbol_ptr"), *sh = section_header("__TEXT,__stub_helper");
	if (!la || !sh)
		return;
	uint32_t va = rd32(la + 32), size = rd32(la + 36), lo = rd32(sh + 32), hi = lo + rd32(sh + 36);
	uint32_t trap = (uint32_t)(uintptr_t)stub_binder_trap;
	int left = 0;
	for (uint32_t off = 0; off + 4 <= size; off += 4) {
		uint8_t *q = at(va + off, 4);
		uint32_t v = q ? rd32(q) & ~1u : 0;
		if (q && ((v >= lo && v < hi) || (v >= lo + g_image.slide && v < hi + g_image.slide))) {
			memcpy(q, &trap, 4);
			left++;
		}
	}
	if (left)
		tlog("macho: %d lazy pointers without bind record -> binder trap", left);
}

/* crt1's start (ARM): sets up argc/argv/envp/apple, then `blx main` and `b exit`.
 * The first BL/BLX with an immediate in its first instructions is main. */
static uint32_t main_from_start(void)
{
	if (!thread_pc || (thread_pc & 1))
		return 0;
	for (int i = 0; i < 24; i++) {
		const uint8_t *q = at(thread_pc + 4 * i, 4);
		if (!q)
			return 0;
		uint32_t ins = rd32(q), pc = thread_pc + 4 * i + 8;
		int32_t off = (int32_t)(ins << 8) >> 6;
		if ((ins & 0xfe000000) == 0xfa000000)       /* blx imm: to Thumb, H bit is bit 1 */
			return (pc + off + ((ins >> 23) & 2)) | 1;
		if ((ins & 0x0f000000) == 0x0b000000 && (ins >> 28) == 0xe)   /* bl imm (ARM) */
			return pc + off;
	}
	return 0;
}

/* ---- loading ----------------------------------------------------------- */

static int read_file(const char *path, char *err, size_t errlen)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		snprintf(err, errlen, "Cannot open %s", path);
		return -1;
	}
	fseek(f, 0, SEEK_END);
	file_size = (size_t)ftell(f);
	fseek(f, 0, SEEK_SET);
	file = malloc(file_size);
	if (!file || fread(file, 1, file_size, f) != file_size) {
		fclose(f);
		snprintf(err, errlen, "Cannot read %s", path);
		return -1;
	}
	fclose(f);
	return 0;
}

static int parse_commands(char *err, size_t errlen)
{
	if (file_size < 28 || rd32(file) != 0xfeedface) {
		snprintf(err, errlen, "MarvelCap2Us is not a 32-bit ARM Mach-O executable (magic 0x%08x). A fat (multi-architecture) "
		         "or still encrypted binary is not supported.", file_size >= 4 ? (unsigned)rd32(file) : 0u);
		return -1;
	}
	uint32_t ncmds = rd32(file + 16);
	mh_flags = rd32(file + 24);
	const uint8_t *p = file + 28, *end = file + file_size;
	for (uint32_t i = 0; i < ncmds && p + 8 <= end; i++) {
		uint32_t cmd = rd32(p), size = rd32(p + 4);
		if (size < 8 || p + size > end)
			break;
		switch (cmd) {
		case LC_SEGMENT:
			if (nsegs < 8) {
				segment *s = &segs[nsegs++];
				memset(s, 0, sizeof(*s));
				memcpy(s->name, p + 8, 16);
				s->vmaddr = rd32(p + 24);
				s->vmsize = rd32(p + 28);
				s->fileoff = rd32(p + 32);
				s->filesize = rd32(p + 36);
				s->initprot = rd32(p + 44);
				s->nsects = rd32(p + 48);
				s->sect_off = (uint32_t)(p + 56 - file);
			}
			break;
		case LC_DYLD_INFO:
		case LC_DYLD_INFO_ONLY:
			for (int k = 0; k < 10; k++)
				dyld[k] = rd32(p + 8 + 4 * k);
			break;
		case LC_SYMTAB:
			symoff = rd32(p + 8); nsyms = rd32(p + 12); stroff = rd32(p + 16); strsize = rd32(p + 20);
			break;
		case LC_FUNCTION_STARTS:
			fstarts_off = rd32(p + 8); fstarts_size = rd32(p + 12);
			break;
		case LC_MAIN:
			memcpy(&main_entryoff, p + 8, 8);
			have_main = 1;
			break;
		case LC_UUID:
			if (size >= 24) {
				memcpy(uuid, p + 8, 16);
				have_uuid = 1;
			}
			break;
		case LC_UNIXTHREAD:   /* ARM thread state: flavor, count, r0-r15, cpsr; pc = crt1's start */
			if (size >= 16 + 16 * 4)
				thread_pc = rd32(p + 16 + 15 * 4);
			break;
		default:
			break;
		}
		p += size;
	}
	if (nsegs < 3 || strcmp(segs[1].name, "__TEXT") != 0 || strcmp(segs[2].name, "__DATA") != 0) {
		snprintf(err, errlen, "MarvelCap2Us: unexpected segments (expected __PAGEZERO, __TEXT, __DATA)");
		return -1;
	}
	if (!dyld[2]) {
		snprintf(err, errlen, "MarvelCap2Us: no LC_DYLD_INFO");
		return -1;
	}
	if (!(mh_flags & MH_PIE)) {
		snprintf(err, errlen, "MarvelCap2Us is not position-independent (MH_PIE): not the 1.00.00 build.");
		return -1;
	}
	if (!have_uuid || memcmp(uuid, expected_uuid, sizeof(uuid)) != 0) {
		char got[33] = "none";
		for (int i = 0; have_uuid && i < 16; i++)
			snprintf(got + 2 * i, 3, "%02x", uuid[i]);
		snprintf(err, errlen, "This MarvelCap2Us is not version 1.00.00 (Mach-O UUID %s). The port only works with the "
		         "1.00.00 build it was made for.", got);
		return -1;
	}
	return 0;
}

static int map_segments(char *err, size_t errlen)
{
	g_image.slide = LOAD_BASE - segs[1].vmaddr;
	for (int i = 0; i < nsegs; i++) {
		segment *s = &segs[i];
		if (!s->vmsize || strcmp(s->name, "__PAGEZERO") == 0 || strcmp(s->name, "__LINKEDIT") == 0)
			continue;
		uint32_t size = ALIGN(s->vmsize, 0x1000);
		SceKernelAllocMemBlockKernelOpt opt;
		memset(&opt, 0, sizeof(opt));
		opt.size = sizeof(opt);
		opt.attr = 0x1;   /* HAS_VBASE */
		opt.field_C = (SceUInt32)(s->vmaddr + g_image.slide);
		int exec = (s->initprot & VM_PROT_EXECUTE) != 0;
		s->block = kuKernelAllocMemBlock(exec ? "mvc2_rx" : "mvc2_rw",
		                                 exec ? SCE_KERNEL_MEMBLOCK_TYPE_USER_RX : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, &opt);
		void *mem = NULL;
		if (s->block < 0 || sceKernelGetMemBlockBase(s->block, &mem) < 0 || (uintptr_t)mem != s->vmaddr + g_image.slide) {
			snprintf(err, errlen, "kuKernelAllocMemBlock %s failed (0x%08X) at 0x%08X", s->name, (unsigned)s->block,
			         (unsigned)(s->vmaddr + g_image.slide));
			return -1;
		}
		/* executable blocks are prepared in a heap copy and copied in at the end */
		s->mem = exec ? calloc(1, size) : mem;
		if (!s->mem) {
			snprintf(err, errlen, "out of memory preparing %s (%u bytes)", s->name, (unsigned)size);
			return -1;
		}
		if (!exec)
			memset(s->mem, 0, size);
		if (s->filesize)
			memcpy(s->mem, file + s->fileoff, s->filesize < s->vmsize ? s->filesize : s->vmsize);
		tlog("macho: %-8s 0x%06x-0x%06x -> 0x%08x (%s)", s->name, (unsigned)s->vmaddr, (unsigned)(s->vmaddr + s->vmsize),
		     (unsigned)(uintptr_t)mem, exec ? "rx" : "rw");
		if (strcmp(s->name, "__TEXT") == 0) {
			g_image.text_start = (uintptr_t)mem;
			g_image.text_end = (uintptr_t)mem + s->vmsize;
		} else if (strcmp(s->name, "__DATA") == 0) {
			g_image.data_start = (uintptr_t)mem;
			g_image.data_end = (uintptr_t)mem + s->vmsize;
		}
	}
	return 0;
}

int macho_load(const char *path, macho_image *img, char *err, size_t errlen)
{
	memset(&g_image, 0, sizeof(g_image));
	if (read_file(path, err, errlen) < 0 || parse_commands(err, errlen) < 0 || map_segments(err, errlen) < 0)
		return -1;

	if (dyld[9]) {
		char prefix[1024] = { 0 };
		trie_walk(file + dyld[8], file + dyld[8] + dyld[9], file + dyld[8], prefix, 0, sizeof(prefix));
		qsort(exports, nexports, sizeof(*exports), export_cmp);
	}
	build_symbols();   /* finds _main and its Thumb bit in the nlist entries */
	if (have_main)
		g_image.main_addr = (segs[1].vmaddr + (uint32_t)main_entryoff) | (main_sym & 1);
	else if (main_sym)
		g_image.main_addr = main_sym;
	else
		g_image.main_addr = main_from_start();
	if (!g_image.main_addr) {
		snprintf(err, errlen, "MarvelCap2Us: no LC_MAIN, no _main symbol and no call to main in start");
		return -1;
	}

	run_rebases(dyld[0], dyld[1]);
	run_binds(dyld[2], dyld[3], BIND_KIND_NORMAL);
	run_binds(dyld[6], dyld[7], BIND_KIND_LAZY);
	run_binds(dyld[4], dyld[5], BIND_KIND_WEAK);
	check_lazy_pointers();

	/* executable segments: copy the prepared bytes into their RX blocks */
	for (int i = 0; i < nsegs; i++) {
		segment *s = &segs[i];
		if (!s->mem || !(s->initprot & VM_PROT_EXECUTE))
			continue;
		uintptr_t dst = s->vmaddr + g_image.slide;
		kuKernelCpuUnrestrictedMemcpy((void *)dst, s->mem, ALIGN(s->vmsize, 0x1000));
		kuKernelFlushCaches((void *)dst, ALIGN(s->vmsize, 0x1000));
		free(s->mem);
		s->mem = NULL;
	}

	uint32_t isize = 0;
	g_image.init_funcs = (const uint32_t *)macho_section("__DATA,__mod_init_func", &isize);
	g_image.ninit = (int)(isize / 4);
	g_image.main_addr += g_image.slide;
	tlog("macho: PIE; %d rebases", g_image.rebases);
	tlog("macho: %d exports %d symbols; binds %d normal %d lazy %d weak (%d self) %d unresolved",
	     nexports, nsymsorted, g_image.binds, g_image.lazy_binds, g_image.weak_binds, g_image.self_binds,
	     g_image.unresolved);
	char where[96];
	tlog("macho: main at %s (0x%08x), %d static initializers", macho_describe(g_image.main_addr, where, sizeof(where)),
	     (unsigned)g_image.main_addr, g_image.ninit);
	*img = g_image;
	return 0;
}
