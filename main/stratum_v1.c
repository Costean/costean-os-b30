#include "stratum_v1.h"
#include "block_found.h"
#include "discord_alerts.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool stratum_hex_to_bytes(const char *hex, uint8_t *out, size_t out_len)
{
    if (!hex || !out) return false;
    if (strlen(hex) < out_len * 2) return false;
    for (size_t i = 0; i < out_len; i++) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

void stratum_bytes_to_hex(const uint8_t *in, size_t len, char *out_hex)
{
    static const char lut[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out_hex[i * 2] = lut[in[i] >> 4];
        out_hex[i * 2 + 1] = lut[in[i] & 0x0F];
    }
    out_hex[len * 2] = '\0';
}

double stratum_hash_difficulty(const uint8_t hash32[32])
{
    double h = 0.0;
    for (int i = 31; i >= 0; i--) {
        h = h * 256.0 + (double)hash32[i];
    }
    if (h <= 0.0) return 0.0;
    const double diff1 = 26959535291011309493156476344723991336010898738574164086137773096960.0;
    return diff1 / h;
}

#ifndef COSTEAN_HOST_TEST
#include "stratum_v2_client.h"
#include "esp_log.h"
#include "event_log.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "cJSON.h"
#include "mbedtls/sha256.h"
#include "bm1373_chain.h"
#include "esp_timer.h"
#include "nvs.h"
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <stdlib.h>
#include <limits.h>
#include "net_diag.h"

static const char *TAG = "stratum";

#define SPLIT_SLICE_MS 10000LL

typedef struct {
    uint8_t asic_job_id;
    uint8_t leg;
    uint8_t protocol;
    char stratum_job_id[64];
    char extranonce2_hex[24];
    uint32_t sv2_job_id;
    bool sv2_extended;
    uint8_t sv2_extranonce[32];
    uint8_t sv2_extranonce_len;
    uint32_t version;
    uint32_t ntime;
    uint32_t nbits;
    uint8_t prev_hash[32];
    uint8_t merkle_root[32];
    bool valid;
    uint32_t session;
} active_job_t;

typedef struct {
    int8_t slot_index;
    char label[32];
    char host[128];
    uint16_t port;
    uint8_t protocol;        /* B30_PROTO_V1, B30_PROTO_V1_TLS, B30_PROTO_V2 */
    bool tls_skip_verify;
    char sv2_pubkey[64];
    bool sv2_allow_nokey;
    char user[128];
    char pass[64];
} pool_ep_t;

typedef struct {
    uint8_t pool_mode;       /* SINGLE or SPLIT */
    uint8_t split_pct_a;
    pool_ep_t ep[3];         /* Single: [0]=Primary,[1]=Backup; Split: [0]=A,[1]=B,[2]=Backup */
    bool enabled[3];
} pool_set_t;

/* V1 / V1+TLS transport abstraction */
typedef struct {
    bool is_tls;
    int sock;
    esp_tls_t *tls;
    int8_t leg;              /* leg index for traffic counters, -1 = not counted */
} v1_conn_t;

typedef struct {
    char buf[4096];
    size_t len;
    bool discard;
} line_reader_t;

/* Per-leg live session state */
typedef struct {
    int leg;
    SemaphoreHandle_t io_mtx;
    v1_conn_t v1;
    sv2_session_t sv2;
    bool open;
    bool subscribed;
    bool authorized;
    bool working;
    bool send_failed;
    bool have_failed;
    pf_fail_t failure;
    char fail_detail[64];
    uint32_t session_id;
    double pool_diff;
    char extranonce1[32];
    int extranonce2_size;
    uint32_t extranonce2_ctr;
    uint32_t version_mask;
    uint32_t msg_id;
    uint32_t pending_shares[32];
    uint8_t pending_chip[32];   /* chain * 3 + chip + 1 of the chip that found each pending share */
    int64_t last_work_ms;

    /* Latest ready job from this leg (for split-mode weighted re-dispatch) */
    bool latest_valid;
    bm1373_job_t latest_hw;
    active_job_t latest_aj;
} pool_leg_t;

static pool_set_t s_poolset;
static pool_set_t s_pending_set;
static stratum_job_cb_t s_job_cb = NULL;
static stratum_stats_t s_stats;
static active_job_t s_jobs[16];
static uint8_t s_next_job_id = 1;
static pool_leg_t s_legs[3];
static volatile bool s_reconnect_req = false;
static uint32_t s_generation = 0;
static uint32_t s_session_seq = 0;
static bool s_started = false;
static bool s_best_dirty = false;
static double s_best_saved = 0.0;
static int64_t s_best_save_ms = 0;
static int64_t s_last_hw_ms = 0;
static int64_t s_last_split_dispatch_ms = 0;
static bm1373_job_t s_last_hw;
static bool s_last_hw_valid = false;
static SemaphoreHandle_t s_lock = NULL;
static SemaphoreHandle_t s_dispatch = NULL;

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)
#define BEST_NVS_NS   "costean_b30"
#define BEST_NVS_KEY  "best_diff"
#define BEST_SAVE_MS  (15 * 60 * 1000LL)

static int64_t now_ms(void) { return esp_timer_get_time() / 1000LL; }
static int64_t unix_now(void) { time_t t = time(NULL); return t > 1700000000 ? (int64_t)t : 0; }

static void sha256d(const uint8_t *in, size_t len, uint8_t out[32])
{
    uint8_t tmp[32];
    mbedtls_sha256(in, len, tmp, 0);
    mbedtls_sha256(tmp, 32, out, 0);
}

