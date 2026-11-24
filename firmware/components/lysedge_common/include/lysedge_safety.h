#pragma once
/*
 * LysEdge Hardware Safety Invariants
 * - GPIO33..37 are physically bound to 8MB Octal OPI PSRAM (VDD_SPI 3.3V) on ESP32-S3.
 * - No display/carrier peripheral pins may be guessed or probed.
 * - Zero eFuse modifications are permitted.
 */
#include <stdint.h>
#include <stdbool.h>

#define LYSEDGE_FORBIDDEN_GPIO_MIN 33
#define LYSEDGE_FORBIDDEN_GPIO_MAX 37
#define LYSEDGE_FORBIDDEN_GPIO_MASK \
    ((1ULL << 33) | (1ULL << 34) | (1ULL << 35) | (1ULL << 36) | (1ULL << 37))

static inline bool lysedge_gpio_is_forbidden(int gpio_num)
{
    return (gpio_num >= LYSEDGE_FORBIDDEN_GPIO_MIN && gpio_num <= LYSEDGE_FORBIDDEN_GPIO_MAX);
}

static inline bool lysedge_gpio_mask_has_forbidden(uint64_t mask)
{
    return (mask & LYSEDGE_FORBIDDEN_GPIO_MASK) != 0ULL;
}
