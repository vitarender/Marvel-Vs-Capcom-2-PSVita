/* Asynchronous file logger (ux0:data/mvc2/log.txt) and sceClibPrintf output. */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>

#include <stdio.h>
#include <string.h>

#include "log.h"

#define LOG_BUF (64 * 1024)          /* lines waiting for the writer */
#define WRITE_EVERY_US 200000

static SceUID log_fd = -1;
static SceKernelLwMutexWork buf_lock __attribute__((aligned(8)));    /* pend, pend_n, dropped */
static SceKernelLwMutexWork file_lock __attribute__((aligned(8)));   /* the file's writes, one batch after the other */
static char bufs[2][LOG_BUF];
static char *pend = bufs[0], *out = bufs[1];
static int pend_n;
static unsigned dropped;             /* bytes that found the buffer full */
static SceUID wake = -1;
static volatile int threaded;        /* the writer runs; 0: every line is written at once */

/* What is pending, to the file (file_lock held). try_only: a crash's report,
 * which may come from a thread that held buf_lock: then nothing waits. */
static void write_pending(int try_only)
{
	if (try_only ? sceKernelTryLockLwMutex(&buf_lock, 1) < 0 : sceKernelLockLwMutex(&buf_lock, 1, NULL) < 0)
		return;
	char *b = pend;
	int n = pend_n;
	unsigned d = dropped;
	pend = out;
	out = b;
	pend_n = 0;
	dropped = 0;
	sceKernelUnlockLwMutex(&buf_lock, 1);
	if (n > 0)
		sceIoWrite(log_fd, b, n);
	if (d) {
		char m[80];
		int k = snprintf(m, sizeof(m), "log: %u bytes dropped, buffer full\n", d);
		sceIoWrite(log_fd, m, k);
	}
}

static int log_writer(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	while (threaded) {
		SceUInt timeout = WRITE_EVERY_US;
		sceKernelWaitSema(wake, 1, &timeout);
		sceKernelLockLwMutex(&file_lock, 1, NULL);
		if (threaded)
			write_pending(0);
		sceKernelUnlockLwMutex(&file_lock, 1);
	}
	return sceKernelExitDeleteThread(0);
}

void log_init(void)
{
	sceIoMkdir("ux0:data", 0777);
	sceIoMkdir(DATA_DIR, 0777);
	/* removed first: Vita3K ignores SCE_O_TRUNC and would keep old text at the end */
	sceIoRemove(DATA_DIR "/log.txt");
	log_fd = sceIoOpen(DATA_DIR "/log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (log_fd < 0)
		return;
	sceKernelCreateLwMutex(&buf_lock, "log_buf", 0, 0, NULL);
	sceKernelCreateLwMutex(&file_lock, "log_file", 0, 0, NULL);
	wake = sceKernelCreateSema("log_wake", 0, 0, 1, NULL);
	/* below the game's threads (it mostly waits for the card), on the cores
	 * away from the PS2 game (core 0) */
	SceUID th = sceKernelCreateThread("log_writer", log_writer, 0x70, 0x2000, 0,
	                                  SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
	if (wake < 0 || th < 0)
		return;   /* every line written at once, as before */
	threaded = 1;
	if (sceKernelStartThread(th, 0, NULL) < 0)
		threaded = 0;
}

void log_sync(void)
{
	if (!threaded)
		return;
	threaded = 0;   /* new lines go straight to the file */
	/* the writer may be writing a batch: it is waited for, up to 1 s (a crash
	 * may come with file_lock held by the thread that crashed: the pending
	 * lines are then left out) */
	for (int i = 0; i < 1000; i++) {
		if (sceKernelTryLockLwMutex(&file_lock, 1) >= 0) {
			write_pending(1);
			sceKernelUnlockLwMutex(&file_lock, 1);
			break;
		}
		sceKernelDelayThread(1000);
	}
	sceKernelSignalSema(wake, 1);   /* the writer ends */
}

void tlog_raw(const char *text, int len)
{
	if (len <= 0)
		return;
	if (log_fd >= 0) {
		if (threaded) {
			int half = 0;
			sceKernelLockLwMutex(&buf_lock, 1, NULL);
			if (pend_n + len <= LOG_BUF) {
				memcpy(pend + pend_n, text, len);
				pend_n += len;
				half = pend_n > LOG_BUF / 2;
			} else {
				dropped += (unsigned)len;
			}
			sceKernelUnlockLwMutex(&buf_lock, 1);
			if (half)
				sceKernelSignalSema(wake, 1);
		} else {
			sceIoWrite(log_fd, text, len);
		}
	}
	sceClibPrintf("%.*s", len, text);
}

void tlogv(const char *fmt, va_list ap)
{
	char buf[1024];
	int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(buf) - 2)
		n = sizeof(buf) - 2;
	buf[n++] = '\n';
	tlog_raw(buf, n);
}

void tlog(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	tlogv(fmt, ap);
	va_end(ap);
}