static void best_alltime_load(void)
{
    nvs_handle_t h;
    if (nvs_open(BEST_NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    double v = 0.0;
    size_t sz = sizeof(v);
    if (nvs_get_blob(h, BEST_NVS_KEY, &v, &sz) == ESP_OK && sz == sizeof(v) && isfinite(v) && v > 0.0) {
        s_stats.best_diff_alltime = v;
        s_best_saved = v;
    }
    nvs_close(h);
}

void stratum_v1_persist_best(void)
{
    if (!s_started) return;
    LOCK();
    double v = s_stats.best_diff_alltime;
    bool need = s_best_dirty && v > s_best_saved;
    UNLOCK();
    if (!need) return;
    nvs_handle_t h;
    if (nvs_open(BEST_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, BEST_NVS_KEY, &v, sizeof(v)) == ESP_OK && nvs_commit(h) == ESP_OK) {
        LOCK();
        s_best_saved = v;
        if (s_stats.best_diff_alltime <= v) s_best_dirty = false;
        s_best_save_ms = now_ms();
        UNLOCK();
    }
    nvs_close(h);
}

static void ep_from_slot(pool_ep_t *ep, int8_t slot_idx, const b30_pool_slot_t *s)
{
    memset(ep, 0, sizeof(*ep));
    ep->slot_index = slot_idx;
    if (!s) return;
    snprintf(ep->label, sizeof(ep->label), "%s", s->label);
    snprintf(ep->host, sizeof(ep->host), "%s", s->host);
    ep->port = s->port;
    ep->protocol = s->protocol;
    ep->tls_skip_verify = s->tls_skip_verify;
    snprintf(ep->sv2_pubkey, sizeof(ep->sv2_pubkey), "%s", s->sv2_pubkey);
    ep->sv2_allow_nokey = s->sv2_allow_nokey;
    snprintf(ep->user, sizeof(ep->user), "%s", s->wallet);
    snprintf(ep->pass, sizeof(ep->pass), "%s", s->pass[0] ? s->pass : "x");
}

static void extract_pools(const b30_config_t *cfg, pool_set_t *out)
{
    memset(out, 0, sizeof(*out));
    out->pool_mode = cfg->pool_mode;
    out->split_pct_a = cfg->split_pct_a;
    if (cfg->pool_mode == B30_POOL_MODE_SPLIT) {
        int a = (cfg->split_slot_a >= 0 && cfg->split_slot_a < B30_POOL_SLOTS) ? cfg->split_slot_a : 0;
        ep_from_slot(&out->ep[0], (int8_t)a, &cfg->slots[a]);
        out->enabled[0] = config_store_slot_configured(&cfg->slots[a]);

        if (cfg->split_slot_b >= 0 && cfg->split_slot_b < B30_POOL_SLOTS && cfg->split_slot_b != a) {
            ep_from_slot(&out->ep[1], cfg->split_slot_b, &cfg->slots[cfg->split_slot_b]);
            out->enabled[1] = config_store_slot_configured(&cfg->slots[cfg->split_slot_b]);
        } else {
            out->ep[1].slot_index = -1;
            out->enabled[1] = false;
        }

        if (config_store_backup_active(cfg)) {
            ep_from_slot(&out->ep[2], cfg->backup_slot, &cfg->slots[cfg->backup_slot]);
            out->enabled[2] = true;
        } else {
            out->ep[2].slot_index = -1;
            out->enabled[2] = false;
        }
    } else {
        int p = (cfg->primary_slot >= 0 && cfg->primary_slot < B30_POOL_SLOTS) ? cfg->primary_slot : 0;
        ep_from_slot(&out->ep[0], (int8_t)p, &cfg->slots[p]);
        out->enabled[0] = config_store_slot_configured(&cfg->slots[p]);

        if (config_store_backup_active(cfg)) {
            ep_from_slot(&out->ep[1], cfg->backup_slot, &cfg->slots[cfg->backup_slot]);
            out->enabled[1] = true;
        } else {
            out->ep[1].slot_index = -1;
            out->enabled[1] = false;
        }
        out->ep[2].slot_index = -1;
        out->enabled[2] = false;
    }
}

static bool same_pools(const pool_set_t *a, const pool_set_t *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static void publish_pools_locked(void)
{
    s_stats.pool_mode = s_poolset.pool_mode;
    s_stats.split_pct_a = s_poolset.split_pct_a;
    for (int i = 0; i < 3; i++) {
        stratum_pool_info_t *pi = &s_stats.pools[i];
        const pool_ep_t *ep = &s_poolset.ep[i];
        pi->slot_index = ep->slot_index;
        snprintf(pi->label, sizeof(pi->label), "%s", ep->label);
        snprintf(pi->host, sizeof(pi->host), "%s", ep->host);
        snprintf(pi->worker, sizeof(pi->worker), "%s", ep->user);
        pi->port = ep->port;
        pi->protocol = ep->protocol;
        pi->tls_skip_verify = ep->tls_skip_verify;
        pi->sv2_has_key = (ep->sv2_pubkey[0] != '\0');
        pi->sv2_allow_nokey = ep->sv2_allow_nokey;
        pi->diff = s_legs[i].pool_diff;
        if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
            pi->state = s_stats.split.state[i];
            pi->accepted = s_stats.split.accepted[i];
            pi->rejected = s_stats.split.rejected[i];
            pi->effective_pct = ps_effective_pct(&s_stats.split, i);
            snprintf(pi->error, sizeof(pi->error), "%s", s_stats.split.errors[i]);
        } else {
            if (i < 2) {
                pi->state = s_stats.fo.state[i];
                pi->accepted = s_stats.fo.accepted[i];
                pi->rejected = s_stats.fo.rejected[i];
                pi->effective_pct = (s_stats.fo.active == i && s_stats.fo.state[i] == PF_ST_CONNECTED) ? 100 : 0;
                snprintf(pi->error, sizeof(pi->error), "%s", s_stats.fo.errors[i]);
            } else {
                pi->state = PF_ST_DISABLED;
                pi->accepted = 0;
                pi->rejected = 0;
                pi->effective_pct = 0;
                pi->error[0] = '\0';
            }
        }
    }
    if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
        s_stats.connected = (s_stats.split.state[0] == PF_ST_CONNECTED ||
                             s_stats.split.state[1] == PF_ST_CONNECTED ||
                             s_stats.split.state[2] == PF_ST_CONNECTED);
        s_stats.authorized = s_stats.connected;
        int lead = (s_stats.split.state[0] == PF_ST_CONNECTED) ? 0 :
                   (s_stats.split.state[1] == PF_ST_CONNECTED) ? 1 : 2;
        s_stats.pool_diff = s_legs[lead].pool_diff > 0.0 ? s_legs[lead].pool_diff : 1024.0;
    }
}

static void dispatch_hw_job(const bm1373_job_t *hw, const active_job_t *aj)
{
    xSemaphoreTake(s_dispatch, portMAX_DELAY);
    LOCK();
    bm1373_job_t out_hw = *hw;
    active_job_t out_aj = *aj;
    uint8_t jid = s_next_job_id;
    s_next_job_id = (uint8_t)((s_next_job_id + 1) & 0x0F);
    if (s_next_job_id == 0) s_next_job_id = 1;
    out_hw.job_id = jid;
    out_aj.asic_job_id = jid;
    out_aj.valid = true;
    s_jobs[jid & 0x0F] = out_aj;
    s_last_hw = out_hw;
    s_last_hw_valid = true;
    s_last_hw_ms = now_ms();
    s_stats.retaining_job = false;
    UNLOCK();
    if (s_job_cb) s_job_cb(&out_hw);
    xSemaphoreGive(s_dispatch);
}

static void discard_last_job(void)
{
    xSemaphoreTake(s_dispatch, portMAX_DELAY);
    LOCK();
    s_last_hw_valid = false;
    s_stats.retaining_job = false;
    memset(s_jobs, 0, sizeof(s_jobs));
    for (int i = 0; i < 3; i++) s_legs[i].latest_valid = false;
    UNLOCK();
    xSemaphoreGive(s_dispatch);
}

void stratum_v1_tick(void)
{
    if (!s_started) return;
    int64_t t = now_ms();

    /* Persist best_diff_alltime periodically */
    bool need_save = false;
    LOCK();
    if (s_best_dirty && s_stats.best_diff_alltime > s_best_saved &&
        (s_best_save_ms == 0 || t - s_best_save_ms >= BEST_SAVE_MS)) {
        need_save = true;
    }
    UNLOCK();
    if (need_save) stratum_v1_persist_best();

    /* Split-mode weighted work slice dispatcher (every SPLIT_SLICE_MS) */
    if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT &&
        (t - s_last_split_dispatch_ms) >= SPLIT_SLICE_MS) {
        bm1373_job_t hw;
        active_job_t aj;
        bool have = false;
        LOCK();
        int chosen = ps_pick_next(&s_stats.split);
        if (chosen >= 0 && s_legs[chosen].latest_valid) {
            hw = s_legs[chosen].latest_hw;
            aj = s_legs[chosen].latest_aj;
            have = true;
            s_last_split_dispatch_ms = t;
        }
        publish_pools_locked();
        UNLOCK();
        if (have) {
            dispatch_hw_job(&hw, &aj);
        }
    }

    /* Retain last job during brief outage (never cut ASIC power on pool loss) */
    LOCK();
    bool retain = !s_stats.connected && s_last_hw_valid &&
                  (t - s_last_hw_ms) < PF_RETAIN_JOB_S * 1000LL;
    s_stats.retaining_job = retain;
    UNLOCK();
}

/* ==================== V1 & V1+TLS Transport ==================== */

static void v1_conn_init(v1_conn_t *c)
{
    c->is_tls = false;
    c->sock = -1;
    c->tls = NULL;
    c->leg = -1;
}

static bool v1_conn_is_open(const v1_conn_t *c)
{
    return c->is_tls ? (c->tls != NULL) : (c->sock >= 0);
}

static void v1_conn_close(v1_conn_t *c)
{
    if (c->tls) {
        esp_tls_conn_destroy(c->tls);
        c->tls = NULL;
    }
    if (c->sock >= 0) {
        close(c->sock);
        c->sock = -1;
    }
    c->is_tls = false;
}

static bool v1_conn_open_tcp(const char *host, uint16_t port, bool (*cancelled)(void *), void *cctx,
                             int *sock_out, char *err_buf, size_t err_cap)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    char pstr[8];
    snprintf(pstr, sizeof(pstr), "%u", (unsigned)port);
    if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res) {
        snprintf(err_buf, err_cap, "DNS lookup failed");
        return false;
    }
    int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock < 0) {
        freeaddrinfo(res);
        snprintf(err_buf, err_cap, "socket error");
        return false;
    }
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(sock, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);

    if (rc < 0 && errno != EINPROGRESS) {
        close(sock);
        snprintf(err_buf, err_cap, "connection refused");
        return false;
    }
    if (rc != 0) {
        int64_t end = now_ms() + PF_CONNECT_TIMEOUT_S * 1000LL;
        while (now_ms() < end) {
            if (cancelled && cancelled(cctx)) { close(sock); return false; }
            fd_set wr;
            FD_ZERO(&wr);
            FD_SET(sock, &wr);
            struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
            int sel = select(sock + 1, NULL, &wr, NULL, &tv);
            if (sel > 0) {
                int so_err = 0;
                socklen_t sl = sizeof(so_err);
                getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &sl);
                if (so_err == 0) break;
                close(sock);
                snprintf(err_buf, err_cap, "connection refused");
                return false;
            }
            if (sel < 0 && errno != EINTR) {
                close(sock);
                snprintf(err_buf, err_cap, "connect error");
                return false;
            }
        }
        if (now_ms() >= end) {
            close(sock);
            snprintf(err_buf, err_cap, "connect timed out");
            return false;
        }
    }
    *sock_out = sock;
    return true;
}

