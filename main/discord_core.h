/* Costean OS B30: Discord payload, webhook masking and rate limit. Pure C. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool discord_core_webhook_ok(const char *url);
void discord_core_mask(const char *url, char *out, size_t cap);
/* Builds {"content":"..."} with JSON escaping. Returns bytes written, or 0 on failure. */
size_t discord_core_payload(const char *message, char *out, size_t cap);

typedef struct {
    int64_t last_send_ms;
    int64_t min_interval_ms;
    bool sent;
} discord_rate_t;

void discord_rate_init(discord_rate_t *r, int64_t min_interval_ms);
/* Milliseconds to wait before the next send is allowed. 0 means send now. */
int64_t discord_rate_wait_ms(const discord_rate_t *r, int64_t now_ms);
void discord_rate_mark(discord_rate_t *r, int64_t now_ms);

#define DC_QLEN 8
#define DC_MSGLEN 360

typedef enum {
    DC_STATUS = 0,
    DC_BEST,
    DC_OTHER,
    DC_BLOCK
} dc_kind_t;

typedef struct {
    char text[DC_MSGLEN];
    dc_kind_t kind;
    bool test;
    int retries;
} dc_msg_t;

typedef struct dc_overflow {
    struct dc_overflow *next;
    dc_msg_t msg;
} dc_overflow_t;

/* Messages are stored oldest first. Overflow holds block alerts only when all slots are blocks. */
typedef struct {
    dc_msg_t items[DC_QLEN];
    uint8_t count;
    dc_overflow_t *overflow_head;
    dc_overflow_t *overflow_tail;
} dc_queue_t;

typedef enum {
    DC_PUSH_REJECTED = 0,
    DC_PUSH_OK,
    DC_PUSH_NEED_OVERFLOW
} dc_push_t;

/* Never returns REJECTED for a block alert. spare is consumed only for overflow. */
dc_push_t discord_queue_push(dc_queue_t *q, const dc_msg_t *m, bool front, dc_overflow_t *spare);
bool discord_queue_pop(dc_queue_t *q, dc_msg_t *out, dc_overflow_t **freed);
