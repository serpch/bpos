#ifndef BPOS_SHELL_H
#define BPOS_SHELL_H

#include "types.h"

void shell_init(void);
void shell_on_char(char c);

// клавиша от консоли: шеллу ядра или терминалу (tty.c), если есть передний план
void console_key(u8 c);
void shell_console_released(void);
void shell_request_gui(void);           // sysctl: включить/выключить рабочий стол      // из tty.c: передний план консоли опустел
int  shell_start_user(void);            // запустить /BIN/SH.ELF на переднем плане (при загрузке)
int  shell_cwd(void);                   // текущий каталог шелла (для окна «Файлы»)
void shell_detach_foreground(int pid);  // процесс ушёл в окно: шелл снова принимает команды

// вывод фоновых процессов идёт поверх приглашения шелла:
// shell_output_interrupted() отмечает это, shell_poll() (цикл задачи 0)
// выводит приглашение и набранную строку заново, когда строка закончилась
void shell_output_interrupted(void);
void shell_poll(void);
void console_newline_if_needed(void);   // перейти на новую строку, если курсор не в начале

#endif