static bool v1_conn_open(v1_conn_t *c, const pool_ep_t *ep, bool (*cancelled)(void *), void *cctx,
                         char *err_buf, size_t err_cap)
{
    v1_conn_init(c);
    if (ep->protocol == B30_PROTO_V1_TLS) {
        esp_tls_cfg_t cfg = { 0 };
        cfg.timeout_ms = PF_CONNECT_TIMEOUT_S * 1000;
        if (!ep->tls_skip_verify) {
            cfg.crt_bundle_attach = esp_crt_bundle_attach;
        } else {
            cfg.skip_common_name = true;
            ESP_LOGW(TAG, "TLS certificate verification disabled for %s:%u", ep->host, ep->port);
        }
        esp_tls_t *tls = esp_tls_init();
        if (!tls) {
            snprintf(err_buf, err_cap, "TLS alloc failed");
            return false;
        }
        int ret = esp_tls_conn_new_sync(ep->host, (int)strlen(ep->host), (int)ep->port, &cfg, tls);
        if (ret != 1) {
            int esp_err = 0, flags = 0;
            esp_tls_error_handle_t eh = NULL;
            if (esp_tls_get_error_handle(tls, &eh) == ESP_OK && eh) {
                esp_tls_get_and_clear_last_error(eh, &esp_err, &flags);
            }
            esp_tls_conn_destroy(tls);
            snprintf(err_buf, err_cap, ep->tls_skip_verify ? "TLS connect failed" : "TLS handshake / cert verify failed");
            return false;
        }
        c->is_tls = true;
        c->tls = tls;
        return true;
    }

    int sock = -1;
    if (!v1_conn_open_tcp(ep->host, ep->port, cancelled, cctx, &sock, err_buf, err_cap)) {
        return false;
    }
    c->is_tls = false;
    c->sock = sock;
    return true;
}

static bool v1_conn_send_all(v1_conn_t *c, const char *data)
{
    if (!v1_conn_is_open(c)) return false;
    size_t len = strlen(data);
    size_t sent = 0;
    int64_t end = now_ms() + 3000LL;
    if (c->leg >= 0) net_diag_count_tx(c->leg, len, true);
    while (sent < len) {
        if (c->is_tls) {
            ssize_t w = esp_tls_conn_write(c->tls, data + sent, len - sent);
            if (w > 0) { sent += (size_t)w; continue; }
            if (w == ESP_TLS_ERR_SSL_WANT_WRITE || w == ESP_TLS_ERR_SSL_WANT_READ) {
                if (now_ms() >= end) return false;
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            return false;
        } else {
            int w = send(c->sock, data + sent, len - sent, 0);
            if (w > 0) { sent += (size_t)w; continue; }
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                if (now_ms() >= end) return false;
                fd_set wr;
                FD_ZERO(&wr);
                FD_SET(c->sock, &wr);
                struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
                select(c->sock + 1, NULL, &wr, NULL, &tv);
                continue;
            }
            return false;
        }
    }
    return true;
}

/* Poll up to timeout_ms for bytes. Returns >0 bytes read, 0 on timeout, -1 on EOF/error. */
static int v1_conn_recv_poll(v1_conn_t *c, char *buf, size_t cap, int timeout_ms)
{
    if (!v1_conn_is_open(c)) return -1;
    if (c->is_tls) {
        if (esp_tls_get_bytes_avail(c->tls) == 0) {
            int fd = -1;
            if (esp_tls_get_conn_sockfd(c->tls, &fd) != ESP_OK || fd < 0) return -1;
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(fd, &rd);
            struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
            int sel = select(fd + 1, &rd, NULL, NULL, &tv);
            if (sel == 0) return 0;
            if (sel < 0) return (errno == EINTR) ? 0 : -1;
        }
        ssize_t r = esp_tls_conn_read(c->tls, buf, cap);
        if (r > 0) {
            if (c->leg >= 0) net_diag_count_rx(c->leg, (size_t)r, false);
            return (int)r;
        }
        if (r == ESP_TLS_ERR_SSL_WANT_READ || r == ESP_TLS_ERR_SSL_WANT_WRITE) return 0;
        return -1;
    } else {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(c->sock, &rd);
        struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
        int sel = select(c->sock + 1, &rd, NULL, NULL, &tv);
        if (sel == 0) return 0;
        if (sel < 0) return (errno == EINTR) ? 0 : -1;
        int got = recv(c->sock, buf, cap, MSG_DONTWAIT);
        if (got > 0) {
            if (c->leg >= 0) net_diag_count_rx(c->leg, (size_t)got, false);
            return got;
        }
        if (got == 0) return -1;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
        return -1;
    }
}

static bool send_json(v1_conn_t *c, cJSON *root)
{
    if (!root) return false;
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return false;
    bool ok = false;
    size_t n = strlen(txt);
    char *line = malloc(n + 2);
    if (line) {
        memcpy(line, txt, n);
        line[n] = '\n';
        line[n + 1] = '\0';
        ok = v1_conn_send_all(c, line);
        free(line);
    }
    cJSON_free(txt);
    return ok;
}

static cJSON *make_request(uint32_t id, const char *method, cJSON **params)
{
    cJSON *root = cJSON_CreateObject();
    *params = NULL;
    if (!root) return NULL;
    cJSON_AddNumberToObject(root, "id", id);
    cJSON_AddStringToObject(root, "method", method);
    *params = cJSON_AddArrayToObject(root, "params");
    if (!*params) { cJSON_Delete(root); return NULL; }
    return root;
}

static bool send_v1_handshake(v1_conn_t *c, const pool_ep_t *ep, bool probe)
{
    char agent[64];
    snprintf(agent, sizeof(agent), "%s/%s", COSTEAN_FW_NAME, COSTEAN_FW_VERSION);
    cJSON *p;
    cJSON *r = make_request(1, "mining.subscribe", &p);
    if (p) cJSON_AddItemToArray(p, cJSON_CreateString(agent));
    if (!send_json(c, r)) return false;

    if (!probe) {
        if (!v1_conn_send_all(c, "{\"id\":2,\"method\":\"mining.configure\",\"params\":[[\"version-rolling\"],{\"version-rolling.mask\":\"1fffe000\",\"version-rolling.min-bit-count\":2}]}\n"))
            return false;
    }
    r = make_request(3, "mining.authorize", &p);
    if (p) {
        cJSON_AddItemToArray(p, cJSON_CreateString(ep->user));
        cJSON_AddItemToArray(p, cJSON_CreateString(ep->pass));
    }
    return send_json(c, r);
}

static bool no_error(cJSON *root)
{
    cJSON *e = cJSON_GetObjectItem(root, "error");
    return !e || cJSON_IsNull(e);
}

static bool parse_subscribe(cJSON *res, const char **en1, int *en2_sz)
{
    if (!cJSON_IsArray(res) || cJSON_GetArraySize(res) < 3) return false;
    cJSON *j1 = cJSON_GetArrayItem(res, 1);
    cJSON *j2 = cJSON_GetArrayItem(res, 2);
    if (!cJSON_IsString(j1) || !cJSON_IsNumber(j2)) return false;
    int n = j2->valueint;
    if (n < 1 || n > 8 || strlen(j1->valuestring) >= 32) return false;
    *en1 = j1->valuestring;
    *en2_sz = n;
    return true;
}

static bool valid_notify(cJSON *params)
{
    if (!cJSON_IsArray(params) || cJSON_GetArraySize(params) < 8) return false;
    const int str_idx[] = { 0, 1, 2, 3, 5, 6, 7 };
    for (size_t i = 0; i < sizeof(str_idx) / sizeof(str_idx[0]); i++) {
        if (!cJSON_IsString(cJSON_GetArrayItem(params, str_idx[i]))) return false;
    }
    if (!cJSON_IsArray(cJSON_GetArrayItem(params, 4))) return false;
    return strlen(cJSON_GetArrayItem(params, 1)->valuestring) == 64;
}

