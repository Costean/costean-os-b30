#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pool_failover.h"

static pool_failover_t f;
static int64_t now;
static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); assert(x); } } while (0)

static void reset(bool backup)
{
    now = 1000;
    pf_init(&f, true, backup, now);
}
static uint32_t fail(pf_fail_t why)
{
    pf_connecting(&f);
    return pf_failed(&f, why, now, 1800000000 + now / 1000);
}
static void work(int seconds)
{
    pf_connecting(&f);
    pf_authorized(&f);
    pf_working(&f, now);
    for (int i = 0; i < seconds; i++) {
        now += 1000;
        pf_working(&f, now);
    }
}
static void to_backup(void)
{
    CHECK(fail(PF_FAIL_CONNECT) == 3000);
    CHECK(f.active == PF_PRIMARY);
    CHECK(fail(PF_FAIL_CONNECT) == 0);
    CHECK(f.active == PF_BACKUP);
    CHECK(f.failover_count == 1);
}
static void probe(bool ok)
{
    now = f.next_probe_ms;
    CHECK(pf_probe_due(&f, now));
    pf_probe_begin(&f, now);
    CHECK(f.state[PF_PRIMARY] == PF_ST_PROBING);
    pf_probe_end(&f, ok, ok ? NULL : "connection failed");
}

static void primary_to_backup(void)
{
    const pf_fail_t kinds[] = { PF_FAIL_CONNECT, PF_FAIL_AUTH, PF_FAIL_DROP, PF_FAIL_HANDSHAKE, PF_FAIL_NO_WORK };
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        reset(true);
        work(120);
        pf_fail_t k = kinds[i];
        uint32_t d = fail(k);
        if (k == PF_FAIL_AUTH || k == PF_FAIL_NO_WORK) {
            CHECK(f.active == PF_BACKUP && d == 0);
        } else {
            CHECK(f.active == PF_PRIMARY && d == 3000);
            CHECK(fail(k) == 0);
        }
        CHECK(f.active == PF_BACKUP);
        CHECK(f.failover_count == 1 && f.switch_count == 1);
        CHECK(f.last_switch_ms == now && f.last_switch_unix == 1800000000 + now / 1000);
        work(0);
        CHECK(f.state[PF_BACKUP] == PF_ST_CONNECTED);
        CHECK(!f.outage);
    }
    puts("  [PASS] primary failures switch to backup");
}

static void flapping(void)
{
    reset(true);
    to_backup();
    work(0);
    CHECK(!pf_probe_due(&f, now + 59999));
    CHECK(pf_probe_due(&f, now + 60000));
    for (int i = 0; i < 5; i++) {
        probe(true);
        probe(true);
        CHECK(!f.return_pending);
        pf_return_primary(&f, now, 0);
        CHECK(f.active == PF_BACKUP);
        probe(false);
        CHECK(f.good_probes == 0);
        CHECK(f.state[PF_PRIMARY] == PF_ST_DOWN);
        CHECK(f.active == PF_BACKUP);
        CHECK(f.state[PF_BACKUP] == PF_ST_CONNECTED);
    }
    CHECK(f.switch_count == 1);
    puts("  [PASS] flapping primary does not bounce off backup");
}

static void stable_return(void)
{
    reset(true);
    to_backup();
    work(5);
    probe(true);
    probe(true);
    CHECK(f.active == PF_BACKUP && !f.return_pending);
    probe(true);
    CHECK(f.return_pending);
    CHECK(f.active == PF_BACKUP);
    pf_return_primary(&f, now, 1800000123);
    CHECK(f.active == PF_PRIMARY);
    CHECK(f.switch_count == 2 && f.failover_count == 1);
    CHECK(f.last_switch_unix == 1800000123);
    CHECK(!pf_probe_due(&f, now + 600000));
    work(60);
    CHECK(fail(PF_FAIL_NO_WORK) == 0);
    CHECK(f.active == PF_BACKUP && f.failover_count == 2);
    puts("  [PASS] return to primary after three stable probes");
}

