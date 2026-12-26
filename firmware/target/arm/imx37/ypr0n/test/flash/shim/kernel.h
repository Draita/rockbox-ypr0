#pragma once
#include <stdbool.h>
#include <stddef.h>
#define yield()     do {} while (0)
#define HZ          100
#define TIME_AFTER(a, b)    ((long)(b) - (long)(a) < 0)
extern volatile long current_tick;
void sleep(int ticks);
struct mutex { int held; };
void mutex_init(struct mutex *m);
void mutex_lock(struct mutex *m);
void mutex_unlock(struct mutex *m);
