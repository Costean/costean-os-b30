/* Costean OS B30: pool connection test. */
#include "pool_test.h"
#include "stratum_v2_client.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PT_TIMEOUT_MS 8000

static pool_test_result_t s_res;
static SemaphoreHandle_t s_lock = NULL;
static b30_pool_slot_t *s_job = NULL;

static int64_t now_us(void) { return esp_timer_get_time(); }

static int tcp_connect_ip(const struct sockaddr_in *sa, int timeout_ms, char *err, size_t cap)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) { snprintf(err, cap, "Could not create socket"); return -1; }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int rc = connect(fd, (const struct sockaddr *)sa, sizeof(*sa));
    if (rc < 0 && errno != EINPROGRESS) {
        snprintf(err, cap, "Connect failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    if (rc != 0) {
        fd_set wr;
        FD_ZERO(&wr);
        FD_SET(fd, &wr);
        struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
        int sel = select(fd + 1, NULL, &wr, NULL, &tv);
        if (sel <= 0) {
            snprintf(err, cap, sel == 0 ? "TCP connect timed out after %d ms" : "Connect error", timeout_ms);
            close(fd);
            return -1;
        }
        int so = 0;
        socklen_t sl = sizeof(so);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &sl);
        if (so != 0) {
            snprintf(err, cap, "TCP connect failed: %s", strerror(so));
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, fl);
    struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

static bool v1_subscribe(int fd, pool_test_result_t *r)
{
    static const char req[] = "{\"id\":1,\"method\":\"mining.subscribe\",\"params\":[\"Costean OS connection test\"]}\n";
    if (send(fd, req, sizeof(req) - 1, 0) <= 0) {
        snprintf(r->error, sizeof(r->error), "Could not send mining.subscribe");
        return false;
    }
    char *buf = calloc(1, 2048);
    if (!buf) { snprintf(r->error, sizeof(r->error), "Out of memory"); return false; }
    size_t len = 0;
    int64_t end = now_us() + PT_TIMEOUT_MS * 1000LL;
    bool ok = false;
    while (now_us() < end && len + 1 < 2048) {
        int n = recv(fd, buf + len, 2047 - len, 0);
        if (n <= 0) {
            snprintf(r->error, sizeof(r->error), n == 0 ? "Pool closed the connection before replying" : "Timed out waiting for the subscribe reply");
            break;
        }
        len += (size_t)n;
        buf[len] = '\0';
        char *nl = strchr(buf, '\n');
        if (!nl) continue;
        *nl = '\0';
        cJSON *j = cJSON_Parse(buf);
        if (!j) { snprintf(r->error, sizeof(r->error), "Pool reply is not valid Stratum JSON"); break; }
        cJSON *res = cJSON_GetObjectItem(j, "result");
        cJSON *e = cJSON_GetObjectItem(j, "error");
        if (cJSON_IsArray(res) && cJSON_GetArraySize(res) >= 2) {
            ok = true;
            snprintf(r->detail, sizeof(r->detail), "Pool answered mining.subscribe");
        } else if (e && !cJSON_IsNull(e)) {
            char *t = cJSON_PrintUnformatted(e);
            snprintf(r->error, sizeof(r->error), "Subscribe rejected: %.90s", t ? t : "error");
            free(t);
        } else {
            snprintf(r->error, sizeof(r->error), "Unexpected reply to mining.subscribe");
        }
        cJSON_Delete(j);
        break;
    }
    if (!ok && !r->error[0]) snprintf(r->error, sizeof(r->error), "Timed out waiting for the subscribe reply");
    free(buf);
    return ok;
}

static void run_test(pool_test_result_t *r, const b30_pool_slot_t *slot)
{
    int64_t t_all = now_us();
    /* 1. DNS */
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", (unsigned)slot->port);
    int64_t t0 = now_us();
    int gai = getaddrinfo(slot->host, ps, &hints, &res);
    r->dns_ms = (now_us() - t0) / 1000.0;
    if (gai != 0 || !res) {
        snprintf(r->stage, sizeof(r->stage), "dns");
        snprintf(r->error, sizeof(r->error), "DNS lookup failed for %s", slot->host);
        return;
    }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    for (struct addrinfo *p = res; p && r->resolved_count < 4; p = p->ai_next) {
        if (p->ai_family != AF_INET) continue;
        const struct sockaddr_in *in = (const struct sockaddr_in *)p->ai_addr;
        if (r->resolved_count == 0) sa = *in;
        inet_ntop(AF_INET, &in->sin_addr, r->resolved[r->resolved_count], 16);
        r->resolved_count++;
    }
    freeaddrinfo(res);
    if (!r->resolved_count) {
        snprintf(r->stage, sizeof(r->stage), "dns");
        snprintf(r->error, sizeof(r->error), "No IPv4 address for %s", slot->host);
        return;
    }

    /* 2. TCP connect */
    char err[96] = {0};
    t0 = now_us();
    int fd = tcp_connect_ip(&sa, PT_TIMEOUT_MS, err, sizeof(err));
    r->tcp_ms = (now_us() - t0) / 1000.0;
    if (fd < 0) {
        snprintf(r->stage, sizeof(r->stage), "tcp");
        snprintf(r->error, sizeof(r->error), "%s", err);
        return;
    }

    /* 3. Protocol handshake */
    bool ok = false;
    t0 = now_us();
    if (slot->protocol == B30_PROTO_V1) {
        snprintf(r->handshake_kind, sizeof(r->handshake_kind), "V1 subscribe reply");
        ok = v1_subscribe(fd, r);
        r->handshake_ms = (now_us() - t0) / 1000.0;
        close(fd);
    } else if (slot->protocol == B30_PROTO_V1_TLS) {
        close(fd);
        snprintf(r->handshake_kind, sizeof(r->handshake_kind), "TLS handshake");
        esp_tls_cfg_t cfg = { 0 };
        cfg.timeout_ms = PT_TIMEOUT_MS;
        cfg.common_name = slot->host;
        if (!slot->tls_skip_verify) cfg.crt_bundle_attach = esp_crt_bundle_attach;
        else cfg.skip_common_name = true;
        esp_tls_t *tls = esp_tls_init();
        t0 = now_us();
        int ret = tls ? esp_tls_conn_new_sync(slot->host, (int)strlen(slot->host), (int)slot->port, &cfg, tls) : -1;
        double full = (now_us() - t0) / 1000.0;
        r->handshake_ms = full > r->dns_ms + r->tcp_ms ? full - r->dns_ms - r->tcp_ms : full;
        if (ret == 1) {
            ok = true;
            snprintf(r->detail, sizeof(r->detail), slot->tls_skip_verify ? "TLS established (certificate check off)" : "TLS established, certificate verified");
        } else {
            snprintf(r->error, sizeof(r->error), slot->tls_skip_verify ? "TLS handshake failed" : "TLS handshake or certificate verification failed");
        }
        if (tls) esp_tls_conn_destroy(tls);
    } else {
        close(fd);
        snprintf(r->handshake_kind, sizeof(r->handshake_kind), "V2 Noise handshake");
        uint8_t key[32];
        bool has_key = false;
        char verr[96] = {0};
        if (!sv2_client_validate_ep(slot->sv2_pubkey, slot->sv2_allow_nokey, key, &has_key, verr, sizeof(verr))) {
            snprintf(r->error, sizeof(r->error), "%s", verr[0] ? verr : "Authority key missing or invalid");
        } else {
            sv2_session_t s;
            char serr[64] = {0};
            t0 = now_us();
            ok = sv2_session_open(&s, slot->host, slot->port, slot->wallet[0] ? slot->wallet : "costean-test",
                                  slot->sv2_pubkey, slot->sv2_allow_nokey, serr, sizeof(serr));
            double full = (now_us() - t0) / 1000.0;
            r->handshake_ms = full > r->dns_ms + r->tcp_ms ? full - r->dns_ms - r->tcp_ms : full;
            if (ok) {
                snprintf(r->detail, sizeof(r->detail), "Noise NX + SetupConnection + channel open, diff %.0f", s.pool_diff);
                sv2_session_close(&s);
            } else {
                snprintf(r->error, sizeof(r->error), "V2 handshake failed: %s", serr[0] ? serr : "unknown error");
            }
        }
    }
    if (!ok) snprintf(r->stage, sizeof(r->stage), "handshake");
    r->pass = ok;
    r->total_ms = (now_us() - t_all) / 1000.0;
}

static void test_task(void *arg)
{
    (void)arg;
    pool_test_result_t *r = calloc(1, sizeof(*r));
    if (r) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        *r = s_res;
        xSemaphoreGive(s_lock);
        r->pass = false;
        run_test(r, s_job);
        if (r->pass) r->total_ms = r->total_ms > 0 ? r->total_ms : r->dns_ms + r->tcp_ms + r->handshake_ms;
        time_t t = time(NULL);
        r->finished_unix = t > 1700000000 ? (int64_t)t : 0;
        r->running = false;
        r->done = true;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        *r = *r;
        s_res = *r;
        xSemaphoreGive(s_lock);
        free(r);
    } else {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_res.running = false;
        s_res.done = true;
        s_res.pass = false;
        snprintf(s_res.error, sizeof(s_res.error), "Out of memory");
        xSemaphoreGive(s_lock);
    }
    free(s_job);
    s_job = NULL;
    vTaskDelete(NULL);
}

