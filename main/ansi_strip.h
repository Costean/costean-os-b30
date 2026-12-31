#pragma once
#include <stddef.h>
#include <stdbool.h>

/* Identify one ANSI escape sequence starting at idx.
 * Supports ESC CSI/OSC and other ESC sequences, UTF-8 C1 CSI,
 * and SGR colour codes whose ESC byte was lost ("[0;32m", "[0m"). */
typedef char (*ansi_get_fn)(const void *ctx, size_t idx);

static inline size_t ansi_csi_end(ansi_get_fn get, const void *ctx, size_t len, size_t j)
{
    while (j < len) {
        unsigned char c = (unsigned char)get(ctx, j);
        if (c >= 0x20 && c <= 0x3f) { j++; continue; }
        if (c >= 0x40 && c <= 0x7e) return j + 1;
        break; /* malformed: preserve the unrelated character */
    }
    return j;
}

static inline bool ansi_bare_sgr(ansi_get_fn get, const void *ctx, size_t len, size_t j, size_t *end)
{
    if (j >= len || get(ctx, j) != '[') return false;
    size_t k = j + 1;
    while (k < len) {
        char c = get(ctx, k);
        if ((c >= '0' && c <= '9') || c == ';' || c == ':') { k++; continue; }
        break;
    }
    if (k < len && k > j + 1 && get(ctx, k) == 'm') {
        *end = k + 1;
        return true;
    }
    return false;
}

static inline size_t ansi_sequence_len(ansi_get_fn get, const void *ctx, size_t len, size_t idx)
{
    unsigned char c = (unsigned char)get(ctx, idx);
    size_t end = idx;

    if (c == 0x1b) {
        if (idx + 1 >= len) return 1;
        unsigned char n = (unsigned char)get(ctx, idx + 1);
        if (n == '[') return ansi_csi_end(get, ctx, len, idx + 2) - idx;
        if (n == ']' || n == 'P' || n == 'X' || n == '^' || n == '_') {
            size_t j = idx + 2;
            while (j < len) {
                unsigned char d = (unsigned char)get(ctx, j);
                if (d == 0x07) return j + 1 - idx;
                if (d == 0x1b && j + 1 < len && get(ctx, j + 1) == '\\') return j + 2 - idx;
                if (d == '\n' || d == '\r') return j - idx;
                j++;
            }
            return len - idx;
        }
        if (n >= 0x20 && n <= 0x2f) {
            size_t j = idx + 1;
            while (j < len) {
                unsigned char d = (unsigned char)get(ctx, j);
                if (d >= 0x20 && d <= 0x2f) { j++; continue; }
                if (d >= 0x30 && d <= 0x7e) j++;
                break;
            }
            return j - idx;
        }
        if (n >= 0x30 && n <= 0x7e) return 2;
        return 1;
    }

    if (c == 0xc2 && idx + 1 < len && (unsigned char)get(ctx, idx + 1) == 0x9b)
        return ansi_csi_end(get, ctx, len, idx + 2) - idx;

    if (c == '[' && ansi_bare_sgr(get, ctx, len, idx, &end)) return end - idx;

    /* ESC rendered as a missing-character box or as visible escaped text. */
    static const char *const visible[] = {
        "\xef\xbf\xbd", "\xe2\x90\x9b", "\xe2\x96\xa1", "\xe2\x96\xa0",
        "\\x1b", "\\x1B", "\\033", "\\u001b", "\\u001B", "\\e", "^["
    };
    if (c == 0xef || c == 0xe2 || c == '\\' || c == '^') {
        for (size_t v = 0; v < sizeof(visible) / sizeof(visible[0]); v++) {
            size_t k = 0;
            while (visible[v][k] && idx + k < len && get(ctx, idx + k) == visible[v][k]) k++;
            if (!visible[v][k] && ansi_bare_sgr(get, ctx, len, idx + k, &end)) return end - idx;
        }
    }
    return 0;
}

static inline char ansi_buf_get(const void *ctx, size_t idx)
{
    return ((const char *)ctx)[idx];
}

static inline size_t ansi_strip(char *buf, size_t len)
{
    size_t w = 0;
    for (size_t i = 0; i < len;) {
        size_t skip = ansi_sequence_len(ansi_buf_get, buf, len, i);
        if (skip) { i += skip; continue; }
        buf[w++] = buf[i++];
    }
    buf[w] = '\0';
    return w;
}