static void feed_lines(line_reader_t *r, const char *chunk, size_t n,
                       bool (*cb)(const char *, void *), void *arg)
{
    for (size_t i = 0; i < n; i++) {
        char ch = chunk[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (!r->discard && r->len > 0) {
                r->buf[r->len] = '\0';
                if (!cb(r->buf, arg)) { r->len = 0; r->discard = false; return; }
            }
            r->len = 0;
            r->discard = false;
        } else if (!r->discard) {
            if (r->len + 1 < sizeof(r->buf)) r->buf[r->len++] = ch;
            else r->discard = true;
        }
    }
}

static void mark_leg_working(pool_leg_t *L)
{
    int64_t t = now_ms();
    L->last_work_ms = t;
    L->working = true;
    LOCK();
    if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
        ps_connected(&s_stats.split, L->leg);
    } else {
        pf_working(&s_stats.fo, t);
        s_stats.connected = true;
        s_stats.authorized = true;
    }
    publish_pools_locked();
    UNLOCK();
}

static void record_share_result(pool_leg_t *L, bool accepted)
{
    LOCK();
    if (accepted) {
        s_stats.shares_accepted++;
        s_stats.last_share_us = esp_timer_get_time();
        s_stats.last_share_unix = unix_now();
        if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
            ps_record_share(&s_stats.split, L->leg, true);
        } else if (L->leg < 2) {
            s_stats.fo.accepted[L->leg]++;
        }
    } else {
        s_stats.shares_rejected++;
        if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
            ps_record_share(&s_stats.split, L->leg, false);
        } else if (L->leg < 2) {
            s_stats.fo.rejected[L->leg]++;
        }
    }
    uint32_t total_ok = (uint32_t)s_stats.shares_accepted;
    char host_copy[sizeof(s_poolset.ep[0].host)];
    snprintf(host_copy, sizeof(host_copy), "%s", s_poolset.ep[L->leg].host);
    publish_pools_locked();
    UNLOCK();
    if (accepted) ESP_LOGI(TAG, "Share accepted by %s (total %lu)", host_copy, (unsigned long)total_ok);
    else ESP_LOGW(TAG, "Share rejected by %s", host_copy);
}

static void handle_v1_notify(pool_leg_t *L, cJSON *params)
{
    if (!valid_notify(params)) return;
    const char *job_id = cJSON_GetArrayItem(params, 0)->valuestring;
    const char *prevhash_hex = cJSON_GetArrayItem(params, 1)->valuestring;
    const char *cb1_hex = cJSON_GetArrayItem(params, 2)->valuestring;
    const char *cb2_hex = cJSON_GetArrayItem(params, 3)->valuestring;
    cJSON *merkle_arr = cJSON_GetArrayItem(params, 4);
    const char *ver_hex = cJSON_GetArrayItem(params, 5)->valuestring;
    const char *nbits_hex = cJSON_GetArrayItem(params, 6)->valuestring;
    const char *ntime_hex = cJSON_GetArrayItem(params, 7)->valuestring;

    uint32_t ver = (uint32_t)strtoul(ver_hex, NULL, 16);
    uint32_t nbits = (uint32_t)strtoul(nbits_hex, NULL, 16);
    uint32_t ntime = (uint32_t)strtoul(ntime_hex, NULL, 16);

    uint8_t prev_raw[32];
    if (!stratum_hex_to_bytes(prevhash_hex, prev_raw, 32)) return;
    uint8_t prev_le[32];
    for (int i = 0; i < 8; i++) {
        prev_le[i * 4 + 0] = prev_raw[i * 4 + 3];
        prev_le[i * 4 + 1] = prev_raw[i * 4 + 2];
        prev_le[i * 4 + 2] = prev_raw[i * 4 + 1];
        prev_le[i * 4 + 3] = prev_raw[i * 4 + 0];
    }

    int en2_sz = L->extranonce2_size > 0 ? L->extranonce2_size : 4;
    if (en2_sz > 8) en2_sz = 8;
    uint8_t en2_bytes[8] = {0};
    uint32_t ctr = ++L->extranonce2_ctr;
    for (int i = 0; i < en2_sz && i < 4; i++) en2_bytes[i] = (uint8_t)(ctr >> (i * 8));
    char en2_hex[24];
    stratum_bytes_to_hex(en2_bytes, (size_t)en2_sz, en2_hex);

    size_t cb1_len = strlen(cb1_hex) / 2;
    size_t en1_len = strlen(L->extranonce1) / 2;
    size_t cb2_len = strlen(cb2_hex) / 2;
    size_t cb_total = cb1_len + en1_len + (size_t)en2_sz + cb2_len;
    uint8_t *cb = malloc(cb_total > 0 ? cb_total : 1);
    if (!cb) return;
    bool ok = stratum_hex_to_bytes(cb1_hex, cb, cb1_len) &&
              stratum_hex_to_bytes(L->extranonce1, cb + cb1_len, en1_len) &&
              stratum_hex_to_bytes(cb2_hex, cb + cb1_len + en1_len + (size_t)en2_sz, cb2_len);
    memcpy(cb + cb1_len + en1_len, en2_bytes, (size_t)en2_sz);
    if (!ok) { free(cb); return; }

    uint8_t merkle[32];
    sha256d(cb, cb_total, merkle);
    free(cb);

    int branches = cJSON_GetArraySize(merkle_arr);
    for (int i = 0; i < branches; i++) {
        cJSON *b = cJSON_GetArrayItem(merkle_arr, i);
        if (!cJSON_IsString(b)) continue;
        uint8_t br[32];
        if (!stratum_hex_to_bytes(b->valuestring, br, 32)) continue;
        uint8_t pair[64];
        memcpy(pair, merkle, 32);
        memcpy(pair + 32, br, 32);
        sha256d(pair, 64, merkle);
    }

    bm1373_job_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.version = ver;
    hw.nbits = nbits;
    hw.ntime = ntime;
    memcpy(hw.prev_block_hash, prev_le, 32);
    memcpy(hw.merkle_root, merkle, 32);

    active_job_t aj;
    memset(&aj, 0, sizeof(aj));
    aj.leg = (uint8_t)L->leg;
    aj.protocol = s_poolset.ep[L->leg].protocol;
    snprintf(aj.stratum_job_id, sizeof(aj.stratum_job_id), "%s", job_id);
    snprintf(aj.extranonce2_hex, sizeof(aj.extranonce2_hex), "%s", en2_hex);
    aj.version = ver;
    aj.ntime = ntime;
    aj.nbits = nbits;
    memcpy(aj.prev_hash, prev_le, 32);
    memcpy(aj.merkle_root, merkle, 32);
    aj.session = L->session_id;

    LOCK();
    L->latest_hw = hw;
    L->latest_aj = aj;
    L->latest_valid = true;
    s_stats.jobs_received++;
    bool dispatch_now = (s_poolset.pool_mode == B30_POOL_MODE_SINGLE) || !s_last_hw_valid;
    UNLOCK();

    mark_leg_working(L);
    if (dispatch_now) {
        dispatch_hw_job(&hw, &aj);
    }
}