bool pool_test_start(const b30_pool_slot_t *slot, int slot_index, const char *target, char *err, size_t err_cap)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) { snprintf(err, err_cap, "Out of memory"); return false; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_res.running) {
        xSemaphoreGive(s_lock);
        snprintf(err, err_cap, "A pool test is already running");
        return false;
    }
    if (!slot->host[0] || !slot->port) {
        xSemaphoreGive(s_lock);
        snprintf(err, err_cap, "This pool has no host or port");
        return false;
    }
    s_job = calloc(1, sizeof(*s_job));
    if (!s_job) {
        xSemaphoreGive(s_lock);
        snprintf(err, err_cap, "Out of memory");
        return false;
    }
    *s_job = *slot;
    uint32_t id = s_res.id + 1;
    memset(&s_res, 0, sizeof(s_res));
    s_res.id = id;
    s_res.running = true;
    s_res.slot = slot_index;
    snprintf(s_res.target, sizeof(s_res.target), "%s", target ? target : "slot");
    snprintf(s_res.label, sizeof(s_res.label), "%s", slot->label);
    snprintf(s_res.host, sizeof(s_res.host), "%s", slot->host);
    s_res.port = slot->port;
    s_res.protocol = slot->protocol;
    xSemaphoreGive(s_lock);
    if (xTaskCreate(test_task, "pool_test", 8192, NULL, 3, NULL) != pdPASS) {
        free(s_job);
        s_job = NULL;
        s_res.running = false;
        snprintf(err, err_cap, "Could not start test task");
        return false;
    }
    return true;
}

void pool_test_get(pool_test_result_t *out)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_res;
    if (s_lock) xSemaphoreGive(s_lock);
}
