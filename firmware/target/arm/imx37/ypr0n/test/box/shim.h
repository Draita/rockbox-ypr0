/* What the black box needs of Rockbox, for the PC. GPL v2 or later. */
#ifndef SHIM_H
#define SHIM_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#define HZ              100
#define MIN(a, b)       ((a) < (b) ? (a) : (b))
#define MAX(a, b)       ((a) > (b) ? (a) : (b))
#define ARRAYLEN(a)     (sizeof (a) / sizeof ((a)[0]))
#define RBVERSION       "test"
#define NOCACHE_BASE    0
#define INT_SDHC1       1       /* names in boxline-ypr0n.c, not looked at here */
#define INT_GPT         39
#define INT_SSI2        12
extern long current_tick;
extern uint8_t test_ram[];
void yield(void);
struct tm *get_time(void);
static inline int disable_irq_save(void) { return 0; }
static inline void restore_irq(int x) { (void)x; }
#endif
