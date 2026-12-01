// ============================================
// BpOS — доставка сигналов в ring 3
// Сигнал отправляет task_signal (task.c): действие по умолчанию над
// другим процессом выполняется сразу (завершить, остановить), а сигнал
// с обработчиком (или любой сигнал самому себе) ставится в pending.
// Доставка — при каждом возврате в ring 3 (int_dispatch ->
// signal_deliver): если есть ждущий сигнал, кадр прерванного кода
// копируется на стек процесса (ниже красной зоны в 128 байт), сверху —
// адрес возврата restorer (заглушка libbp), и кадр меняется так, будто
// процесс вызвал handler(sig). Обработчик возвращается в заглушку, та
// делает sigreturn — кадр снимается со стека, и процесс продолжает с
// того места, где его прервали.
// Ждущий вызов (read, wait, poll, accept) перемотан на int 0x80; если
// у обработчика нет SA_RESTART, в сохранённом кадре вызов «пропущен»
// (rip += 2) и вернул EINTR — программа увидит, что её прервали.
// ============================================

#include "signal.h"
#include "task.h"
#include "gdt.h"
#include "vmm.h"
#include "klog.h"

#define RED_ZONE 128
#define FRAME_SIZE ((u64)sizeof(struct frame))

static u64 cur_cr3(void) {
    u64 cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3;
}

static void copy(void* d, const void* s, u64 n) {
    u8* dd = (u8*)d;
    const u8* ss = (const u8*)s;
    for (u64 i = 0; i < n; i++)
        dd[i] = ss[i];
}

long signal_action(int sig, u64 handler, u32 flags, u64 restorer) {
    if (sig <= 0 || sig >= NSIG || sig == SIGKILL || sig == SIGSTOP)
        return -1;
    struct sigstate* s = task_sigstate();
    long old = (long)s->handler[sig];
    s->handler[sig] = handler;
    s->flags[sig] = flags;
    if (restorer)
        s->restorer = restorer;
    s->pending &= ~(1u << sig);         // сменили действие — старое ожидание не нужно
    return old;
}

u64 signal_deliver(u64 rsp) {
    struct frame* f = (struct frame*)(uptr)rsp;
    if (!FRAME_FROM_USER(f))
        return rsp;
    struct sigstate* s = task_sigstate();
    u32 ready = s->pending & ~s->in_handler;
    if (!ready)
        return rsp;
    int sig = 1;
    while (!(ready & (1u << sig)))
        sig++;
    s->pending &= ~(1u << sig);
    int* restarting = task_restarting();
    u64 h = s->handler[sig];
    if (h == SIG_IGN)
        return rsp;
    if (h == SIG_DFL)                   // сигнал самому себе с действием по умолчанию
        return task_signal_default(f, sig);

    // кадр на стек процесса: [адрес возврата][кадр 176 байт], rsp ≡ 8 (mod 16), как после call
    u64 frame_at = (f->rsp - RED_ZONE - FRAME_SIZE) & ~0xFull;
    u64 ret_at = frame_at - 8;
    if (!s->restorer || task_prepare_user(ret_at, FRAME_SIZE + 8) != 0 ||
        !user_ptr_ok(cur_cr3(), ret_at, FRAME_SIZE + 8)) {
        klog("signal: pid %d: no room for signal frame, killed", task_current_pid());
        return task_signal_default(f, SIGKILL);
    }
    struct frame saved;
    copy(&saved, f, FRAME_SIZE);
    if (*restarting && !(s->flags[sig] & SA_RESTART)) {
        saved.rip += 2;                 // ждущий вызов не повторять: он вернул EINTR
        saved.rax = (u64)(long)EINTR;
    }
    *restarting = 0;
    saved.vector = (u64)sig;            // sigreturn узнает, чей обработчик закончился
    copy((void*)(uptr)frame_at, &saved, FRAME_SIZE);
    *(u64*)(uptr)ret_at = s->restorer;
    s->in_handler |= 1u << sig;

    f->rip = h;
    f->rdi = (u64)sig;
    f->rsp = ret_at;
    return rsp;
}

u64 signal_return(struct frame* f) {
    // после ret из обработчика rsp указывает на сохранённый кадр
    u64 at = f->rsp;
    if (!user_ptr_ok(cur_cr3(), at, FRAME_SIZE)) {
        klog("signal: pid %d: bad sigreturn frame, killed", task_current_pid());
        return task_signal_default(f, SIGKILL);
    }
    struct frame saved;
    copy(&saved, (const void*)(uptr)at, FRAME_SIZE);
    int sig = (int)saved.vector;
    u64 vector = f->vector, err = f->err;
    copy(f, &saved, FRAME_SIZE);
    f->vector = vector;
    f->err = err;
    f->cs = SEL_UCODE;                  // процесс не может вернуться в ring 0
    f->ss = SEL_UDATA;
    f->rflags = (f->rflags & 0xCD5) | 0x202;    // только флаги результата, IF=1, IOPL=0
    struct sigstate* s = task_sigstate();
    if (sig > 0 && sig < NSIG)
        s->in_handler &= ~(1u << sig);
    *task_restarting() = 0;
    return (u64)(uptr)f;
}
