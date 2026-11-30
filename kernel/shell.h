#ifndef BPOS_SHELL_H
#define BPOS_SHELL_H

void shell_init(void);
void shell_on_char(char c);

// вывод фоновых процессов идёт поверх приглашения шелла:
// shell_output_interrupted() отмечает это, shell_poll() (цикл задачи 0)
// выводит приглашение и набранную строку заново, когда строка закончилась
void shell_output_interrupted(void);
void shell_poll(void);
void console_newline_if_needed(void);   // перейти на новую строку, если курсор не в начале

#endif
