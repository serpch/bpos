#ifndef BPOS_SHELL_H
#define BPOS_SHELL_H

#include "types.h"

void shell_init(void);
void shell_on_char(char c);

// клавиша от консоли: шеллу или процессу переднего плана (Ctrl+C его убивает)
void console_key(u8 c);
int  console_read(u8* dst, u32 len);    // забрать до len байт ввода (0 — пусто)
int  console_input_pending(void);
int  shell_is_foreground(int pid);
void shell_foreground_exited(int pid);  // из task_reap: процесс группы завершился
int  shell_cwd(void);                   // текущий каталог шелла (для окна «Файлы»)
void shell_detach_foreground(int pid);  // процесс ушёл в окно: шелл снова принимает команды

// вывод фоновых процессов идёт поверх приглашения шелла:
// shell_output_interrupted() отмечает это, shell_poll() (цикл задачи 0)
// выводит приглашение и набранную строку заново, когда строка закончилась
void shell_output_interrupted(void);
void shell_poll(void);
void console_newline_if_needed(void);   // перейти на новую строку, если курсор не в начале

#endif
