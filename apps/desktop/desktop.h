#ifndef _DESKTOP_MODULAR_H
#define _DESKTOP_MODULAR_H

extern int g_win_id;
extern int g_screen_w;
extern int g_screen_h;

void wallpaper_init(void);
void wallpaper_render(int win_id, int w, int h);

void taskbar_render(int win_id, int w, int h);

void widgets_init(void);
void widgets_render(int win_id, int w, int h);
int  widgets_handle_click(int mx, int my, int w, int h);

#endif