static const char *ev_leg_name(const pool_leg_t *L, bool is_split);
static const char *ev_proto_name(uint8_t p);
static bool v1_active_line(const char *line, void *arg)
{
    pool_leg_t *L = (pool_leg_t *)arg;
    net_diag_count_rx(L->leg, 0, true);
    cJSON *root = cJSON_Parse(line);
    if (!root) return true;
    cJSON *method = cJSON_GetObjectItem(root, "method");
    cJSON *id = cJSON_GetObjectItem(root, "id");
    cJSON *res = cJSON_GetObjectItem(root, "result");

    if (cJSON_IsString(method)) {
        if (strcmp(method->valuestring, "mining.set_difficulty") == 0) {
            cJSON *p = cJSON_GetObjectItem(root, "params");
            if (cJSON_IsArray(p) && cJSON_GetArraySize(p) >= 1) {
                double d = cJSON_GetArrayItem(p, 0)->valuedouble;
                if (d > 0.0) {
                    LOCK();
                    L->pool_diff = d;
                    if (s_poolset.pool_mode == B30_POOL_MODE_SINGLE) s_stats.pool_diff = d;
                    publish_pools_locked();
                    UNLOCK();
                }
            }
        } else if (strcmp(method->valuestring, "mining.notify") == 0) {
            handle_v1_notify(L, cJSON_GetObjectItem(root, "params"));
        } else if (strcmp(method->valuestring, "mining.set_version_mask") == 0) {
            cJSON *p = cJSON_GetObjectItem(root, "params");
            if (cJSON_IsArray(p) && cJSON_GetArraySize(p) >= 1 && cJSON_IsString(cJSON_GetArrayItem(p, 0))) {
                L->version_mask = (uint32_t)strtoul(cJSON_GetArrayItem(p, 0)->valuestring, NULL, 16);
            }
        }
    } else if (cJSON_IsNumber(id)) {
        uint32_t rid = (uint32_t)id->valueint;
        if (rid == 1) {
            const char *en1 = NULL;
            int en2 = 4;
            if (no_error(root) && parse_subscribe(res, &en1, &en2)) {
                snprintf(L->extranonce1, sizeof(L->extranonce1), "%s", en1);
                L->extranonce2_size = en2;
                L->subscribed = true;
            } else {
                L->have_failed = true;
                L->failure = PF_FAIL_HANDSHAKE;
                snprintf(L->fail_detail, sizeof(L->fail_detail), "subscribe failed");
            }
        } else if (rid == 3) {
            if (no_error(root) && cJSON_IsTrue(res)) {
                if (!L->authorized) {
                    const pool_ep_t *lep = &s_poolset.ep[L->leg];
                    event_log_record(EV_INFO, EV_CAT_POOL, "%s pool authorized: %s:%u (%s)",
                                     ev_leg_name(L, s_poolset.pool_mode == B30_POOL_MODE_SPLIT), lep->host, lep->port,
                                     ev_proto_name(lep->protocol));
                }
                L->authorized = true;
                LOCK();
                if (s_poolset.pool_mode == B30_POOL_MODE_SINGLE) {
                    pf_authorized(&s_stats.fo);
                    s_stats.authorized = true;
                }
                publish_pools_locked();
                UNLOCK();
            } else {
                L->have_failed = true;
                L->failure = PF_FAIL_AUTH;
                snprintf(L->fail_detail, sizeof(L->fail_detail), "authorization rejected");
            }
        } else if (rid >= 10) {
            bool found = false;
            uint8_t found_chip = 0;
            LOCK();
            for (int i = 0; i < 32; i++) {
                if (L->pending_shares[i] == rid) {
                    L->pending_shares[i] = 0;
                    found = true;
                    found_chip = L->pending_chip[i];
                    L->pending_chip[i] = 0;
                    break;
                }
            }
            UNLOCK();
            net_diag_lat_reply(L->leg, rid);
            if (found) {
                bool acc = no_error(root) && cJSON_IsTrue(res);
                bm1373_chain_note_share_result(found_chip, acc);
                record_share_result(L, acc);
            }
        }
    }
    cJSON_Delete(root);
    return !L->have_failed;
}

static void on_sv2_job(const sv2_ready_job_t *rj, void *ctx)
{
    pool_leg_t *L = (pool_leg_t *)ctx;
    bm1373_job_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.version = rj->version;
    hw.nbits = rj->nbits;
    hw.ntime = rj->ntime;
    memcpy(hw.prev_block_hash, rj->prev_hash, 32);
    memcpy(hw.merkle_root, rj->merkle_root, 32);

    active_job_t aj;
    memset(&aj, 0, sizeof(aj));
    aj.leg = (uint8_t)L->leg;
    aj.protocol = B30_PROTO_V2;
    aj.sv2_job_id = rj->sv2_job_id;
    aj.sv2_extended = rj->is_extended;
    aj.sv2_extranonce_len = rj->extranonce_len;
    if (rj->extranonce_len > 0) memcpy(aj.sv2_extranonce, rj->extranonce, rj->extranonce_len);
    aj.version = rj->version;
    aj.ntime = rj->ntime;
    aj.nbits = rj->nbits;
    memcpy(aj.prev_hash, rj->prev_hash, 32);
    memcpy(aj.merkle_root, rj->merkle_root, 32);
    aj.session = L->session_id;

    LOCK();
    L->latest_hw = hw;
    L->latest_aj = aj;
    L->latest_valid = true;
    s_stats.jobs_received++;
    bool dispatch_now = (s_poolset.pool_mode == B30_POOL_MODE_SINGLE) || !s_last_hw_valid;
    UNLOCK();

    mark_leg_working(L);
    if (dispatch_now) {
        dispatch_hw_job(&hw, &aj);
    }
}

static void on_sv2_share(bool accepted, uint32_t count, uint32_t seq, const char *err_msg, void *ctx)
{
    pool_leg_t *L = (pool_leg_t *)ctx;
    net_diag_lat_sv2_result(L->leg, accepted, seq);
    if (!accepted && err_msg) {
        ESP_LOGW(TAG, "SV2 share rejected on %s: %s", s_poolset.ep[L->leg].host, err_msg);
    }
    for (uint32_t i = 0; i < count; i++) {
        record_share_result(L, accepted);
    }
}

static void on_sv2_diff(double diff, void *ctx)
{
    pool_leg_t *L = (pool_leg_t *)ctx;
    LOCK();
    L->pool_diff = diff;
    if (s_poolset.pool_mode == B30_POOL_MODE_SINGLE) s_stats.pool_diff = diff;
    publish_pools_locked();
    UNLOCK();
}

static bool single_should_stop(void)
{
    return s_reconnect_req || s_stats.fo.return_pending;
}

static bool split_should_stop(int leg)
{
    if (s_reconnect_req || s_poolset.pool_mode != B30_POOL_MODE_SPLIT) return true;
    if (leg == PS_LEG_BACKUP && !ps_backup_needed(&s_stats.split)) return true;
    return false;
}

/* Run one session (V1, V1+TLS, or V2) on leg L until error, disconnect, or stop condition. */
static const char *ev_proto_name(uint8_t p)
{
    if (p == B30_PROTO_V1_TLS) return "V1+TLS";
    if (p == B30_PROTO_V2) return "V2";
    return "V1";
}

static const char *ev_leg_name(const pool_leg_t *L, bool is_split)
{
    if (is_split) {
        if (L->leg == PS_LEG_A) return "Split A";
        if (L->leg == PS_LEG_BACKUP) return "Split backup";
        return "Split B";
    }
    return L->leg == PF_BACKUP ? "Backup" : "Primary";
}

