/* Costean OS B30: Stratum V2 client over Noise NX. */
#include "stratum_v2_client.h"
#include "sv2_pubkey.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

double sv2_target_to_diff(const uint8_t target[32])
{
    /* target is 256-bit unsigned little-endian.
     * diff1 target = 0x00000000FFFF0000... (2^224 - 2^208) ~= 2.695953529e67 */
    double val = 0.0;
    for (int i = 31; i >= 0; i--) {
        val = val * 256.0 + (double)target[i];
    }
    if (val <= 0.0) return 1.0;
    static const double DIFF1_TARGET = 26959535291011309493156476344723991336010898738574164086137773096960.0;
    double d = DIFF1_TARGET / val;
    return d < 1e-6 ? 1e-6 : d;
}

bool sv2_client_validate_ep(const char *b58_pubkey, bool allow_nokey,
                            uint8_t key_out[32], bool *has_key_out,
                            char *err_buf, size_t err_cap)
{
    if (has_key_out) *has_key_out = false;
    if (b58_pubkey && b58_pubkey[0] != '\0') {
        if (!sv2_decode_authority_pubkey(b58_pubkey, key_out, err_buf, err_cap)) {
            return false;
        }
        if (has_key_out) *has_key_out = true;
        return true;
    }
    if (allow_nokey) {
        return true;
    }
    if (err_buf && err_cap > 0) {
        snprintf(err_buf, err_cap, "SV2 authority key required (or enable Connect without key)");
    }
    return false;
}

#ifndef COSTEAN_HOST_TEST
#include "net_diag.h"
#include "board_b30.h"
#include "pool_failover.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport_tcp.h"
#include "mbedtls/sha256.h"

static const char *TAG = "stratum_v2";
#define SV2_MAX_FRAME_PAYLOAD 4096

static void sha256d_buf(const uint8_t *in, size_t len, uint8_t out[32])
{
    uint8_t tmp[32];
    mbedtls_sha256(in, len, tmp, 0);
    mbedtls_sha256(tmp, 32, out, 0);
}

static void clear_ext_pending(sv2_conn_t *c)
{
    for (int i = 0; i < SV2_PENDING_JOBS_SIZE; i++) {
        if (c->ext_pending_jobs[i]) {
            sv2_ext_job_free(c->ext_pending_jobs[i]);
            c->ext_pending_jobs[i] = NULL;
        }
    }
}

static void build_ext_ready_job(sv2_session_t *s, const sv2_ext_job_t *ej,
                                uint32_t ntime, uint32_t nbits, const uint8_t prev_hash[32],
                                bool clean_jobs, sv2_ready_job_t *out)
{
    memset(out, 0, sizeof(*out));
    out->sv2_job_id = ej->job_id;
    out->version = ej->version;
    memcpy(out->prev_hash, prev_hash, 32);
    out->ntime = ntime;
    out->nbits = nbits;
    out->clean_jobs = clean_jobs;
    out->is_extended = true;

    uint8_t en_len = s->conn.extranonce_size;
    if (en_len > sizeof(out->extranonce)) en_len = sizeof(out->extranonce);
    if (en_len == 0) en_len = 4;
    out->extranonce_len = en_len;

    uint32_t ctr = ++s->ext_en_ctr;
    memset(out->extranonce, 0, en_len);
    for (uint8_t i = 0; i < en_len && i < 4; i++) {
        out->extranonce[i] = (uint8_t)(ctr >> (i * 8));
    }

    size_t cb_len = (size_t)ej->coinbase_prefix_len + (size_t)s->conn.extranonce_prefix_len +
                    (size_t)en_len + (size_t)ej->coinbase_suffix_len;
    uint8_t *cb = malloc(cb_len > 0 ? cb_len : 1);
    if (!cb) return;
    size_t pos = 0;
    if (ej->coinbase_prefix_len && ej->coinbase_prefix) {
        memcpy(cb + pos, ej->coinbase_prefix, ej->coinbase_prefix_len);
        pos += ej->coinbase_prefix_len;
    }
    if (s->conn.extranonce_prefix_len) {
        memcpy(cb + pos, s->conn.extranonce_prefix, s->conn.extranonce_prefix_len);
        pos += s->conn.extranonce_prefix_len;
    }
    memcpy(cb + pos, out->extranonce, en_len);
    pos += en_len;
    if (ej->coinbase_suffix_len && ej->coinbase_suffix) {
        memcpy(cb + pos, ej->coinbase_suffix, ej->coinbase_suffix_len);
        pos += ej->coinbase_suffix_len;
    }

    uint8_t merkle[32];
    sha256d_buf(cb, pos, merkle);
    free(cb);

    for (uint8_t i = 0; i < ej->merkle_path_count; i++) {
        uint8_t pair[64];
        memcpy(pair, merkle, 32);
        memcpy(pair + 32, ej->merkle_path[i], 32);
        sha256d_buf(pair, 64, merkle);
    }
    memcpy(out->merkle_root, merkle, 32);
}

