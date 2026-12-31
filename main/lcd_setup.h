/* Costean OS B30: Wi-Fi Setup view model and QR encoding helpers. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LCD_SETUP_QR_MAX 37
#define LCD_SETUP_QR_AREA 198

typedef struct {
    int size;                                   /* modules per side, 0 if encoding failed */
    uint8_t mod[LCD_SETUP_QR_MAX][LCD_SETUP_QR_MAX]; /* 1 = black */
} lcd_qr_t;

/* Encode text as a QR code, ECC M (falls back to L). Returns false if it does not fit. */
bool lcd_qr_encode(const char *text, lcd_qr_t *out);

typedef struct {
    char ssid[20];      /* setup network name, e.g. Costean_1A2B */
    bool step2;         /* false: join QR; true: open-setup QR */
    char phone_ip[20];  /* IP leased to the phone, or "" */
    char eth_ip[20];    /* Ethernet IP if Ethernet is up, else "" */
} lcd_setup_view_t;

/* Largest whole pixels per module for one setup QR, including its quiet zone. */
int lcd_setup_qr_scale(int qr_size);

/* Encode the payload for the given step, choosing the smallest code (ECC M or L). */
bool lcd_setup_qr_encode(const lcd_setup_view_t *v, lcd_qr_t *out);
