

#ifndef __LOADER_H__
#define __LOADER_H__

void loader_init(const char *s);
void cleanup(void);
int sn_load(void);
int resume_game(void);
void reload_save(void);
void save_before_menu(void);
bool old_sn_ok(void);
int old_sn_load(void);
void sn_save(void);
void sram_autosave(void);
long sn_size(void);

#endif


