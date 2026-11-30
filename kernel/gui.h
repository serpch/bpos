#ifndef BPOS_GUI_H
#define BPOS_GUI_H

#include "event.h"

int  gui_start(void);           // войти в графическую оболочку (0 — успех)
void gui_request_exit(void);    // выйти после обработки текущего события
int  gui_active(void);
void gui_handle_event(const struct event* e);
void gui_tick(void);            // из главного цикла: часы, курсор, изменения консоли

#endif