/* Run one session (V1, V1+TLS, or V2) on leg L until error, disconnect, or stop condition. */
static bool run_leg_session(pool_leg_t *L, const pool_ep_t *ep, bool is_split)
{
    L->subscribed = false;
    L->authorized = false;
    L->working = false;
    L->send_failed = false;
    L->have_failed = false;
    L->failure = PF_FAIL_DROP;
    L->fail_detail[0] = '\0';
    L->pool_diff = 1024.0;
    L->msg_id = 10;
    memset(L->pending_shares, 0, sizeof(L->pending_shares));
    memset(L->pending_chip, 0, sizeof(L->pending_chip));
    net_diag_lat_reset(L->leg);

    LOCK();
    L->session_id = ++s_session_seq;
    UNLOCK();

    int64_t started = now_ms();
    L->last_work_ms = started;

    if (ep->protocol == B30_PROTO_V2) {
        sv2_session_t sess;
        if (!sv2_session_open(&sess, ep->host, ep->port, ep->user,
                              ep->sv2_pubkey, ep->sv2_allow_nokey,
                              L->fail_detail, sizeof(L->fail_detail))) {
            L->have_failed = true;
            L->failure = PF_FAIL_CONNECT;
            bool hs = strstr(L->fail_detail, "handshake") || strstr(L->fail_detail, "SetupConnection") ||
                      strstr(L->fail_detail, "channel") || strstr(L->fail_detail, "authority");
            event_log_record(EV_WARN, EV_CAT_POOL, "%s pool %s:%u (V2): %s%s",
                             ev_leg_name(L, is_split), ep->host, ep->port,
                             hs ? "handshake failed: " : "", L->fail_detail);
            return false;
        }
        xSemaphoreTake(L->io_mtx, portMAX_DELAY);
        L->sv2 = sess;
        L->sv2.leg = (int8_t)L->leg;
        L->open = true;
        L->subscribed = true;
        L->authorized = true;
        L->pool_diff = sess.pool_diff;
        xSemaphoreGive(L->io_mtx);

        LOCK();
        if (!is_split) {
            pf_authorized(&s_stats.fo);
            s_stats.connected = true;
            s_stats.authorized = true;
            s_stats.pool_diff = sess.pool_diff;
        }
        publish_pools_locked();
        UNLOCK();
        event_log_record(EV_INFO, EV_CAT_POOL, "%s pool connected: %s:%u (V2, Noise NX%s), diff %.0f",
                         ev_leg_name(L, is_split), ep->host, ep->port,
                         ep->sv2_pubkey[0] ? ", authority verified" : ", no authority key", sess.pool_diff);

        while (!L->have_failed) {
            if (is_split ? split_should_stop(L->leg) : single_should_stop()) break;
            int64_t t = now_ms();
            if (L->send_failed) { L->have_failed = true; L->failure = PF_FAIL_DROP; break; }
            if (t - L->last_work_ms >= PF_WORK_TIMEOUT_S * 1000LL) {
                L->have_failed = true; L->failure = PF_FAIL_NO_WORK; break;
            }
            int rc = sv2_session_poll(&L->sv2, 250, on_sv2_job, on_sv2_share, on_sv2_diff, L);
            if (rc < 0) {
                L->have_failed = true; L->failure = PF_FAIL_DROP; break;
            }
        }

        xSemaphoreTake(L->io_mtx, portMAX_DELAY);
        L->open = false;
        sv2_session_close(&L->sv2);
        xSemaphoreGive(L->io_mtx);
        return true;
    }

    /* Stratum V1 or V1+TLS */
    v1_conn_t conn;
    if (!v1_conn_open(&conn, ep, NULL, NULL, L->fail_detail, sizeof(L->fail_detail))) {
        L->have_failed = true;
        L->failure = PF_FAIL_CONNECT;
        event_log_record(EV_WARN, EV_CAT_POOL, "%s pool %s:%u (%s): %s",
                         ev_leg_name(L, is_split), ep->host, ep->port, ev_proto_name(ep->protocol),
                         L->fail_detail[0] ? L->fail_detail : "connection failed");
        return false;
    }
    xSemaphoreTake(L->io_mtx, portMAX_DELAY);
    L->v1 = conn;
    L->v1.leg = (int8_t)L->leg;
    L->open = true;
    xSemaphoreGive(L->io_mtx);

    if (!send_v1_handshake(&L->v1, ep, false)) {
        L->have_failed = true;
        L->failure = PF_FAIL_DROP;
    }

    line_reader_t *reader = calloc(1, sizeof(line_reader_t));
    if (!reader) {
        L->have_failed = true;
        L->failure = PF_FAIL_DROP;
    }

    while (!L->have_failed && reader) {
        if (is_split ? split_should_stop(L->leg) : single_should_stop()) break;
        int64_t t = now_ms();
        if (L->send_failed) { L->have_failed = true; L->failure = PF_FAIL_DROP; break; }
        if ((!L->subscribed || !L->authorized) && t - started >= PF_HANDSHAKE_TIMEOUT_S * 1000LL) {
            L->have_failed = true; L->failure = PF_FAIL_HANDSHAKE; break;
        }
        if (t - L->last_work_ms >= PF_WORK_TIMEOUT_S * 1000LL) {
            L->have_failed = true; L->failure = PF_FAIL_NO_WORK; break;
        }
        char chunk[512];
        int got = v1_conn_recv_poll(&L->v1, chunk, sizeof(chunk), 250);
        if (got > 0) {
            feed_lines(reader, chunk, (size_t)got, v1_active_line, L);
        } else if (got < 0) {
            L->have_failed = true; L->failure = PF_FAIL_DROP;
        }
    }

    if (L->have_failed && L->failure == PF_FAIL_HANDSHAKE) {
        event_log_record(EV_WARN, EV_CAT_POOL, "%s pool %s:%u (%s): Stratum handshake failed%s%s",
                         ev_leg_name(L, is_split), ep->host, ep->port, ev_proto_name(ep->protocol),
                         L->fail_detail[0] ? ": " : "", L->fail_detail);
    } else if (L->have_failed && L->failure == PF_FAIL_AUTH) {
        event_log_record(EV_WARN, EV_CAT_POOL, "%s pool %s:%u (%s): authorization rejected",
                         ev_leg_name(L, is_split), ep->host, ep->port, ev_proto_name(ep->protocol));
    }
    free(reader);
    xSemaphoreTake(L->io_mtx, portMAX_DELAY);
    L->open = false;
    v1_conn_close(&L->v1);
    xSemaphoreGive(L->io_mtx);
    return true;
}

static void apply_pending_config(void)
{
    if (!s_reconnect_req) return;
    LOCK();
    if (!s_reconnect_req) { UNLOCK(); return; }
    s_poolset = s_pending_set;
    s_reconnect_req = false;
    if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
        ps_init(&s_stats.split, s_poolset.enabled[0], s_poolset.enabled[1],
                s_poolset.enabled[2], s_poolset.split_pct_a);
    } else {
        pf_reconfigure(&s_stats.fo, s_poolset.enabled[0], s_poolset.enabled[1], now_ms());
    }
    s_generation++;
    publish_pools_locked();
    UNLOCK();
    discard_last_job();
    ESP_LOGI(TAG, "Pool configuration applied (mode=%s)",
             s_poolset.pool_mode == B30_POOL_MODE_SPLIT ? "split" : "single");
    if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
        event_log_record(EV_INFO, EV_CAT_POOL, "Pool settings applied: split mode, A %s:%u (%s) %u%%, B %s:%u (%s) %u%%",
                         s_poolset.ep[0].host, s_poolset.ep[0].port, ev_proto_name(s_poolset.ep[0].protocol), s_poolset.split_pct_a,
                         s_poolset.ep[1].host, s_poolset.ep[1].port, ev_proto_name(s_poolset.ep[1].protocol), 100 - s_poolset.split_pct_a);
    } else {
        event_log_record(EV_INFO, EV_CAT_POOL, "Pool settings applied: single mode, primary %s:%u (%s)%s",
                         s_poolset.ep[0].host, s_poolset.ep[0].port, ev_proto_name(s_poolset.ep[0].protocol),
                         s_poolset.enabled[1] ? ", backup configured" : ", no backup");
    }
}

static bool do_return_if_pending(void)
{
    if (s_reconnect_req || s_poolset.pool_mode != B30_POOL_MODE_SINGLE) return false;
    bool done = false;
    LOCK();
    if (s_stats.fo.return_pending) {
        pf_return_primary(&s_stats.fo, now_ms(), unix_now());
        s_generation++;
        publish_pools_locked();
        done = true;
    }
    UNLOCK();
    if (done) {
        ESP_LOGI(TAG, "Returned to primary pool after 3 consecutive health checks");
        event_log_record(EV_INFO, EV_CAT_FAILOVER, "Returned to primary pool after %d consecutive health checks", PF_PROBES_REQUIRED);
    }
    return done;
}

static void wait_delay(uint32_t ms)
{
    int64_t end = now_ms() + ms;
    while (now_ms() < end && !s_reconnect_req) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* Primary coordinator task: runs Single mode directly, or Leg A in Split mode. */
static void stratum_main_task(void *arg)
{
    (void)arg;
    while (1) {
        apply_pending_config();

        if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
            if (!s_poolset.enabled[PS_LEG_A]) {
                wait_delay(500);
                continue;
            }
            LOCK();
            ps_connecting(&s_stats.split, PS_LEG_A);
            pool_ep_t ep = s_poolset.ep[PS_LEG_A];
            publish_pools_locked();
            UNLOCK();

            bool connected = run_leg_session(&s_legs[PS_LEG_A], &ep, true);
            if (s_reconnect_req || s_poolset.pool_mode != B30_POOL_MODE_SPLIT) continue;
            LOCK();
            if (connected) s_stats.reconnects++;
            uint32_t delay = ps_failed(&s_stats.split, PS_LEG_A, s_legs[PS_LEG_A].failure, s_legs[PS_LEG_A].fail_detail);
            publish_pools_locked();
            UNLOCK();
            ESP_LOGW(TAG, "Split A (%s:%u) down (%s); retry in %lu s",
                     ep.host, ep.port, s_stats.split.errors[PS_LEG_A], (unsigned long)(delay / 1000U));
            if (connected) {
                event_log_record(EV_WARN, EV_CAT_FAILOVER, "Split A %s:%u disconnected (%s); its share moves to the backup or Split B; retry in %lu s",
                                     ep.host, ep.port, s_stats.split.errors[PS_LEG_A], (unsigned long)(delay / 1000U));
            }
            wait_delay(delay);
            continue;
        }

        /* Single mode (Primary + optional Backup failover) */
        do_return_if_pending();
        LOCK();
        int p = s_stats.fo.active;
        bool any = s_poolset.enabled[0] || s_poolset.enabled[1];
        pool_ep_t ep = s_poolset.ep[p];
        if (any) pf_connecting(&s_stats.fo);
        publish_pools_locked();
        UNLOCK();
        if (!any) {
            wait_delay(1000);
            continue;
        }

        bool connected = run_leg_session(&s_legs[p], &ep, false);
        LOCK();
        s_stats.connected = false;
        s_stats.authorized = false;
        UNLOCK();

        if (s_reconnect_req) continue;
        if (do_return_if_pending()) continue;
        if (!s_legs[p].have_failed) s_legs[p].failure = PF_FAIL_DROP;

        LOCK();
        if (connected) s_stats.reconnects++;
        int from = s_stats.fo.active;
        uint32_t delay = pf_failed(&s_stats.fo, s_legs[p].failure, now_ms(), unix_now());
        if (s_legs[p].fail_detail[0]) {
            snprintf(s_stats.fo.errors[from], sizeof(s_stats.fo.errors[from]), "%s", s_legs[p].fail_detail);
        }
        int to = s_stats.fo.active;
        if (from != to) s_generation++;
        publish_pools_locked();
        UNLOCK();

        ESP_LOGW(TAG, "Disconnected from %s pool %s:%u (%s); %s in %lu s",
                 pf_name(from), ep.host, ep.port, s_stats.fo.errors[from],
                 pf_name(to), (unsigned long)(delay / 1000U));
        if (from != to) {
            event_log_record(EV_WARN, EV_CAT_FAILOVER, "Failover: %s pool %s:%u failed (%s); switching to %s pool",
                             pf_name(from), ep.host, ep.port, s_stats.fo.errors[from], pf_name(to));
        } else if (connected || from == PF_BACKUP) {
            event_log_record(EV_WARN, EV_CAT_POOL, "%s pool %s:%u disconnected (%s); retry in %lu s",
                             pf_name(from), ep.host, ep.port, s_stats.fo.errors[from], (unsigned long)(delay / 1000U));
        }
        wait_delay(delay);
    }
}

