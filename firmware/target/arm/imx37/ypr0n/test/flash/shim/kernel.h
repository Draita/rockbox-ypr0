#pragma once
#include <stdbool.h>
#include <stddef.h>
#define yield()     do {} while (0)
struct mutex { int held; };
void mutex_init(struct mutex *m);
void mutex_lock(struct mutex *m);
void mutex_unlock(struct mutex *m);
