/* Costean OS B30: Wi-Fi Setup QR encoding helpers.
 * QR symbols come from the vendored Nayuki qrcodegen library (MIT, components/qrcodegen). */
#include "lcd_setup.h"
#include "setup_core.h"
#include "qrcodegen.h"
#include <stdio.h>
#include <string.h>

#define QUIET 4

bool lcd_qr_encode(const char *text, lcd_qr_t *out)
{
    uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!text || !text[0]) return false;
    bool ok = qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, 5,
                                   qrcodegen_Mask_AUTO, true);
    if (!ok)
        ok = qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, 5,
                                  qrcodegen_Mask_AUTO, true);
    if (!ok) return false;
    int n = qrcodegen_getSize(qr);
    if (n <= 0 || n > LCD_SETUP_QR_MAX) return false;
    out->size = n;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            out->mod[y][x] = qrcodegen_getModule(qr, x, y) ? 1 : 0;
    return true;
}

int lcd_setup_qr_scale(int qr_size)
{
    if (qr_size <= 0) return 0;
    int s = LCD_SETUP_QR_AREA / (qr_size + 2 * QUIET);
    return s > 0 ? s : 1;
}

bool lcd_setup_qr_encode(const lcd_setup_view_t *v, lcd_qr_t *out)
{
    if (!v || !out) return false;
    char payload[80];
    if (v->step2) {
        snprintf(payload, sizeof(payload), "http://%s", SETUP_AP_IP);
    } else {
        setup_wifi_qr_text(v->ssid[0] ? v->ssid : "Costean_0000", payload, sizeof(payload));
    }
    uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    memset(out, 0, sizeof(*out));
    if (!qrcodegen_encodeText(payload, tmp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, 5,
                              qrcodegen_Mask_AUTO, true)) return false;
    int n = qrcodegen_getSize(qr);
    if (n <= 0 || n > LCD_SETUP_QR_MAX) return false;
    out->size = n;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            out->mod[y][x] = qrcodegen_getModule(qr, x, y) ? 1 : 0;
    return true;
}
