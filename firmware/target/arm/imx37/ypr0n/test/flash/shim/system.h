#pragma once
#include <stdint.h>
#define REG32(a)            (*(volatile uint32_t *)(uintptr_t)(a))
#define ARRAYLEN(a)         (sizeof (a) / sizeof ((a)[0]))
#define MIN(a, b)           ((a) < (b) ? (a) : (b))
#define NFC_AXI_BASE_ADDR   0x7fff0000
#define NFC_IP_MAP_ADDR     0x7fff2000
void udelay(unsigned long usecs);