/* Count encrypted V2 frame bytes (header, payload and authentication tags). */
static size_t sv2_wire_len(int payload_len)
{
    return 22u + (payload_len > 0 ? (size_t)payload_len + 16u : 0u);
}

static int sv2_send_counted(sv2_session_t *s, const uint8_t *frame, int flen)
{
    int rc = sv2_noise_send(s->noise, s->transport, frame, flen);
    if (rc == SV2_NOISE_OK && s->leg >= 0)
        net_diag_count_tx(s->leg, sv2_wire_len(flen - SV2_FRAME_HEADER_SIZE), true);
    return rc;
}

static bool sv2_open_channel(sv2_session_t *s, const char *user, bool extended,
                             char *err_buf, size_t err_cap)
{
    uint8_t frame[256];
    int flen = extended
        ? sv2_build_open_extended_mining_channel(frame, sizeof(frame), 1, user, 28.0e12f, 4)
        : sv2_build_open_standard_mining_channel(frame, sizeof(frame), 1, user, 28.0e12f);
    if (flen < 0 || sv2_send_counted(s, frame, flen) != SV2_NOISE_OK) {
        snprintf(err_buf, err_cap, "SV2 failed to send OpenMiningChannel");
        return false;
    }

    uint8_t hdr_raw[6];
    uint8_t *payload = malloc(SV2_MAX_FRAME_PAYLOAD);
    if (!payload) return false;
    int plen = 0;
    int rc = sv2_noise_recv_timeout(s->noise, s->transport, hdr_raw, payload,
                                    SV2_MAX_FRAME_PAYLOAD, &plen, PF_HANDSHAKE_TIMEOUT_S * 1000);
    if (rc != SV2_NOISE_OK) {
        free(payload);
        snprintf(err_buf, err_cap, "SV2 OpenMiningChannel timed out");
        return false;
    }

    sv2_frame_header_t hdr;
    sv2_parse_frame_header(hdr_raw, &hdr);
    bool ok = false;
    if (!extended && hdr.msg_type == SV2_MSG_OPEN_STANDARD_MINING_CHANNEL_SUCCESS) {
        uint32_t req_id = 0, ch_id = 0, grp_id = 0;
        uint8_t ep_len = 0;
        if (sv2_parse_open_channel_success(payload, (uint32_t)plen, &req_id, &ch_id,
                                           s->conn.target, s->conn.extranonce_prefix,
                                           &ep_len, &grp_id) == 0) {
            s->conn.channel_id = ch_id;
            s->conn.extranonce_prefix_len = ep_len;
            s->conn.channel_type = SV2_CHANNEL_STANDARD;
            s->conn.channel_opened = true;
            s->pool_diff = sv2_target_to_diff(s->conn.target);
            ok = true;
        }
    } else if (extended && hdr.msg_type == SV2_MSG_OPEN_EXTENDED_MINING_CHANNEL_SUCCESS) {
        uint32_t req_id = 0, ch_id = 0, grp_id = 0;
        uint16_t en_sz = 0;
        uint8_t ep_len = 0;
        if (sv2_parse_open_extended_channel_success(payload, (uint32_t)plen, &req_id, &ch_id,
                                                    s->conn.target, &en_sz,
                                                    s->conn.extranonce_prefix, &ep_len, &grp_id) == 0) {
            s->conn.channel_id = ch_id;
            s->conn.extranonce_prefix_len = ep_len;
            s->conn.extranonce_size = (uint8_t)(en_sz > 32 ? 32 : en_sz);
            s->conn.channel_type = SV2_CHANNEL_EXTENDED;
            s->conn.channel_opened = true;
            s->pool_diff = sv2_target_to_diff(s->conn.target);
            ok = true;
        }
    } else if (hdr.msg_type == SV2_MSG_OPEN_MINING_CHANNEL_ERROR) {
        snprintf(err_buf, err_cap, "SV2 pool rejected mining channel");
    } else {
        snprintf(err_buf, err_cap, "SV2 unexpected channel response 0x%02x", hdr.msg_type);
    }
    free(payload);
    return ok;
}

