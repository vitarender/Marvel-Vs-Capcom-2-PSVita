/* NSFileHandle HLE over the VFS. */
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs/vfs.h"
#include "log.h"
#include "objc.h"
#include "sys/hle_lock.h"

#define MAX_FILES 32                 /* files kept open for reading */
#define BLOCK (64 * 1024)
#define NBLOCKS 64                   /* 4 MB of blocks */
#define BLOCK_DIRECT (128 * 1024)    /* larger reads skip the blocks */

typedef struct {
	char host[256];
	SceUID fd;                       /* -1: dropped (written since), opened again when read */
	uint64_t size;
	int bundle;                      /* read-only: opened without the HLE lock */
	int handles;                     /* open handles reading it */
	int busy;                        /* opens and reads of it going on without the HLE lock */
	uint32_t used;                   /* last opened (the oldest free slot is taken first) */
} shared_file;

typedef struct {
	SceUID fd;                       /* own descriptor (written files), else -1 */
	shared_file *sf;                 /* a bundle file, read through the cache */
	uint64_t pos;
} fh_state;

static shared_file files[MAX_FILES];
static int nfiles;
static struct {
	const shared_file *sf;
	uint32_t index;                  /* block number in the file */
	uint32_t len;                    /* bytes valid */
	uint32_t used;                   /* last use (LRU) */
	int loading;                     /* being read without the HLE lock: not to be reused */
	uint8_t *data;
} blocks[NBLOCKS];
static uint32_t clock_tick;

/* host opened for reading, its size in *end; < 0 when it cannot be */
static SceUID open_sized(const char *host, SceOff *end)
{
	SceUID fd = sceIoOpen(host, SCE_O_RDONLY, 0666);
	if (fd >= 0 && (*end = sceIoLseek(fd, 0, SCE_SEEK_END)) < 0) {
		sceIoClose(fd);
		fd = -1;
	}
	return fd;
}

/* up to n bytes at off with sceIoPread (its own offset), fewer at the end of
 * the file or on an error */
static uint32_t pread_all(SceUID fd, uint8_t *dst, uint32_t n, uint64_t off)
{
	uint32_t got = 0;
	while (got < n) {
		int r = sceIoPread(fd, dst + got, n - got, (SceOff)(off + got));
		if (r <= 0)
			break;
		got += (uint32_t)r;
	}
	return got;
}

/* (re)open sf's file; 0 when it cannot be. A bundle file opens without the
 * HLE lock (a memory card's open can take milliseconds); a home file under
 * it, so that no write (shared_drop) comes in between. */
static int shared_reopen(shared_file *sf)
{
	if (sf->fd >= 0)
		return 1;
	SceOff end = 0;
	SceUID fd;
	if (sf->bundle) {
		sf->busy++;
		HLE_BLOCKING(fd = open_sized(sf->host, &end));
		sf->busy--;
		if (sf->fd >= 0) {   /* another thread opened it meanwhile */
			if (fd >= 0)
				sceIoClose(fd);
			return 1;
		}
	} else
		fd = open_sized(sf->host, &end);
	if (fd < 0)
		return 0;
	sf->fd = fd;
	sf->size = (uint64_t)end;
	return 1;
}

/* sf's descriptor closed and its blocks dropped */
static void shared_close(shared_file *sf)
{
	if (sf->fd >= 0)
		sceIoClose(sf->fd);
	sf->fd = -1;
	for (int b = 0; b < NBLOCKS; b++)
		if (blocks[b].sf == sf)
			blocks[b].sf = NULL;
}

/* host's shared file, open; NULL when it cannot be (the handle then gets a
 * descriptor of its own). A file not open yet takes a free slot, else the
 * one opened longest ago that no handle reads and nothing else uses. */
static shared_file *shared_open(const char *host, int bundle)
{
	shared_file *sf = NULL, *old = NULL;
	for (int i = 0; i < nfiles && !sf; i++) {
		if (!strcmp(files[i].host, host))
			sf = &files[i];
		else if (!files[i].handles && !files[i].busy && (!old || files[i].used < old->used))
			old = &files[i];
	}
	if (!sf) {
		if (strlen(host) >= sizeof(files[0].host))
			return NULL;
		if (nfiles < MAX_FILES) {
			sf = &files[nfiles++];
		} else if (old) {
			shared_close(old);
			sf = old;
		} else {
			objc_warn_once("fh_files", "NSFileHandle: %d shared files in use; own fd",
			               MAX_FILES);
			return NULL;
		}
		snprintf(sf->host, sizeof(sf->host), "%s", host);
		sf->fd = -1;
		sf->size = 0;
		sf->bundle = bundle;
	}
	sf->used = ++clock_tick;
	return shared_reopen(sf) ? sf : NULL;
}

/* host is about to be written: its cached descriptor and blocks go */
static void shared_drop(const char *host)
{
	for (int i = 0; i < nfiles; i++)
		if (!strcmp(files[i].host, host) && files[i].fd >= 0)
			shared_close(&files[i]);
}