/* Split-mode secondary worker task (runs Leg B or on-demand Leg Backup). */
static void split_worker_task(void *arg)
{
    int leg = (int)(intptr_t)arg;
    while (1) {
        if (s_poolset.pool_mode != B30_POOL_MODE_SPLIT || !s_poolset.enabled[leg]) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (leg == PS_LEG_BACKUP && !ps_backup_needed(&s_stats.split)) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        LOCK();
        ps_connecting(&s_stats.split, leg);
        pool_ep_t ep = s_poolset.ep[leg];
        publish_pools_locked();
        UNLOCK();

        bool connected = run_leg_session(&s_legs[leg], &ep, true);
        if (s_reconnect_req || s_poolset.pool_mode != B30_POOL_MODE_SPLIT) continue;
        if (leg == PS_LEG_BACKUP && !ps_backup_needed(&s_stats.split)) continue;

        LOCK();
        if (connected) s_stats.reconnects++;
        uint32_t delay = ps_failed(&s_stats.split, leg, s_legs[leg].failure, s_legs[leg].fail_detail);
        publish_pools_locked();
        UNLOCK();
        ESP_LOGW(TAG, "Split %s (%s:%u) down (%s); retry in %lu s",
                 ps_leg_name(leg), ep.host, ep.port, s_stats.split.errors[leg], (unsigned long)(delay / 1000U));
        if (connected && leg != PS_LEG_BACKUP) {
            event_log_record(EV_WARN, EV_CAT_FAILOVER, "Split %s %s:%u disconnected (%s); its share moves to the backup or the other split pool; retry in %lu s",
                             leg == PS_LEG_A ? "A" : "B", ep.host, ep.port, s_stats.split.errors[leg], (unsigned long)(delay / 1000U));
        } else if (connected) {
            event_log_record(EV_WARN, EV_CAT_POOL, "Split backup %s:%u disconnected (%s); retry in %lu s",
                             ep.host, ep.port, s_stats.split.errors[leg], (unsigned long)(delay / 1000U));
        }
        wait_delay(delay);
    }
}

/* ==================== Cross-Protocol Primary Probe ==================== */

typedef struct {
    bool subscribed;
    bool authorized;
    bool notify;
    bool failed;
    char error[64];
} probe_v1_ctx_t;

static bool probe_v1_line(const char *line, void *arg)
{
    probe_v1_ctx_t *c = (probe_v1_ctx_t *)arg;
    cJSON *root = cJSON_Parse(line);
    if (!root) return true;
    cJSON *method = cJSON_GetObjectItem(root, "method");
    cJSON *id = cJSON_GetObjectItem(root, "id");
    cJSON *res = cJSON_GetObjectItem(root, "result");
    if (cJSON_IsString(method)) {
        if (strcmp(method->valuestring, "mining.notify") == 0 &&
            valid_notify(cJSON_GetObjectItem(root, "params"))) c->notify = true;
    } else if (cJSON_IsNumber(id) && id->valueint == 1) {
        const char *en1; int n;
        if (no_error(root) && parse_subscribe(res, &en1, &n)) c->subscribed = true;
        else { c->failed = true; snprintf(c->error, sizeof(c->error), "primary subscribe failed"); }
    } else if (cJSON_IsNumber(id) && id->valueint == 3) {
        if (no_error(root) && cJSON_IsTrue(res)) c->authorized = true;
        else { c->failed = true; snprintf(c->error, sizeof(c->error), "authorization rejected"); }
    }
    cJSON_Delete(root);
    return !c->failed && !(c->subscribed && c->authorized && c->notify);
}

static bool probe_cancelled_cb(void *ctx)
{
    uint32_t gen = *(uint32_t *)ctx;
    return s_reconnect_req || gen != s_generation;
}

static bool probe_primary(const pool_ep_t *ep, uint32_t gen, char *err_buf, size_t err_cap)
{
    err_buf[0] = '\0';
    if (ep->protocol == B30_PROTO_V2) {
        return sv2_probe_endpoint(ep->host, ep->port, ep->user, ep->sv2_pubkey, ep->sv2_allow_nokey,
                                  probe_cancelled_cb, &gen, err_buf, err_cap);
    }

    v1_conn_t conn;
    if (!v1_conn_open(&conn, ep, probe_cancelled_cb, &gen, err_buf, err_cap)) {
        return false;
    }
    probe_v1_ctx_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.error, sizeof(c.error), "primary health check timed out");
    if (!send_v1_handshake(&conn, ep, true)) {
        v1_conn_close(&conn);
        snprintf(err_buf, err_cap, "connection lost");
        return false;
    }
    line_reader_t *reader = calloc(1, sizeof(line_reader_t));
    int64_t end = now_ms() + PF_PROBE_TIMEOUT_S * 1000LL;
    while (reader && !c.failed && !(c.subscribed && c.authorized && c.notify) &&
           now_ms() < end && !probe_cancelled_cb(&gen)) {
        char chunk[512];
        int got = v1_conn_recv_poll(&conn, chunk, sizeof(chunk), 250);
        if (got > 0) feed_lines(reader, chunk, (size_t)got, probe_v1_line, &c);
        else if (got < 0) { snprintf(c.error, sizeof(c.error), "primary closed health check"); break; }
    }
    free(reader);
    v1_conn_close(&conn);
    bool ok = !c.failed && c.subscribed && c.authorized && c.notify;
    if (!ok) snprintf(err_buf, err_cap, "%s", c.error);
    return ok;
}

static void probe_task(void *arg)
{
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (s_poolset.pool_mode != B30_POOL_MODE_SINGLE) continue;
        pool_ep_t ep;
        uint32_t gen = 0;
        bool run = false;
        LOCK();
        if (!s_reconnect_req && pf_probe_due(&s_stats.fo, now_ms())) {
            pf_probe_begin(&s_stats.fo, now_ms());
            ep = s_poolset.ep[PF_PRIMARY];
            gen = s_generation;
            run = true;
        }
        UNLOCK();
        if (!run) continue;

        char error[64];
        bool ok = probe_primary(&ep, gen, error, sizeof(error));
        bool record = false;
        int count = 0;
        LOCK();
        if (gen == s_generation && !s_reconnect_req && s_stats.fo.active == PF_BACKUP) {
            pf_probe_end(&s_stats.fo, ok, ok ? NULL : error);
            count = s_stats.fo.good_probes;
            publish_pools_locked();
            record = true;
        } else if (gen == s_generation) {
            s_stats.fo.probe_inflight = false;
        }
        UNLOCK();
        if (record) {
            if (ok) ESP_LOGI(TAG, "Primary health check OK (%d/%d)", count, PF_PROBES_REQUIRED);
            else ESP_LOGW(TAG, "Primary health check failed (%s); staying on backup", error);
            if (ok) event_log_record(EV_INFO, EV_CAT_FAILOVER, "Primary health check OK (%d/%d)", count, PF_PROBES_REQUIRED);
            else event_log_record(EV_WARN, EV_CAT_FAILOVER, "Primary health check failed (%s); staying on backup", error);
        }
    }
}

