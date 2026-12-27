/* Screens of the debug build, only with -DYPR0N_DEBUG */
#ifndef BOX_DEBUG_H
#define BOX_DEBUG_H

/* Returns when the normal menu can come */
void box_menu(void);
/* Until a button is pressed, or it has a reason to stop */
void box_selftest(void);

#endif /* BOX_DEBUG_H */
