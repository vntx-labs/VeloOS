#ifndef _VELO_RESCUE_H
#define _VELO_RESCUE_H

#include <stdint.h>

extern int g_emergency_mode;

void rescue_init(void);
void rescue_console_start(void);
void rescue_shell_task(void);

#endif /* _VELO_RESCUE_H */