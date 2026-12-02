// ============================================
// BpOS — ядро на C (x86_64, long mode, freestanding)
// Точка входа kmain() вызывается из kernel_entry.asm
// ============================================

#include "cpu.h"
#include "types.h"
#include "vga.h"
#include "mem.h"
#include "fs.h"
#include "shell.h"
#include "tty.h"
#include "pit.h"
#include "event.h"
#include "gui.h"
#include "gdt.h"
#include "vmm.h"
#include "task.h"
#include "klog.h"
#include "rtc.h"
#include "net/net.h"

void idt_init(void);
void keyboard_init(void);
void mouse_init(void);

static void step(const char* what) {
    vga_print(what, vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
    klog("boot: %s", what);
}

static void ok(void) {
    vga_print("OK\n", vga_attr(VGA_LIGHT_GREEN, VGA_BLACK));
}

void kmain(void) {
    serial_init();                      // журнал в COM1 — с первой строки
    vga_clear(vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
    klog("BpOS v3.9 starting, serial log %s", serial_present() ? "on COM1" : "off");

    vga_print("========================================\n", vga_attr(VGA_DARK_GRAY, VGA_BLACK));
    vga_print(" " BPOS_VERSION "\n",vga_attr(VGA_LIGHT_GREEN, VGA_BLACK));
    vga_print("========================================\n\n", vga_attr(VGA_DARK_GRAY, VGA_BLACK));

    step("GDT with ring 3 segments + TSS... ");
    gdt_init();
    cpu_init();                         // SSE для программ, вход по syscall (v3.9)
    ok();

    step("Setting up IDT (256 vectors, int 0x80)... ");
    idt_init();
    ok();

    step("Remapping PIC, enabling IRQ1... ");
    keyboard_init();
    ok();

    step("Starting PIT timer (IRQ0, 100 Hz)... ");
    pit_init(PIT_FREQ);
    ok();

    step("Real-time clock (CMOS)... ");
    rtc_init();
    {
        char t[20];
        format_time(time_now(), t);
        vga_print(t, vga_attr(VGA_YELLOW, VGA_BLACK));
        vga_print(" UTC ", vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
        klog("rtc: %s UTC", t);
    }
    ok();

    step("PS/2 mouse (IRQ12)... ");
    mouse_init();
    ok();

    step("Init memory (E820 map)... ");
    mem_init();
    ok();

    step("Tasks: pid 0 = kernel, scheduler on IRQ0... ");
    vmm_init();
    task_init();
    // CR0.WP: ядро тоже не может писать в страницы только для чтения — запись
    // в общую после fork страницу мимо task_prepare_user станет ошибкой, а не порчей
    {
        u64 cr0;
        __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
        __asm__ volatile("mov %0, %%cr0" :: "r"(cr0 | (1ull << 16)));
    }
    ok();

    step("Mounting BFS4 (LBA 1024)... ");
    int fsrc = fs_init();
    if (fsrc == 0) {
        ok();
    } else {
        vga_print("FAIL\n", vga_attr(VGA_LIGHT_RED, VGA_BLACK));
        klog("fs: mount failed (%d) - rebuild the image with build.sh", fsrc);
    }

    step("Network (e1000, DHCP)... ");
    net_init();
    if (netcfg.up)
        ok();
    else
        vga_print("no card\n", vga_attr(VGA_YELLOW, VGA_BLACK));

    step("Enabling interrupts... ");
    __asm__ volatile("sti");
    vga_print("OK\n\n", vga_attr(VGA_LIGHT_GREEN, VGA_BLACK));

    klog("boot complete, shell ready");
    vga_print("BpOS shell. Type 'help' for commands, 'gui' for desktop.\n",
              vga_attr(VGA_LIGHT_GRAY, VGA_BLACK));
    tty_init();
    // шелл — программа /BIN/SH.ELF; шелл ядра — запасной (после exit или без SH.ELF)
    if (shell_start_user() != 0) {
        klog("shell: /BIN/SH.ELF not started, using kernel shell");
        shell_init();
    }

    // главный цикл задачи 0: драйверы кладут события в очередь из IRQ,
    // здесь они разбираются уже вне контекста прерывания
    for (;;) {
        struct event e;
        while (event_pop(&e)) {
            if (gui_active())
                gui_handle_event(&e);
            else if (e.type == EV_KEY)
                console_key(e.key);
        }
        net_poll();                     // сеть: принятые кадры, таймеры, разбудить ждущих
        task_reap();                    // освободить завершившиеся процессы
        fs_sync_tick();                 // кэш ФС — на диск раз в секунду
        shell_poll();                   // вернуть приглашение после вывода процессов
        gui_tick();                     // перерисовка рабочего стола при изменениях
        task_idle();                    // отдать CPU процессам или hlt
    }
}
