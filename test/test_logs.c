#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../main/log_ring.c"

static void check(const char *input, const char *expected)
{
    size_t n = strlen(input);
    char *buf = malloc(n + 1);
    assert(buf);
    memcpy(buf, input, n + 1);
    size_t out = ansi_strip(buf, n);
    if (strcmp(buf, expected) != 0) {
        fprintf(stderr, "ANSI mismatch: got [%s], expected [%s]\n", buf, expected);
        abort();
    }
    assert(out == strlen(expected));
    free(buf);
}

static void emit(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    ring_vprintf(fmt, ap);
    va_end(ap);
}

int main(void)
{
    check("\x1b[0;32mI (4210) stratum: Connected\x1b[0m\n", "I (4210) stratum: Connected\n");
    check("[+00042.1] [0;32mConnected[0m", "[+00042.1] Connected");
    check("[12:34:56] [1;33mWarning[0m", "[12:34:56] Warning");
    check("\xef\xbf\xbd[0;32mok\xe2\x96\xa1[0m", "ok");
    check("\xc2\x9b" "31mred\xc2\x9b" "0m", "red");
    check("a\x1b[2Jb\x1b[10;2Hc", "abc");
    check("a\x1b]0;title\x07" "b", "ab");
    check("partial\x1b[0;3", "partial");
    check("broken\x1b[12\nnext", "broken\nnext");
    check("plain [tag] [123] [x] 95 °C\r\n", "plain [tag] [123] [x] 95 °C\r\n");
    check("", "");

    char logs[LOG_RING_SIZE], events[1400];
    const char *kw[] = {"Connected", "Settings applied"};
    log_ring_clear();
    assert(log_ring_copy(logs, sizeof(logs)) == 0 && logs[0] == '\0');

    /* Simulate existing raw data. */
    const char raw[] = "[+00042.1] \x1b[0;32mConnected\x1b[0m\r\n"
                       "[+00043.0] [0;33mSettings applied[0m\n";
    ring_append(raw, sizeof(raw) - 1);
    log_ring_copy(logs, sizeof(logs));
    assert(strcmp(logs, "[+00042.1] Connected\r\n[+00043.0] Settings applied\n") == 0);
    log_ring_recent_events(events, sizeof(events), 5, kw, 2);
    assert(strcmp(events, "[+00042.1] Connected\n[+00043.0] Settings applied\n") == 0);

    log_ring_clear();
    emit("%s", "\x1b[0;32mConnected\x1b[0m\n");
    log_ring_copy(logs, sizeof(logs));
    assert(strstr(logs, "Connected\n"));
    assert(!strchr(logs, 0x1b) && !strstr(logs, "[0m") && !strstr(logs, "[0;32m"));

    for (int i = 0; i < 1000; i++) {
        const char *msg = (i % 2) ? "\x1b[0;32mConnected wrap\x1b[0m\n" : "Settings applied wrap\n";
        ring_append(msg, strlen(msg));
    }
    log_ring_copy(logs, sizeof(logs));
    assert(!strchr(logs, 0x1b) && !strstr(logs, "[0m") && !strstr(logs, "[0;32m"));
    log_ring_recent_events(events, sizeof(events), 5, kw, 2);
    assert(strstr(events, "Connected wrap\nSettings applied wrap\n") ||
           strstr(events, "Settings applied wrap\nConnected wrap\n"));
    assert(!strchr(events, 0x1b) && !strstr(events, "[0m"));

    char small[2];
    assert(log_ring_recent_events(events, 1, 5, kw, 2) == 0 && events[0] == '\0');
    log_ring_copy(small, sizeof(small));
    puts("ALL LOG ANSI TESTS PASSED!");
    return 0;
}
