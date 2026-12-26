/* Just enough of Rockbox to build the flash drivers alone, for ours.py */
#pragma once
#define YPR0N_FLASH_READ
/* Instead of the real mmu-imx37.h: without MMU, it is only watched */
#define MMU_IMX37_H
#include <stdbool.h>
void mmu_flash_open(bool on);