/* block `index` of the file, read in if needed; NULL when it cannot be.
 * A bundle file's read goes without the HLE lock (a game loading data with
 * many small reads held it for hundreds of ms a second, and the frame loop
 * could not present meanwhile): the block is marked loading and newest, so
 * no other thread takes it as its victim; one that wants the same block
 * meanwhile reads its own copy. A home file (the save) is read under the
 * lock: a write to it (shared_drop) closes its descriptor. */
static const uint8_t *block_get(shared_file *sf, uint32_t index, uint32_t *len)
{
	int victim = -1;
	for (int i = 0; i < NBLOCKS; i++) {
		if (blocks[i].loading)
			continue;
		if (blocks[i].sf == sf && blocks[i].index == index && blocks[i].data) {
			blocks[i].used = ++clock_tick;
			*len = blocks[i].len;
			return blocks[i].data;
		}
		if (victim < 0 || blocks[i].used < blocks[victim].used)
			victim = i;
	}
	if (victim < 0)
		return NULL;   /* every block is being read (NBLOCKS threads at once) */
	if (!blocks[victim].data && !(blocks[victim].data = malloc(BLOCK)))
		return NULL;
	blocks[victim].sf = NULL;
	blocks[victim].loading = 1;
	blocks[victim].used = ++clock_tick;
	SceUID fd = sf->fd;
	uint8_t *data = blocks[victim].data;
	uint64_t at = (uint64_t)index * BLOCK;
	uint32_t got;
	if (sf->bundle) {
		sf->busy++;
		HLE_BLOCKING(got = pread_all(fd, data, BLOCK, at));
		sf->busy--;
	} else {
		got = pread_all(fd, data, BLOCK, at);
	}
	blocks[victim].loading = 0;
	if (!got || sf->fd != fd)   /* failed, or the file's descriptor changed meanwhile */
		return NULL;
	blocks[victim].sf = sf;
	blocks[victim].index = index;
	blocks[victim].len = got;
	blocks[victim].used = ++clock_tick;
	*len = got;
	return blocks[victim].data;
}

void vfs_changed(const char *host) { shared_drop(host); }

/* up to n bytes at the handle's offset into dst; the bytes read */
static uint32_t shared_read(fh_state *st, uint8_t *dst, uint32_t n)
{
	shared_file *sf = st->sf;
	if (!shared_reopen(sf) || st->pos >= sf->size)
		return 0;
	if (n > sf->size - st->pos)
		n = (uint32_t)(sf->size - st->pos);
	uint32_t got = 0;
	if (n > BLOCK_DIRECT) {
		/* a bundle file's without the HLE lock, so the frame loop goes on
		 * while a match loads (busy keeps its descriptor open; see block_get) */
		SceUID fd = sf->fd;
		uint64_t pos = st->pos;
		if (sf->bundle) {
			sf->busy++;
			HLE_BLOCKING(got = pread_all(fd, dst, n, pos));
			sf->busy--;
		} else {
			got = pread_all(fd, dst, n, pos);
		}
		if (sf->fd != fd)
			got = 0;   /* the descriptor changed meanwhile: the bytes may not be the file's */
	} else {
		while (got < n) {
			uint64_t at = st->pos + got;
			uint32_t len, off = (uint32_t)(at % BLOCK);
			const uint8_t *b = block_get(sf, (uint32_t)(at / BLOCK), &len);
			if (!b || off >= len)
				break;
			uint32_t k = len - off < n - got ? len - off : n - got;
			memcpy(dst + got, b + off, k);
			got += k;
		}
	}
	st->pos += got;
	return got;
}

static void fh_free(void *p)
{
	fh_state *st = p;
	if (st->fd >= 0)
		sceIoClose(st->fd);
	if (st->sf)
		st->sf->handles--;
	free(st);
}

static id open_handle(id path, int flags)
{
	const char *p = nsstr_utf8(path);
	char host[512];
	if (!p || !vfs_host_path(p, host, sizeof(host)))
		return 0;
	vfs_stat_t vs;
	if (vfs_stat(p, &vs) < 0 || vs.type != VFS_FILE)
		return 0;
	if (flags != SCE_O_RDONLY && !vs.writable)
		return 0;
	fh_state *st = calloc(1, sizeof(*st));
	if (!st)
		return 0;
	st->fd = -1;
	if (flags == SCE_O_RDONLY) {
		st->sf = shared_open(host, !vs.writable);   /* read through the cache */
		if (st->sf)
			st->sf->handles++;
	} else
		shared_drop(host);
	if (!st->sf) {
		/* a read-only open without the HLE lock (host and st are this call's
		 * own); one for writing under it, after shared_drop */
		SceUID fd;
		if (flags == SCE_O_RDONLY)
			HLE_BLOCKING(fd = sceIoOpen(host, flags, 0666));
		else
			fd = sceIoOpen(host, flags, 0666);
		if (fd < 0) {
			free(st);
			return 0;
		}
		st->fd = fd;
	}
	id h = objc_alloc(CLS("NSFileHandle"));
	objc_set_state(h, st, fh_free);
	return objc_autorelease(h);
}