/* ==================== Public API ==================== */

esp_err_t stratum_v1_start(const b30_config_t *cfg, stratum_job_cb_t job_cb)
{
    if (s_started) return ESP_OK;
    s_lock = xSemaphoreCreateMutex();
    s_dispatch = xSemaphoreCreateMutex();
    if (!s_lock || !s_dispatch) return ESP_ERR_NO_MEM;
    for (int i = 0; i < 3; i++) {
        memset(&s_legs[i], 0, sizeof(s_legs[i]));
        s_legs[i].leg = i;
        v1_conn_init(&s_legs[i].v1);
        s_legs[i].io_mtx = xSemaphoreCreateMutex();
        s_legs[i].pool_diff = 1024.0;
        if (!s_legs[i].io_mtx) return ESP_ERR_NO_MEM;
    }

    extract_pools(cfg, &s_poolset);
    s_pending_set = s_poolset;
    s_job_cb = job_cb;
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.pool_diff = 1024.0;
    if (s_poolset.pool_mode == B30_POOL_MODE_SPLIT) {
        ps_init(&s_stats.split, s_poolset.enabled[0], s_poolset.enabled[1],
                s_poolset.enabled[2], s_poolset.split_pct_a);
    } else {
        pf_init(&s_stats.fo, s_poolset.enabled[0], s_poolset.enabled[1], now_ms());
    }
    publish_pools_locked();
    best_alltime_load();
    s_started = true;

    if (xTaskCreate(stratum_main_task, "stratum_main", 10240, NULL, 8, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    if (xTaskCreate(split_worker_task, "stratum_sp_b", 10240, (void *)(intptr_t)PS_LEG_B, 7, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    if (xTaskCreate(split_worker_task, "stratum_sp_k", 10240, (void *)(intptr_t)PS_LEG_BACKUP, 7, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    if (xTaskCreate(probe_task, "pool_probe", 8192, NULL, 6, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void stratum_v1_update_config(const b30_config_t *cfg)
{
    if (!cfg || !s_started) return;
    pool_set_t next;
    extract_pools(cfg, &next);
    LOCK();
    if (!s_reconnect_req && same_pools(&next, &s_pending_set)) {
        UNLOCK();
        return;
    }
    s_pending_set = next;
    s_reconnect_req = true;
    UNLOCK();
}

void stratum_v1_on_nonce(int chain, const bm1373_rx_frame_t *frame)
{
    if (!frame || !s_started) return;
    int chip = bm1373_nonce_chip_index(frame->nonce, B30_CHIPS_PER_CHAIN);

    active_job_t aj;
    LOCK();
    aj = s_jobs[frame->job_id & 0x0F];
    UNLOCK();
    if (!aj.valid || aj.asic_job_id != frame->job_id || aj.leg >= 3) {
        bm1373_chain_note_nonce_check(chain, chip, false, true);
        return;
    }

    uint32_t rolled_ver = (aj.version & ~0x1FFFE000U) | (((uint32_t)frame->version_bits << 13) & 0x1FFFE000U);

    uint8_t hdr[80];
    memcpy(hdr + 0,  &rolled_ver, 4);
    memcpy(hdr + 4,  aj.prev_hash, 32);
    memcpy(hdr + 36, aj.merkle_root, 32);
    memcpy(hdr + 68, &aj.ntime, 4);
    memcpy(hdr + 72, &aj.nbits, 4);
    memcpy(hdr + 76, &frame->nonce, 4);

    uint8_t hash[32];
    sha256d(hdr, 80, hash);
    double diff = stratum_hash_difficulty(hash);
    bm1373_chain_note_nonce_check(chain, chip, diff < 256.0, false);

    pool_leg_t *L = &s_legs[aj.leg];
    xSemaphoreTake(L->io_mtx, portMAX_DELAY);
    LOCK();
    if (!L->open || !L->authorized || s_reconnect_req || aj.session != L->session_id ||
        (now_ms() - s_last_hw_ms) >= PF_RETAIN_JOB_S * 1000LL) {
        UNLOCK();
        xSemaphoreGive(L->io_mtx);
        return;
    }
    if (diff > s_stats.best_diff) s_stats.best_diff = diff;
    bool new_best = diff > s_stats.best_diff_alltime && s_stats.best_diff_alltime > 0;
    if (diff > s_stats.best_diff_alltime) {
        s_stats.best_diff_alltime = diff;
        s_best_dirty = true;
    }

    uint32_t exp = (aj.nbits >> 24) & 0xFF;
    uint32_t mant = aj.nbits & 0x007FFFFF;
    double net_target = ldexp((double)mant, (int)(8 * (exp - 3)));
    double net_diff = (net_target > 0.0) ? (26959535291011309493156476344723991336010898738574164086137773096960.0 / net_target) : 1e30;
    bool block = block_core_is_candidate(diff, net_diff);
    if (block) s_stats.blocks_found++;

    bool submit = diff >= L->pool_diff;
    uint32_t id = 0;
    if (submit && aj.protocol != B30_PROTO_V2) {
        if (L->msg_id >= INT_MAX) L->msg_id = 10;
        id = L->msg_id++;
        uint32_t slot = 0;
        for (uint32_t i = 0; i < 32; i++) {
            if (L->pending_shares[i] == 0) { slot = i; break; }
            if (L->pending_shares[i] < L->pending_shares[slot]) slot = i;
        }
        L->pending_shares[slot] = id;
        L->pending_chip[slot] = (chip >= 0 && chip < B30_CHIPS_PER_CHAIN && chain >= 0 && chain < B30_CHAIN_COUNT)
                                   ? (uint8_t)(chain * B30_CHIPS_PER_CHAIN + chip + 1) : 0;
    }
    char user_copy[128];
    snprintf(user_copy, sizeof(user_copy), "%s", s_poolset.ep[aj.leg].user);
    UNLOCK();

    if (block) {
        ESP_LOGI(TAG, "*** BLOCK FOUND! diff=%.2f >= net=%.2f ***", diff, net_diff);
        char poolname[80];
        snprintf(poolname, sizeof(poolname), "%s", s_poolset.ep[aj.leg].host);
        const char *proto = aj.protocol == B30_PROTO_V2 ? "V2" : aj.protocol == B30_PROTO_V1_TLS ? "V1 TLS" : "V1";
        block_found_note(diff, net_diff, poolname, proto);
    } else if (new_best) {
        discord_alerts_notify_best(diff);
    }

    if (submit) {
        bm1373_chain_note_share_submitted(chain, chip);
        if (aj.protocol == B30_PROTO_V2) {
            net_diag_lat_submit(L->leg, L->sv2.conn.sequence_number + 1, true);
            if (!sv2_session_submit(&L->sv2, aj.sv2_job_id, frame->nonce, aj.ntime, rolled_ver,
                                    aj.sv2_extended, aj.sv2_extranonce, aj.sv2_extranonce_len)) {
                L->send_failed = true;
            }
        } else {
            uint32_t vbits_xor = rolled_ver ^ aj.version;
            char ntime[9], nonce[9], version[9];
            snprintf(ntime, sizeof(ntime), "%08lx", (unsigned long)aj.ntime);
            snprintf(nonce, sizeof(nonce), "%08lx", (unsigned long)frame->nonce);
            snprintf(version, sizeof(version), "%08lx", (unsigned long)vbits_xor);
            cJSON *params;
            cJSON *r = make_request(id, "mining.submit", &params);
            if (params) {
                const char *vals[] = { user_copy, aj.stratum_job_id, aj.extranonce2_hex, ntime, nonce, version };
                for (int i = 0; i < 6; i++) cJSON_AddItemToArray(params, cJSON_CreateString(vals[i]));
            }
            net_diag_lat_submit(L->leg, id, false);
            if (!send_json(&L->v1, r)) L->send_failed = true;
        }
    }
    xSemaphoreGive(L->io_mtx);
}

void stratum_v1_get_stats(stratum_stats_t *out)
{
    if (!out) return;
    if (!s_started) { memset(out, 0, sizeof(*out)); return; }
    LOCK();
    publish_pools_locked();
    *out = s_stats;
    UNLOCK();
}
#endif
