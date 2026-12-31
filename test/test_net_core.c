/* Costean OS host tests: latency stats ring, pending shares, history ring,
 * Wi-Fi scan merge, IP validation and POSIX time-zone handling. */
#include "net_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <limits.h>

static int checks = 0;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-6)

int main(void)
{
    /* latency ring */
    nc_latency_t l;
    nc_lat_summary_t s;
    nc_lat_clear(&l);
    nc_lat_summary(&l, &s);
    CHECK(s.count == 0 && s.avg_ms == 0);
    nc_lat_add(&l, 10000);
    nc_lat_add(&l, 20000);
    nc_lat_add(&l, 15000);
    nc_lat_add(&l, -5); /* ignored */
    nc_lat_summary(&l, &s);
    CHECK(s.count == 3);
    CHECK(NEAR(s.last_ms, 15.0) && NEAR(s.min_ms, 10.0) && NEAR(s.max_ms, 20.0));
    CHECK(NEAR(s.avg_ms, 15.0));
    CHECK(NEAR(s.jitter_ms, 7.5)); /* |20-10| and |15-20| -> 7.5 */
    CHECK(nc_lat_at(&l, 0) == 10000 && nc_lat_at(&l, 2) == 15000);
    for (int i = 0; i < 60; i++) nc_lat_add(&l, (int64_t)(i + 1) * 1000);
    nc_lat_summary(&l, &s);
    CHECK(s.count == NC_LAT_CAP && l.total == 63);
    CHECK(nc_lat_at(&l, 0) == 11000 && nc_lat_at(&l, NC_LAT_CAP - 1) == 60000);
    CHECK(NEAR(s.last_ms, 60.0) && NEAR(s.min_ms, 11.0) && NEAR(s.max_ms, 60.0));

    /* pending shares */
    nc_pending_t p;
    int64_t el = 0;
    nc_pending_clear(&p);
    nc_pending_add(&p, 10, 1000000);
    nc_pending_add(&p, 11, 1500000);
    CHECK(nc_pending_take(&p, 10, 1042000, &el) && el == 42000);
    CHECK(!nc_pending_take(&p, 10, 2000000, &el));
    CHECK(!nc_pending_take(&p, 99, 2000000, &el));
    CHECK(nc_pending_take(&p, 11, 1530000, &el) && el == 30000);
    nc_pending_clear(&p);
    for (uint32_t i = 1; i <= 40; i++) nc_pending_add(&p, i, (int64_t)i * 1000); /* wraps, keeps newest */
    CHECK(!nc_pending_take(&p, 1, 100000, &el));
    CHECK(nc_pending_take(&p, 40, 45000, &el) && el == 5000);
    /* SV2 batch success: last_seq acknowledges everything up to it, one sample */
    nc_pending_clear(&p);
    nc_pending_add(&p, 1, 1000);
    nc_pending_add(&p, 2, 2000);
    nc_pending_add(&p, 3, 3000);
    nc_pending_add(&p, 4, 4000);
    CHECK(nc_pending_take_batch(&p, 3, 10000, &el) && el == 7000);
    CHECK(!nc_pending_take(&p, 1, 10000, &el) && !nc_pending_take(&p, 2, 10000, &el));
    CHECK(nc_pending_take(&p, 4, 9000, &el) && el == 5000);
    CHECK(!nc_pending_take_batch(&p, 7, 9000, &el));
    nc_pending_add(&p, 5, 5000);
    nc_pending_add(&p, 6, 6000);
    CHECK(nc_pending_take_batch(&p, 9, 8000, &el) && el == 2000); /* no exact match: newest <= last_seq */

    /* history ring */
    static nc_history_t h;
    memset(&h, 0, sizeof(h));
    for (int i = 0; i < 130; i++) {
        nc_hist_sample_t sm = { .uptime_s = (uint32_t)(i * 30), .rssi = (int8_t)(-40 - i % 50), .probe_mask = 0,
                                .lat = { (uint16_t)(20 + i), NC_NO_LAT, NC_NO_LAT } };
        nc_hist_push(&h, &sm);
    }
    CHECK(h.count == NC_HIST_CAP);
    CHECK(nc_hist_at(&h, 0)->uptime_s == 10 * 30);
    CHECK(nc_hist_at(&h, NC_HIST_CAP - 1)->uptime_s == 129 * 30);
    CHECK(nc_hist_at(&h, NC_HIST_CAP) == NULL);
    CHECK(nc_hist_at(&h, 5)->lat[1] == NC_NO_LAT);
    CHECK(nc_hist_encode_ms(-1) == NC_NO_LAT && nc_hist_encode_ms(42.4) == 42 && nc_hist_encode_ms(42.6) == 43);
    CHECK(nc_hist_encode_ms(1e9) == 60000);
    CHECK(NC_HIST_CAP * NC_HIST_INTERVAL >= 3600);

    /* signal */
    CHECK(nc_signal_quality(-30) == 100 && nc_signal_quality(-50) == 100 && nc_signal_quality(-75) == 50);
    CHECK(nc_signal_quality(-100) == 0 && nc_signal_quality(-120) == 0);
    CHECK(nc_signal_bars(-50) == 4 && nc_signal_bars(-60) == 3 && nc_signal_bars(-70) == 2 && nc_signal_bars(-80) == 1 && nc_signal_bars(-90) == 0);

    /* scan merge/sort */
    static nc_scan_t sc;
    memset(&sc, 0, sizeof(sc));
    nc_scan_add(&sc, "HomeNet", -70, 6, "WPA2", false);
    nc_scan_add(&sc, "Cafe", -55, 1, "Open", true);
    nc_scan_add(&sc, "HomeNet", -48, 11, "WPA2", false);
    nc_scan_add(&sc, "", -60, 3, "WPA3", false);
    nc_scan_add(&sc, "", -80, 9, "WPA2", false);
    nc_scan_sort(&sc);
    CHECK(sc.count == 4);
    CHECK(strcmp(sc.ap[0].ssid, "HomeNet") == 0 && sc.ap[0].rssi == -48 && sc.ap[0].count == 2 && sc.ap[0].channel == 11);
    CHECK(strcmp(sc.ap[1].ssid, "Cafe") == 0 && sc.ap[1].open);
    CHECK(sc.ap[2].hidden && sc.ap[2].rssi == -60);
    CHECK(sc.ap[3].hidden && sc.ap[3].rssi == -80);
    for (int i = 0; i < 40; i++) {
        char n[16];
        snprintf(n, sizeof(n), "net%d", i);
        nc_scan_add(&sc, n, -90 + (i % 5), 1, "WPA2", false);
    }
    CHECK(sc.count == NC_SCAN_CAP);

    /* IP validation */
    uint32_t v = 0;
    CHECK(nc_parse_ipv4("192.168.1.50", &v) && v == 0xC0A80132u);
    CHECK(nc_parse_ipv4("0.0.0.0", &v) && v == 0);
    CHECK(nc_parse_ipv4("255.255.255.255", &v) && v == 0xFFFFFFFFu);
    CHECK(!nc_parse_ipv4("256.1.1.1", &v));
    CHECK(!nc_parse_ipv4("192.0.02.1", &v));
    CHECK(!nc_parse_ipv4("192.168.1", &v));
    CHECK(!nc_parse_ipv4("192.168.1.1.1", &v));
    CHECK(!nc_parse_ipv4("192.168.1.1 ", &v));
    CHECK(!nc_parse_ipv4(" 1.2.3.4", &v));
    CHECK(!nc_parse_ipv4("1.2.3.-4", &v));
    CHECK(!nc_parse_ipv4("", &v));
    CHECK(!nc_parse_ipv4(NULL, &v));
    CHECK(!nc_parse_ipv4("1.2.3.4444", &v));
    CHECK(nc_validate_ip_cfg(true, "garbage", "", "", "") == NULL);
    CHECK(nc_validate_ip_cfg(false, "192.168.1.50", "255.255.255.0", "192.168.1.1", "1.1.1.1") == NULL);
    CHECK(nc_validate_ip_cfg(false, "192.168.1.51", "", "", "") == NULL);
    CHECK(nc_validate_ip_cfg(false, "", "255.255.255.0", "", "") != NULL);
    CHECK(nc_validate_ip_cfg(false, "192.0.2.999", "255.255.255.0", "", "") != NULL);
    CHECK(nc_validate_ip_cfg(false, "192.168.1.50", "255.0.255.0", "", "") != NULL);
    CHECK(nc_validate_ip_cfg(false, "192.168.1.50", "255.255.255.0", "192.168.4.1", "") != NULL);
    CHECK(nc_validate_ip_cfg(false, "192.168.1.50", "255.255.255.0", "gw", "") != NULL);
    CHECK(nc_validate_ip_cfg(false, "192.168.1.50", "255.255.255.0", "", "dns.local") != NULL);
    CHECK(nc_validate_ip_cfg(false, "127.0.0.1", "255.0.0.0", "", "") != NULL);
    CHECK(nc_validate_ip_cfg(false, "224.0.0.1", "255.0.0.0", "", "") != NULL);
    CHECK(nc_valid_hostname("costean-b30") && !nc_valid_hostname("-bad") && !nc_valid_hostname("a b") && !nc_valid_hostname(""));
    CHECK(nc_valid_ntp_server("pool.ntp.org") && nc_valid_ntp_server("") && nc_valid_ntp_server("192.168.1.1"));
    CHECK(!nc_valid_ntp_server("bad host") && !nc_valid_ntp_server("http://x"));

    /* time zones */
    nc_tz_t tz;
    char buf[64];
    CHECK(nc_tz_parse("EST5EDT,M3.2.0,M11.1.0", &tz));
    CHECK(strcmp(tz.std_name, "EST") == 0 && strcmp(tz.dst_name, "EDT") == 0 && tz.has_dst);
    CHECK(tz.std_east == -5 * 3600 && tz.dst_east == -4 * 3600);
    /* 2026-12-29 12:00 UTC -> 07:00 EST */
    int64_t winter = 1798545600LL; /* 2026-12-29 12:00:00 UTC */
    const char *ab = NULL;
    CHECK(nc_tz_offset(&tz, winter, &ab) == -5 * 3600 && strcmp(ab, "EST") == 0);
    nc_tz_format(&tz, winter, buf, sizeof(buf));
    CHECK(strcmp(buf, "2026-12-29 07:00:00 EST") == 0);
    /* 2026-07-01 12:00 UTC -> 08:00 EDT */
    int64_t summer = 1782907200LL;
    CHECK(nc_tz_offset(&tz, summer, &ab) == -4 * 3600 && strcmp(ab, "EDT") == 0);
    /* DST 2026 starts Sun Mar 8 02:00 EST = 07:00 UTC = 1772953200 */
    CHECK(nc_tz_offset(&tz, 1772953200LL - 1, NULL) == -5 * 3600);
    CHECK(nc_tz_offset(&tz, 1772953200LL, NULL) == -4 * 3600);
    /* DST 2026 ends Sun Nov 1 02:00 EDT = 06:00 UTC = 1793512800 */
    CHECK(nc_tz_offset(&tz, 1793512800LL - 1, NULL) == -4 * 3600);
    CHECK(nc_tz_offset(&tz, 1793512800LL, NULL) == -5 * 3600);
    CHECK(nc_tz_parse("UTC0", &tz) && !tz.has_dst && nc_tz_offset(&tz, summer, NULL) == 0);
    CHECK(nc_tz_parse("GMT0", &tz) && nc_tz_offset(&tz, summer, NULL) == 0);
    CHECK(nc_tz_parse("CET-1CEST,M3.5.0,M10.5.0/3", &tz));
    CHECK(tz.std_east == 3600 && tz.dst_east == 7200);
    CHECK(nc_tz_offset(&tz, summer, &ab) == 7200 && strcmp(ab, "CEST") == 0);
    CHECK(nc_tz_offset(&tz, winter, &ab) == 3600 && strcmp(ab, "CET") == 0);
    CHECK(nc_tz_parse("IST-5:30", &tz) && tz.std_east == 5 * 3600 + 1800);
    CHECK(nc_tz_parse("NST3:30NDT,M3.2.0,M11.1.0", &tz) && tz.std_east == -(3 * 3600 + 1800));
    CHECK(nc_tz_parse("AEST-10AEDT,M10.1.0,M4.1.0/3", &tz));
    CHECK(nc_tz_offset(&tz, summer, NULL) == 10 * 3600);  /* July: standard in Sydney */
    CHECK(nc_tz_offset(&tz, winter, NULL) == 11 * 3600);  /* December: daylight */
    CHECK(nc_tz_parse("<+0545>-5:45", &tz) && tz.std_east == 5 * 3600 + 2700 && strcmp(tz.std_name, "+0545") == 0);
    CHECK(nc_tz_parse("JST-9", &tz) && tz.std_east == 9 * 3600);
    CHECK(!nc_tz_parse("", &tz));
    CHECK(!nc_tz_parse("EST", &tz));
    CHECK(!nc_tz_parse("EST5EDT", &tz));
    CHECK(!nc_tz_parse("EST5EDT,M3.2.0", &tz));
    CHECK(!nc_tz_parse("EST5EDT,M13.2.0,M11.1.0", &tz));
    CHECK(!nc_tz_parse("EST5EDT,M3.2.0,M11.1.0x", &tz));
    CHECK(!nc_tz_parse("EST25", &tz));

    nc_time_cfg_t tc;
    nc_time_defaults(&tc);
    CHECK(strcmp(tc.ntp1, "pool.ntp.org") == 0 && nc_time_validate(&tc) == NULL);
    snprintf(tc.tz, sizeof(tc.tz), "EST5EDT,M3.2.0,M11.1.0");
    snprintf(tc.zone, sizeof(tc.zone), "America/Toronto");
    snprintf(tc.ntp2, sizeof(tc.ntp2), "time.google.com");
    CHECK(nc_time_validate(&tc) == NULL);
    tc.ntp1[0] = '\0';
    CHECK(nc_time_validate(&tc) != NULL);
    nc_time_defaults(&tc);
    snprintf(tc.tz, sizeof(tc.tz), "nonsense");
    CHECK(nc_time_validate(&tc) != NULL);

    printf("net_core: %d checks passed\n", checks);
    return 0;
}
