/* Costean OS B30: pool selection and recovery policy. Pure C, monotonic milliseconds. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define PF_PRIMARY              0
#define PF_BACKUP               1
#define PF_CONNECT_TIMEOUT_S    5
#define PF_HANDSHAKE_TIMEOUT_S  15
#define PF_WORK_TIMEOUT_S       75
#define PF_PROBE_INTERVAL_S     60
#define PF_PROBE_TIMEOUT_S      10
#define PF_PROBES_REQUIRED      3
#define PF_RETRY_S              3
#define PF_STABLE_SESSION_S     60
#define PF_RETAIN_JOB_S         600
#define PF_MAX_BACKOFF_S        60

typedef enum { PF_ST_DISABLED = 0, PF_ST_PROBING, PF_ST_CONNECTED, PF_ST_DOWN } pf_state_t;
typedef enum { PF_FAIL_CONNECT = 0, PF_FAIL_AUTH, PF_FAIL_DROP, PF_FAIL_HANDSHAKE, PF_FAIL_NO_WORK } pf_fail_t;

typedef struct {
    int active;
    bool primary_enabled;
    bool backup_enabled;
    pf_state_t state[2];
    uint32_t accepted[2];
    uint32_t rejected[2];
    int failures;
    uint8_t failed_mask;
    uint32_t outage_rounds;
    bool outage;
    bool session_working;
    int64_t working_since_ms;
    int good_probes;
    bool probe_inflight;
    bool return_pending;
    int64_t next_probe_ms;
    uint32_t failover_count;
    uint32_t switch_count;
    int64_t last_switch_ms;
    int64_t last_switch_unix;
    char errors[2][64];
} pool_failover_t;

void pf_init(pool_failover_t *f, bool primary_enabled, bool backup_enabled, int64_t now_ms);
void pf_reconfigure(pool_failover_t *f, bool primary_enabled, bool backup_enabled, int64_t now_ms);
void pf_connecting(pool_failover_t *f);
void pf_authorized(pool_failover_t *f);
void pf_working(pool_failover_t *f, int64_t now_ms);
/* Record a failed session. Returns the delay before the next connection attempt. */
uint32_t pf_failed(pool_failover_t *f, pf_fail_t why, int64_t now_ms, int64_t unix_s);
bool pf_probe_due(const pool_failover_t *f, int64_t now_ms);
void pf_probe_begin(pool_failover_t *f, int64_t now_ms);
void pf_probe_end(pool_failover_t *f, bool ok, const char *error);
void pf_return_primary(pool_failover_t *f, int64_t now_ms, int64_t unix_s);
const char *pf_name(int pool);
const char *pf_state_name(pf_state_t s);
const char *pf_fail_text(pf_fail_t why);
uint32_t pf_backoff_s(uint32_t round);

/* Configuration validation */
bool pf_valid_host(const char *host);
bool pf_valid_port(double port);
bool pf_valid_credential(const char *s, size_t capacity, bool is_password);

