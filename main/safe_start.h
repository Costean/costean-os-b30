#pragma once
/* Costean OS B30: safe start manager. */
#include <stdbool.h>
#include <stdint.h>
#include "safe_start_core.h"
#include "config_store.h"
#include "web_server.h"

void safe_start_boot(b30_config_t *cfg, b30_runtime_state_t *rt);
bool safe_start_hashing_allowed(void);
const char *safe_start_reason(void);
/* Called every second from the control loop. hashing_seconds = seconds since hashing started. */
void safe_start_tick(uint32_t hashing_seconds);
/* Requests handled by the control loop (power sequencing stays on one task). */
void safe_start_request_start(void);
void safe_start_request_return(void);
/* Control loop: returns 1 if start requested, 2 if return requested, 0 otherwise. */
int safe_start_take_request(void);
void safe_start_apply_start(void);   /* save allowed=on */
void safe_start_apply_return(void);  /* save allowed=off */
bool safe_start_starting(void);
void safe_start_set_starting(bool v);
