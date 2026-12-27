/* ours.py looks at and sets these */
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "ramlog.h"
#include "gpio-imx37.h"
#include "ccm-imx37.h"
#include "../../../flash-ypr0n.h"
#include "../../../ftl-ypr0n.h"

volatile uint32_t shim_ready = 1, shim_clock = 1, shim_waited;
const char *volatile shim_why;

/* A page counts as 0.2 ms, unless ours.py says otherwise */
volatile uint32_t shim_page_us = 200, shim_open;
volatile long current_tick;
static uint32_t us;
void sleep(int ticks) { current_tick += ticks; }
void mmu_flash_open(bool on)
{
    if (shim_open == on)
        __builtin_trap();
    shim_open = on;
    us += on ? shim_page_us : 0;
    current_tick += us / 10000;
    us %= 10000;
}

int raise(int sig) { (void)sig; __builtin_trap(); }    /* for libgcc */
void udelay(unsigned long usecs) { shim_waited += usecs; }
void mutex_init(struct mutex *m) { m->held = 0; }
void mutex_lock(struct mutex *m) { if (m->held++) __builtin_trap(); }
void mutex_unlock(struct mutex *m) { m->held--; }
/* What starts with a string is why the flash isn't used */
void ramlog_printf(const char *fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    for (; *fmt && *fmt != '%'; fmt++);
    if (fmt[0] == '%' && fmt[1] == 's')
        shim_why = __builtin_va_arg(ap, const char *);
    __builtin_va_end(ap);
}
void ramlog_puts(const char *text) { (void)text; }
int gpio_read(int port, int pin) { (void)port; (void)pin; return shim_ready; }
bool ccm_gate_is_on(int gate) { return gate == 93 && shim_clock; }

void *memcpy(void *d, const void *s, unsigned int n)
{
    char *a = d;
    const char *b = s;
    while (n--)
        *a++ = *b++;
    return d;
}
void *memset(void *d, int c, unsigned int n)
{
    char *a = d;
    while (n--)
        *a++ = c;
    return d;
}

/* Keeps everything in the link */
void *const shim_uses[] = { flash_ypr0n_open, flash_ypr0n_close,
    flash_ypr0n_read, flash_ypr0n_write, flash_ypr0n_sectors, ftl_open,
    ftl_read, ftl_sectors };