static void both_down(void)
{
    reset(true);
    to_backup();
    CHECK(fail(PF_FAIL_CONNECT) == 3000);
    uint32_t d = fail(PF_FAIL_CONNECT);
    CHECK(f.outage && d == 5000);
    CHECK(f.active == PF_PRIMARY);
    const uint32_t expected[] = { 5000, 10000, 10000, 20000, 20000, 40000, 40000, 60000, 60000, 60000 };
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        int before = f.active;
        now += d;
        d = fail(i % 2 ? PF_FAIL_HANDSHAKE : PF_FAIL_CONNECT);
        CHECK(f.active != before);
        CHECK(f.outage);
        CHECK(d == expected[i]);
        CHECK(!pf_probe_due(&f, now + 600000));
    }
    CHECK(f.failover_count == 1);
    work(60);
    CHECK(!f.outage && f.outage_rounds == 0);
    CHECK(f.state[f.active] == PF_ST_CONNECTED);

    /* A pool that sends one job and immediately drops must not reset backoff. */
    reset(true);
    to_backup();
    fail(PF_FAIL_AUTH);
    CHECK(f.outage);
    work(0);
    d = fail(PF_FAIL_DROP);
    CHECK(d == 3000);
    d = fail(PF_FAIL_DROP);
    CHECK(f.outage && d >= 5000);
    puts("  [PASS] both pools down retries with capped backoff");
}

static void backup_loss_and_config(void)
{
    reset(true);
    to_backup();
    work(120);
    CHECK(fail(PF_FAIL_DROP) == 3000);
    CHECK(fail(PF_FAIL_DROP) == 0);
    CHECK(f.active == PF_PRIMARY);
    work(60);

    reset(true);
    to_backup();
    work(10);
    f.accepted[0] = 4; f.rejected[0] = 1;
    f.accepted[1] = 7; f.rejected[1] = 2;
    pf_reconfigure(&f, true, false, now);
    CHECK(f.active == PF_PRIMARY);
    CHECK(f.state[PF_BACKUP] == PF_ST_DISABLED);
    CHECK(!pf_probe_due(&f, now + 600000));
    CHECK(f.failover_count == 1);
    CHECK(f.accepted[0] == 4 && f.rejected[0] == 1 && f.accepted[1] == 7 && f.rejected[1] == 2);

    pf_init(&f, false, true, now);
    CHECK(f.active == PF_BACKUP && f.state[PF_PRIMARY] == PF_ST_DISABLED);
    pf_init(&f, false, false, now);
    CHECK(f.state[0] == PF_ST_DISABLED && f.state[1] == PF_ST_DISABLED);
    puts("  [PASS] backup loss and configuration changes");

    reset(false);
    const uint32_t expected[] = { 5000, 10000, 20000, 40000, 60000, 60000 };
    for (unsigned i = 0; i < 6; i++) {
        CHECK(fail(PF_FAIL_CONNECT) == expected[i]);
        CHECK(f.active == PF_PRIMARY && f.failover_count == 0);
    }
    puts("  [PASS] disabled backup keeps retrying primary");
}

static void validation(void)
{
    CHECK(pf_valid_host("public-pool.io"));
    CHECK(pf_valid_host("192.0.2.10"));
    CHECK(!pf_valid_host(""));
    CHECK(!pf_valid_host("stratum+tcp://public-pool.io"));
    CHECK(!pf_valid_host("public-pool.io:21496"));
    CHECK(!pf_valid_host("bad host"));
    CHECK(!pf_valid_host("-bad.example"));
    CHECK(!pf_valid_host("bad..example"));
    CHECK(pf_valid_port(1) && pf_valid_port(65535));
    CHECK(!pf_valid_port(0) && !pf_valid_port(65536) && !pf_valid_port(1.5));
    CHECK(pf_valid_credential("wallet.worker", 128, false));
    CHECK(!pf_valid_credential("wallet worker", 128, false));
    CHECK(pf_valid_credential("quote\"password", 64, true));
    CHECK(!pf_valid_credential("line\nbreak", 64, true));
    CHECK(!pf_valid_credential("1234", 4, true));
    puts("  [PASS] pool configuration validation");
}

int main(void)
{
    primary_to_backup();
    flapping();
    stable_return();
    both_down();
    backup_loss_and_config();
    validation();
    printf("ALL FAILOVER TESTS PASSED (%u checks)\n", checks);
    return 0;
}
