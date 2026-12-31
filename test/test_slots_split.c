/* Host tests for 4 saved pool slots, legacy pool settings migration, scheme stripping, and Split Pool mode. */
#include "config_store.h"
#include "pool_failover.h"
#include "pool_split.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_defaults_and_slots(void)
{
    b30_config_t cfg;
    config_store_defaults(&cfg);
    assert(cfg.pool_mode == B30_POOL_MODE_SINGLE);
    assert(cfg.primary_slot == 0);
    assert(cfg.backup_slot == -1);
    assert(cfg.split_pct_a == 50);
    assert(strcmp(cfg.slots[0].host, "public-pool.io") == 0);
    assert(cfg.slots[0].port == 21496);
    assert(cfg.slots[0].protocol == B30_PROTO_V1);
    assert(cfg.slots[0].wallet[0] == '\0');
    assert(!cfg.slots[0].tls_skip_verify);
    assert(!cfg.slots[0].sv2_allow_nokey);
    assert(cfg.slots[0].sv2_pubkey[0] == '\0');
    for (int i = 1; i < B30_POOL_SLOTS; i++) {
        assert(cfg.slots[i].host[0] == '\0');
        assert(cfg.slots[i].port == 0);
        assert(cfg.slots[i].wallet[0] == '\0');
        assert(!config_store_slot_configured(&cfg.slots[i]));
    }
    assert(!config_store_backup_active(&cfg));
    printf("  ok  defaults & empty slots 2-4\n");
}

static void test_legacy_migration(void)
{
    b30_config_t cfg;
    config_store_defaults(&cfg);
    snprintf(cfg.pool_host, sizeof(cfg.pool_host), "solo.example.org");
    cfg.pool_port = 3333;
    snprintf(cfg.wallet, sizeof(cfg.wallet), "bc1qprimary.b30");
    snprintf(cfg.pool_pass, sizeof(cfg.pool_pass), "x");
    cfg.backup_enabled = true;
    snprintf(cfg.backup_host, sizeof(cfg.backup_host), "backup.example.org");
    cfg.backup_port = 4444;
    snprintf(cfg.backup_wallet, sizeof(cfg.backup_wallet), "bc1qbackup.b30");
    snprintf(cfg.backup_pass, sizeof(cfg.backup_pass), "pwd");

    config_store_migrate_legacy(&cfg);
    config_store_clamp(&cfg);

    assert(cfg.pool_mode == B30_POOL_MODE_SINGLE);
    assert(cfg.primary_slot == 0);
    assert(cfg.backup_slot == 1);
    assert(strcmp(cfg.slots[0].host, "solo.example.org") == 0);
    assert(cfg.slots[0].port == 3333);
    assert(strcmp(cfg.slots[0].wallet, "bc1qprimary.b30") == 0);
    assert(strcmp(cfg.slots[1].host, "backup.example.org") == 0);
    assert(cfg.slots[1].port == 4444);
    assert(strcmp(cfg.slots[1].wallet, "bc1qbackup.b30") == 0);
    assert(strcmp(cfg.slots[1].pass, "pwd") == 0);
    assert(config_store_backup_active(&cfg));
    assert(cfg.backup_enabled);
    printf("  ok  legacy pool settings -> 4-slot migration\n");
}

static void test_scheme_stripping(void)
{
    char h[128], s[32];

    snprintf(h, sizeof(h), "stratum+tcp://pool.example.com/");
    assert(config_store_strip_scheme(h, sizeof(h), s, sizeof(s)));
    assert(strcmp(h, "pool.example.com") == 0);
    assert(strcmp(s, "stratum+tcp://") == 0);

    snprintf(h, sizeof(h), "STRATUM+SSL://tls.example.com");
    assert(config_store_strip_scheme(h, sizeof(h), s, sizeof(s)));
    assert(strcmp(h, "tls.example.com") == 0);
    assert(strcmp(s, "stratum+ssl://") == 0);

    snprintf(h, sizeof(h), "stratum2+tcp://sv2.example.com");
    assert(config_store_strip_scheme(h, sizeof(h), s, sizeof(s)));
    assert(strcmp(h, "sv2.example.com") == 0);
    assert(strcmp(s, "stratum2+tcp://") == 0);

    snprintf(h, sizeof(h), "plain.example.com");
    assert(!config_store_strip_scheme(h, sizeof(h), s, sizeof(s)));
    assert(strcmp(h, "plain.example.com") == 0);
    printf("  ok  scheme prefix stripping\n");
}

