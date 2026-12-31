#pragma once
#include <stdint.h>
#include <stdbool.h>

/* ============================================================================
 * Costean OS for B30 — Hardware Pin Map & Safety Limits (ESP32-S3, 16 MB)
 * All critical pins and I2C addresses verified across dual firmware references.
 * ============================================================================ */

#define COSTEAN_FW_NAME         "Costean OS"
#define COSTEAN_FW_VERSION      "1.0.0"
#define COSTEAN_DEVICE_MODEL    "B30"
#define COSTEAN_ASIC_NAME       "BM1373"

/* Chain topology: 2 hash boards, 3 BM1373 per chain (6 total), 3 series domains */
#define B30_CHAIN_COUNT         2
#define B30_CHIPS_PER_CHAIN     3
#define B30_TOTAL_CHIPS         (B30_CHAIN_COUNT * B30_CHIPS_PER_CHAIN)
#define B30_CHIP_ADDR_STRIDE    0x10 /* Chips at 0x00, 0x10, 0x20 per chain */

/* Main I2C0 Bus (TPS546 x2, TMP75 x2, EMC2302, SC7A20) */
#define B30_I2C_MAIN_PORT       0
#define B30_I2C_MAIN_SDA_GPIO   47
#define B30_I2C_MAIN_SCL_GPIO   48
#define B30_I2C_MAIN_FREQ_HZ    100000

/* I2C0 Device 7-bit Addresses */
#define B30_I2C_ADDR_TPS546_0   0x11 /* Chain 0 (Upper) regulator */
#define B30_I2C_ADDR_TPS546_1   0x24 /* Chain 1 (Lower) regulator */
#define B30_I2C_ADDR_EMC2302    0x2E /* Dual PWM fan controller */
#define B30_I2C_ADDR_TMP75_0    0x4F /* Chain 0 (Upper) board temp */
#define B30_I2C_ADDR_TMP75_1    0x4E /* Chain 1 (Lower) board temp */
#define B30_I2C_ADDR_SC7A20     0x19 /* Accelerometer (optional) */

/* ASIC UART & Hardware Reset Pins */
#define B30_CHAIN0_UART_PORT    1
#define B30_CHAIN0_TX_GPIO      17
#define B30_CHAIN0_RX_GPIO      18
#define B30_CHAIN0_RST_GPIO     13

#define B30_CHAIN1_UART_PORT    2
#define B30_CHAIN1_TX_GPIO      41
#define B30_CHAIN1_RX_GPIO      40
#define B30_CHAIN1_RST_GPIO     14

#define B30_ASIC_INIT_BAUD      115200
#define B30_ASIC_RUN_BAUD       1000000

/* W5500 SPI Ethernet (SPI3_HOST = 2) */
#define B30_ETH_SPI_HOST        2
#define B30_ETH_MOSI_GPIO       42
#define B30_ETH_MISO_GPIO       44
#define B30_ETH_SCLK_GPIO       43
#define B30_ETH_CS_GPIO         2
#define B30_ETH_INT_GPIO        1
#define B30_ETH_RST_GPIO        (-1)
#define B30_ETH_SPI_CLOCK_HZ    8000000

/* 1.54" 240x240 ST7789 SPI LCD (SPI2_HOST = 1) */
#define B30_LCD_SPI_HOST        1
#define B30_LCD_MOSI_GPIO       6
#define B30_LCD_SCLK_GPIO       7
#define B30_LCD_CS_GPIO         15
#define B30_LCD_DC_GPIO         4
#define B30_LCD_RST_GPIO        5
#define B30_LCD_BL_GPIO         3
#define B30_LCD_WIDTH           240
#define B30_LCD_HEIGHT          240
#define B30_LCD_SPI_CLOCK_HZ    40000000

/* CST816 Touch I2C1 (optional, reserved) */
#define B30_TOUCH_I2C_PORT      1
#define B30_TOUCH_SDA_GPIO      10
#define B30_TOUCH_SCL_GPIO      9
#define B30_TOUCH_RST_GPIO      12
#define B30_TOUCH_I2C_ADDR      0x15

/* ARGB LEDs & Reset Button */
#define B30_ARGB_GPIO           8
#define B30_ARGB_LED_COUNT      34
#define B30_BTN_RST_GPIO        0

/* ============================================================================
 * Hard Safety Limits (never exceed stock hardware ratings)
 * ============================================================================ */
#define B30_MIN_FREQ_MHZ        300
#define B30_MAX_FREQ_MHZ        800
#define B30_MIN_VOLT_MV         2900
#define B30_MAX_VOLT_MV         4200
#define B30_RAMP_MAX_STEP_MV    50   /* <= stock 5-100 mV step limit */
#define B30_RAMP_STEP_DELAY_MS  40

#define B30_MAX_CHIP_TEMP_C     95.0f
#define B30_MAX_BOARD_TEMP_C    70.0f
#define B30_MAX_VR_TEMP_C       100.0f
#define B30_MAX_BOARD_POWER_W   300.0f
#define B30_MIN_FAN_RPM_RUNNING 600  /* Below this while duty >= 30% -> fan fault */
#define B30_MAX_SENSOR_MISS     5    /* Consecutive sensor read failures -> shutdown */

/* Stock-matched Work Mode Presets (default first boot = Normal) */
typedef enum {
    B30_MODE_ECO    = 0, /* 460 MHz / 3.06 V */
    B30_MODE_NORMAL = 1, /* 600 MHz / 3.24 V (conservative default) */
    B30_MODE_TURBO  = 2, /* 740 MHz / 3.50 V */
    B30_MODE_CUSTOM = 3
} b30_work_mode_t;

#define B30_PRESET_ECO_FREQ     460
#define B30_PRESET_ECO_MV       3060
#define B30_PRESET_NORMAL_FREQ  600
#define B30_PRESET_NORMAL_MV    3240
#define B30_PRESET_TURBO_FREQ   740
#define B30_PRESET_TURBO_MV     3500

/* Default Pool Settings (zero dev fee, blank wallet, backup pool disabled) */
#define COSTEAN_DEFAULT_POOL_HOST "public-pool.io"
#define COSTEAN_DEFAULT_POOL_PORT 21496
#define COSTEAN_DEFAULT_WALLET    ""
#define COSTEAN_DEFAULT_PASS      "x"