bool sv2_session_open(sv2_session_t *s, const char *host, uint16_t port,
                      const char *user, const char *b58_pubkey, bool allow_nokey,
                      char *err_buf, size_t err_cap)
{
    memset(s, 0, sizeof(*s));
    s->leg = -1;
    s->pool_diff = 1024.0;

    uint8_t auth_key[32];
    bool has_key = false;
    if (!sv2_client_validate_ep(b58_pubkey, allow_nokey, auth_key, &has_key, err_buf, err_cap)) {
        return false;
    }

    s->transport = esp_transport_tcp_init();
    if (!s->transport) {
        snprintf(err_buf, err_cap, "SV2 transport init failed");
        return false;
    }
    if (esp_transport_connect(s->transport, host, (int)port, PF_CONNECT_TIMEOUT_S * 1000) < 0) {
        snprintf(err_buf, err_cap, "SV2 TCP connect failed");
        sv2_session_close(s);
        return false;
    }

    s->noise = sv2_noise_create();
    if (!s->noise) {
        snprintf(err_buf, err_cap, "SV2 Noise context alloc failed");
        sv2_session_close(s);
        return false;
    }
    if (sv2_noise_handshake(s->noise, s->transport, has_key ? auth_key : NULL) != SV2_NOISE_OK) {
        snprintf(err_buf, err_cap, has_key ? "SV2 Noise handshake / key verify failed" : "SV2 Noise handshake failed");
        sv2_session_close(s);
        return false;
    }

    /* SetupConnection: prefer standard jobs (flag 0x01) */
    uint8_t frame[256];
    int flen = sv2_build_setup_connection(frame, sizeof(frame), host, port,
                                          COSTEAN_FW_NAME, COSTEAN_DEVICE_MODEL,
                                          COSTEAN_FW_VERSION, "b30", 0x00000001U);
    if (flen < 0 || sv2_send_counted(s, frame, flen) != SV2_NOISE_OK) {
        snprintf(err_buf, err_cap, "SV2 SetupConnection send failed");
        sv2_session_close(s);
        return false;
    }

    uint8_t hdr_raw[6];
    uint8_t payload[512];
    int plen = 0;
    if (sv2_noise_recv_timeout(s->noise, s->transport, hdr_raw, payload,
                               sizeof(payload), &plen, PF_HANDSHAKE_TIMEOUT_S * 1000) != SV2_NOISE_OK) {
        snprintf(err_buf, err_cap, "SV2 SetupConnection timed out");
        sv2_session_close(s);
        return false;
    }
    sv2_frame_header_t hdr;
    sv2_parse_frame_header(hdr_raw, &hdr);
    uint16_t used_ver = 0;
    uint32_t srv_flags = 0;
    if (hdr.msg_type != SV2_MSG_SETUP_CONNECTION_SUCCESS ||
        sv2_parse_setup_connection_success(payload, (uint32_t)plen, &used_ver, &srv_flags) != 0) {
        snprintf(err_buf, err_cap, "SV2 SetupConnection rejected");
        sv2_session_close(s);
        return false;
    }

    /* Prefer standard channel (header-only); fall back to extended if pool rejects standard. */
    if (!sv2_open_channel(s, user, false, err_buf, err_cap)) {
        ESP_LOGW(TAG, "Standard channel open failed (%s); trying extended channel", err_buf);
        if (!sv2_open_channel(s, user, true, err_buf, err_cap)) {
            sv2_session_close(s);
            return false;
        }
    }

    s->open = true;
    ESP_LOGI(TAG, "SV2 %s channel %lu opened on %s:%u (diff=%.2f, %s)",
             s->conn.channel_type == SV2_CHANNEL_EXTENDED ? "extended" : "standard",
             (unsigned long)s->conn.channel_id, host, port, s->pool_diff,
             has_key ? "authority verified" : "no authority key");
    return true;
}