static fh_state *state_of(id self) { return objc_state(self); }

id fh_m_for_reading(id cls, SEL _cmd, id path)
{
	(void)cls;
	(void)_cmd;
	return open_handle(path, SCE_O_RDONLY);
}
id fh_m_for_writing(id cls, SEL _cmd, id path) { (void)cls; (void)_cmd; return open_handle(path, SCE_O_WRONLY); }
id fh_m_for_updating(id cls, SEL _cmd, id path) { (void)cls; (void)_cmd; return open_handle(path, SCE_O_RDWR); }

/* up to `n` bytes from the current offset, as an autoreleased NSData */

id fh_m_read_length(id self, SEL _cmd, unsigned int n)
{
	(void)_cmd;
	fh_state *st = state_of(self);
	uint8_t *buf = malloc(n ? n : 1);
	uint32_t got = 0;
	if (st && buf) {
		if (st->sf) {
			got = shared_read(st, buf, n);
		} else if (st->fd >= 0) {
			SceUID fd = st->fd;
			HLE_BLOCKING(   /* the handle's own descriptor and offset */
				while (got < n) {
					int r = sceIoRead(fd, buf + got, n - got);
					if (r <= 0)
						break;
					got += (uint32_t)r;
				});
		}
	}
	if (!buf)
		return MSG(CLS("NSData"), S("data"));
	return MSG(CLS("NSData"), S("dataWithBytesNoCopy:length:freeWhenDone:"), (uint32_t)(uintptr_t)buf, got, 1);
}

uint64_t fh_m_offset(id self, SEL _cmd);
uint64_t fh_m_seek_end(id self, SEL _cmd);
void fh_m_seek(id self, SEL _cmd, uint64_t off);

id fh_m_read_to_end(id self, SEL _cmd)
{
	uint64_t pos = fh_m_offset(self, _cmd), end = fh_m_seek_end(self, _cmd);
	fh_m_seek(self, _cmd, pos);
	return fh_m_read_length(self, _cmd, end > pos ? (unsigned int)(end - pos) : 0);
}

void fh_m_write(id self, SEL _cmd, id data)
{
	(void)_cmd;
	fh_state *st = state_of(self);
	SceUID fd = st ? st->fd : -1;
	const uint8_t *p = (const uint8_t *)(uintptr_t)MSG(data, S("bytes"));
	uint32_t n = MSG(data, S("length"));
	while (fd >= 0 && p && n) {
		int r = sceIoWrite(fd, p, n);
		if (r <= 0) {
			tlog("!! NSFileHandle writeData: failed (0x%08x)", (unsigned)r);
			return;
		}
		p += r;
		n -= r;
	}
}

void fh_m_seek(id self, SEL _cmd, uint64_t off)
{
	(void)_cmd;
	fh_state *st = state_of(self);
	if (!st)
		return;
	if (st->sf)
		st->pos = off;
	else if (st->fd >= 0)
		sceIoLseek(st->fd, (SceOff)off, SCE_SEEK_SET);
}

uint64_t fh_m_seek_end(id self, SEL _cmd)
{
	(void)_cmd;
	fh_state *st = state_of(self);
	if (!st)
		return 0;
	if (st->sf)
		return st->pos = shared_reopen(st->sf) ? st->sf->size : 0;
	SceOff r = st->fd >= 0 ? sceIoLseek(st->fd, 0, SCE_SEEK_END) : 0;
	return r < 0 ? 0 : (uint64_t)r;
}

uint64_t fh_m_offset(id self, SEL _cmd)
{
	(void)_cmd;
	fh_state *st = state_of(self);
	if (!st)
		return 0;
	if (st->sf)
		return st->pos;
	SceOff r = st->fd >= 0 ? sceIoLseek(st->fd, 0, SCE_SEEK_CUR) : 0;
	return r < 0 ? 0 : (uint64_t)r;
}

void fh_m_truncate(id self, SEL _cmd, uint64_t off)
{
	(void)self;
	(void)_cmd;
	(void)off;
	objc_warn_once("fh_truncate", "NSFileHandle truncateFileAtOffset: unsupported, ignored");
}

void fh_m_close(id self, SEL _cmd)
{
	(void)_cmd;
	fh_state *st = state_of(self);
	if (st && st->fd >= 0) {
		sceIoClose(st->fd);
		st->fd = -1;
	}
	if (st && st->sf) {
		st->sf->handles--;
		st->sf = NULL;               /* the shared descriptor stays open */
	}
}

void fh_m_sync(id self, SEL _cmd) { (void)self; (void)_cmd; }   /* writes are not buffered */
