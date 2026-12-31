/* Costean OS B30: Block Found celebration, lifetime count and dismiss. */
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "block_core.h"

void block_found_init(void);
/* Called from the nonce path for V1, TLS and V2. Counts a real block. */
void block_found_note(double share_diff, double network_diff, const char *pool, const char *protocol);
/* Test screen only. Never counts as a block. seconds is clamped to 5..120.
 * Returns false while a real block is pending, so the real block stays pinned. */
bool block_found_test(int seconds);
/* Clears the banner and celebration. Does not touch power, voltage, frequency or fans. */
void block_found_dismiss(void);

bool block_found_banner(void);
uint32_t block_found_lifetime(void);
void block_found_last(double *diff, double *net, int64_t *epoch, char *pool, size_t cap);

/* LCD side: true while the celebration should be drawn. */
bool block_found_screen_due(int64_t now_us, bool *test, double *diff, double *net, int64_t *epoch, char *pool, size_t cap);