int sv2_session_poll(sv2_session_t *s, int timeout_ms,
                     sv2_on_job_cb_t on_job, sv2_on_share_cb_t on_share,
                     sv2_on_diff_cb_t on_diff, void *cb_ctx)
{
    if (!s || !s->open || !s->noise || !s->transport) return -1;

    uint8_t hdr_raw[6];
    uint8_t *payload = malloc(SV2_MAX_FRAME_PAYLOAD);
    if (!payload) return -1;
    int plen = 0;
    int rc = sv2_noise_recv_timeout(s->noise, s->transport, hdr_raw, payload,
                                    SV2_MAX_FRAME_PAYLOAD, &plen, timeout_ms);
    if (rc == SV2_NOISE_TIMEOUT) {
        free(payload);
        return 0;
    }
    if (rc != SV2_NOISE_OK) {
        free(payload);
        return -1;
    }

    sv2_frame_header_t hdr;
    sv2_parse_frame_header(hdr_raw, &hdr);
    if (s->leg >= 0) net_diag_count_rx(s->leg, sv2_wire_len(plen), true);

    switch (hdr.msg_type) {
        case SV2_MSG_NEW_MINING_JOB: {
            uint32_t ch_id = 0, job_id = 0, min_ntime = 0, version = 0;
            bool has_ntime = false;
            uint8_t merkle[32];
            if (sv2_parse_new_mining_job(payload, (uint32_t)plen, &ch_id, &job_id,
                                         &has_ntime, &min_ntime, &version, merkle) == 0) {
                if (has_ntime && s->conn.has_prev_hash) {
                    sv2_ready_job_t rj;
                    memset(&rj, 0, sizeof(rj));
                    rj.sv2_job_id = job_id;
                    rj.version = version;
                    memcpy(rj.prev_hash, s->conn.prev_hash, 32);
                    memcpy(rj.merkle_root, merkle, 32);
                    rj.ntime = min_ntime;
                    rj.nbits = s->conn.prev_hash_nbits;
                    rj.clean_jobs = false;
                    if (on_job) on_job(&rj, cb_ctx);
                } else {
                    sv2_pending_job_t *pj = &s->conn.pending_jobs[job_id % SV2_PENDING_JOBS_SIZE];
                    pj->job_id = job_id;
                    pj->version = version;
                    memcpy(pj->merkle_root, merkle, 32);
                    pj->valid = true;
                }
            }
            break;
        }
        case SV2_MSG_NEW_EXTENDED_MINING_JOB: {
            uint32_t ch_id = 0;
            sv2_ext_job_t *ej = sv2_parse_new_extended_mining_job(payload, (uint32_t)plen, &ch_id);
            if (ej) {
                if (ej->ntime != 0 && s->conn.has_prev_hash) {
                    sv2_ready_job_t rj;
                    build_ext_ready_job(s, ej, ej->ntime, s->conn.prev_hash_nbits,
                                        s->conn.prev_hash, false, &rj);
                    sv2_ext_job_free(ej);
                    if (on_job) on_job(&rj, cb_ctx);
                } else {
                    int idx = (int)(ej->job_id % SV2_PENDING_JOBS_SIZE);
                    if (s->conn.ext_pending_jobs[idx]) sv2_ext_job_free(s->conn.ext_pending_jobs[idx]);
                    s->conn.ext_pending_jobs[idx] = ej;
                }
            }
            break;
        }
        case SV2_MSG_SET_NEW_PREV_HASH: {
            uint32_t ch_id = 0, job_id = 0, min_ntime = 0, nbits = 0;
            uint8_t prev_hash[32];
            if (sv2_parse_set_new_prev_hash(payload, (uint32_t)plen, &ch_id, &job_id,
                                            prev_hash, &min_ntime, &nbits) == 0) {
                memcpy(s->conn.prev_hash, prev_hash, 32);
                s->conn.prev_hash_ntime = min_ntime;
                s->conn.prev_hash_nbits = nbits;
                s->conn.has_prev_hash = true;

                sv2_pending_job_t *pj = &s->conn.pending_jobs[job_id % SV2_PENDING_JOBS_SIZE];
                if (pj->valid && pj->job_id == job_id) {
                    sv2_ready_job_t rj;
                    memset(&rj, 0, sizeof(rj));
                    rj.sv2_job_id = pj->job_id;
                    rj.version = pj->version;
                    memcpy(rj.prev_hash, prev_hash, 32);
                    memcpy(rj.merkle_root, pj->merkle_root, 32);
                    rj.ntime = min_ntime;
                    rj.nbits = nbits;
                    rj.clean_jobs = true;
                    pj->valid = false;
                    if (on_job) on_job(&rj, cb_ctx);
                } else {
                    int idx = (int)(job_id % SV2_PENDING_JOBS_SIZE);
                    sv2_ext_job_t *ej = s->conn.ext_pending_jobs[idx];
                    if (ej && ej->job_id == job_id) {
                        sv2_ready_job_t rj;
                        build_ext_ready_job(s, ej, min_ntime, nbits, prev_hash, true, &rj);
                        sv2_ext_job_free(ej);
                        s->conn.ext_pending_jobs[idx] = NULL;
                        if (on_job) on_job(&rj, cb_ctx);
                    }
                }
            }
            break;
        }
        case SV2_MSG_SET_TARGET: {
            uint32_t ch_id = 0;
            uint8_t new_target[32];
            if (sv2_parse_set_target(payload, (uint32_t)plen, &ch_id, new_target) == 0) {
                memcpy(s->conn.target, new_target, 32);
                s->pool_diff = sv2_target_to_diff(new_target);
                if (on_diff) on_diff(s->pool_diff, cb_ctx);
            }
            break;
        }
        case SV2_MSG_SUBMIT_SHARES_SUCCESS: {
            uint32_t ch_id = 0, last_seq = 0, acc = 0;
            if (sv2_parse_submit_shares_success(payload, (uint32_t)plen, &ch_id, &last_seq, &acc) == 0) {
                if (on_share) on_share(true, acc ? acc : 1, last_seq, NULL, cb_ctx);
            }
            break;
        }
        case SV2_MSG_SUBMIT_SHARES_ERROR: {
            uint32_t ch_id = 0, seq = 0;
            char code[64] = {0};
            if (sv2_parse_submit_shares_error(payload, (uint32_t)plen, &ch_id, &seq, code, sizeof(code)) == 0) {
                if (on_share) on_share(false, 1, seq, code, cb_ctx);
            }
            break;
        }
        default:
            break;
    }

    free(payload);
    return 1;
}

