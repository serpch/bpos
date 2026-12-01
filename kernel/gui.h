#ifndef BPOS_GUI_H
#define BPOS_GUI_H

#include "event.h"

int  gui_start(void);           // войти в графическую оболочку (0 — успех)
void gui_request_exit(void);    // выйти после обработки текущего события
int  gui_active(void);
void gui_handle_event(const struct event* e);
void gui_tick(void);            // из главного цикла: часы, курсор, изменения консоли и окон

// окна программ (appwin.c): aw — индекс 0..APPWIN_MAX-1
void gui_app_open(int aw, int w, int h, const char* title);
void gui_app_close(int aw);
void gui_app_resized(int aw, int w, int h);   // буфер программы стал w x h

#endif