static void test_split_weights_and_shares(void)
{
    const uint8_t weights[] = { 5, 25, 50, 70, 95 };
    for (size_t wi = 0; wi < sizeof(weights) / sizeof(weights[0]); wi++) {
        pool_split_t s;
        ps_init(&s, true, true, false, weights[wi]);
        ps_connected(&s, PS_LEG_A);
        ps_connected(&s, PS_LEG_B);
        assert(!ps_backup_needed(&s));
        assert(ps_effective_pct(&s, PS_LEG_A) == weights[wi]);
        assert(ps_effective_pct(&s, PS_LEG_B) == (uint8_t)(100 - weights[wi]));
        assert(ps_effective_pct(&s, PS_LEG_BACKUP) == 0);

        int count_a = 0, count_b = 0;
        for (int i = 0; i < 100; i++) {
            int pick = ps_pick_next(&s);
            if (pick == PS_LEG_A) count_a++;
            else if (pick == PS_LEG_B) count_b++;
            else assert(0);
        }
        assert(count_a == weights[wi]);
        assert(count_b == 100 - weights[wi]);
    }

    pool_split_t s;
    ps_init(&s, true, true, true, 60);
    ps_connected(&s, PS_LEG_A);
    ps_connected(&s, PS_LEG_B);
    ps_record_share(&s, PS_LEG_A, true);
    ps_record_share(&s, PS_LEG_A, true);
    ps_record_share(&s, PS_LEG_A, false);
    ps_record_share(&s, PS_LEG_B, true);
    assert(s.accepted[PS_LEG_A] == 2 && s.rejected[PS_LEG_A] == 1);
    assert(s.accepted[PS_LEG_B] == 1 && s.rejected[PS_LEG_B] == 0);
    printf("  ok  split pool weighted scheduling (5/95..95/5) & per-leg share counters\n");
}

static void test_split_failover_without_and_with_backup(void)
{
    /* 1. Without backup: A drops -> 100% to B; A recovers -> 70/30 */
    pool_split_t s;
    ps_init(&s, true, true, false, 70);
    ps_connected(&s, PS_LEG_A);
    ps_connected(&s, PS_LEG_B);

    uint32_t d1 = ps_failed(&s, PS_LEG_A, PF_FAIL_DROP, NULL);
    assert(d1 == 3000);
    assert(!s.outage);
    assert(s.failover_count == 1);
    assert(ps_effective_pct(&s, PS_LEG_A) == 0);
    assert(ps_effective_pct(&s, PS_LEG_B) == 100);
    for (int i = 0; i < 20; i++) assert(ps_pick_next(&s) == PS_LEG_B);

    ps_connected(&s, PS_LEG_A);
    assert(ps_effective_pct(&s, PS_LEG_A) == 70);
    assert(ps_effective_pct(&s, PS_LEG_B) == 30);

    /* 2. With backup: standby while A & B up; A drops -> backup takes A's 70% */
    ps_init(&s, true, true, true, 70);
    ps_connected(&s, PS_LEG_A);
    ps_connected(&s, PS_LEG_B);
    assert(!ps_backup_needed(&s));

    ps_failed(&s, PS_LEG_A, PF_FAIL_NO_WORK, NULL);
    assert(ps_backup_needed(&s));
    /* Before backup connects, B absorbs 100% */
    assert(ps_effective_pct(&s, PS_LEG_B) == 100);
    ps_connected(&s, PS_LEG_BACKUP);
    assert(ps_effective_pct(&s, PS_LEG_BACKUP) == 70);
    assert(ps_effective_pct(&s, PS_LEG_B) == 30);

    int bk_cnt = 0, b_cnt = 0;
    for (int i = 0; i < 100; i++) {
        int p = ps_pick_next(&s);
        if (p == PS_LEG_BACKUP) bk_cnt++;
        else if (p == PS_LEG_B) b_cnt++;
        else assert(0);
    }
    assert(bk_cnt == 70 && b_cnt == 30);

    /* B also drops -> backup takes 100% */
    ps_failed(&s, PS_LEG_B, PF_FAIL_DROP, NULL);
    assert(ps_effective_pct(&s, PS_LEG_BACKUP) == 100);
    assert(ps_pick_next(&s) == PS_LEG_BACKUP);

    /* All 3 down -> outage, backoff 3s -> 5s -> 10s -> 20s -> 40s -> 60s */
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, "refused") == 3000);
    assert(s.outage);
    assert(ps_pick_next(&s) == -1);
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, NULL) == 5000);
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, NULL) == 10000);
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, NULL) == 20000);
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, NULL) == 40000);
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, NULL) == 60000);
    assert(ps_failed(&s, PS_LEG_BACKUP, PF_FAIL_CONNECT, NULL) == 60000);
    printf("  ok  split failover (no backup, with backup, full outage backoff)\n");
}

int main(void)
{
    printf("Running Costean B30 slot & split pool host tests...\n");
    test_defaults_and_slots();
    test_legacy_migration();
    test_scheme_stripping();
    test_split_weights_and_shares();
    test_split_failover_without_and_with_backup();
    printf("ALL SLOT & SPLIT POOL TESTS PASSED!\n");
    return 0;
}
