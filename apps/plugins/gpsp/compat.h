/* Hosted targets can run a libc older than the one the toolchain ships, which
 * then lacks the C99 name that newer headers give to sscanf. */
#include <stdio.h>
extern int gpsp_sscanf(const char *str, const char *fmt, ...) __asm__("sscanf");
#undef sscanf
#define sscanf gpsp_sscanf
