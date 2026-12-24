/* Global HLE lock interface. */
#ifndef HLE_LOCK_H
#define HLE_LOCK_H

#include <stdint.h>

void hle_lock_init(void);
void hle_enter(void);
void hle_leave(void);
/* Lets the lock go completely when this thread holds it; returns the depth
 * to give back to hle_reacquire (0 when it did not hold it). */
int hle_release_all(void);
void hle_reacquire(int depth);
/* 1 when this thread holds the lock. */
int hle_held(void);

#define HLE_BLOCKING(stmt)                       \
	do {                                     \
		int hle_depth_ = hle_release_all(); \
		stmt;                            \
		hle_reacquire(hle_depth_);       \
	} while (0)

#endif
