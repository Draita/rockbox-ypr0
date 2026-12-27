

#ifndef __LOADER_H__
#define __LOADER_H__

void loader_init(const char *s);
void cleanup(void);
void sn_load(void);
void sn_save(void);
void sram_autosave(void);
long sn_size(void);

#endif