bool sv2_session_submit(sv2_session_t *s, uint32_t sv2_job_id, uint32_t nonce,
                        uint32_t ntime, uint32_t version,
                        bool is_extended, const uint8_t *extranonce, uint8_t extranonce_len)
{
    if (!s || !s->open || !s->noise || !s->transport) return false;
    uint8_t frame[128];
    uint32_t seq = ++s->conn.sequence_number;
    int flen = is_extended
        ? sv2_build_submit_shares_extended(frame, sizeof(frame), s->conn.channel_id, seq,
                                           sv2_job_id, nonce, ntime, version, extranonce, extranonce_len)
        : sv2_build_submit_shares_standard(frame, sizeof(frame), s->conn.channel_id, seq,
                                           sv2_job_id, nonce, ntime, version);
    if (flen < 0) return false;
    return sv2_send_counted(s, frame, flen) == SV2_NOISE_OK;
}

void sv2_session_close(sv2_session_t *s)
{
    if (!s) return;
    clear_ext_pending(&s->conn);
    if (s->noise) {
        sv2_noise_destroy(s->noise);
        s->noise = NULL;
    }
    if (s->transport) {
        esp_transport_close(s->transport);
        esp_transport_destroy(s->transport);
        s->transport = NULL;
    }
    s->open = false;
}

static void probe_job_cb(const sv2_ready_job_t *job, void *ctx)
{
    (void)job;
    *(bool *)ctx = true;
}

bool sv2_probe_endpoint(const char *host, uint16_t port, const char *user,
                        const char *b58_pubkey, bool allow_nokey,
                        bool (*cancelled_cb)(void *), void *cancel_ctx,
                        char *err_buf, size_t err_cap)
{
    sv2_session_t sess;
    if (!sv2_session_open(&sess, host, port, user, b58_pubkey, allow_nokey, err_buf, err_cap)) {
        return false;
    }
    bool got_work = false;
    int64_t end_ms = esp_timer_get_time() / 1000 + PF_PROBE_TIMEOUT_S * 1000LL;
    while (!got_work && (esp_timer_get_time() / 1000) < end_ms) {
        if (cancelled_cb && cancelled_cb(cancel_ctx)) break;
        int rc = sv2_session_poll(&sess, 250, probe_job_cb, NULL, NULL, &got_work);
        if (rc < 0) {
            snprintf(err_buf, err_cap, "SV2 health check connection closed");
            break;
        }
    }
    sv2_session_close(&sess);
    if (!got_work && err_buf[0] == '\0') {
        snprintf(err_buf, err_cap, "SV2 health check timed out waiting for work");
    }
    return got_work;
}
#endif
