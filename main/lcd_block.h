/* Costean OS B30: Block Found LCD data structure. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LCD_BLOCK_W 240
#define LCD_BLOCK_H 240

typedef struct {
    bool test;
    double diff;
    double net_diff;
    int64_t epoch_s;
    uint32_t lifetime;
    char pool[80];
    char when[32];
} lcd_block_info_t;
