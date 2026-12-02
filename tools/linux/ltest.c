// ltest — проверка, что программа Linux (musl, static-pie) работает в BpOS:
// stdio и printf с плавающей точкой (SSE), malloc, файлы и каталоги, время,
// окружение, fork/exec/wait/pipe, сигналы, errno. Печатает PASS/FAIL по пунктам.
// Сборка: musl-gcc -static-pie -O2 ltest.c -o LTEST.ELF (tools/linux/build.sh)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int pass, fail;

static void check(const char* what, int ok, const char* detail) {
    printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, detail && *detail ? ": " : "", detail ? detail : "");
    if (ok)
        pass++;
    else
        fail++;
}

static volatile sig_atomic_t got_sig;

static void on_usr1(int sig) {
    got_sig = sig;
    double x = 1.5;                     // SSE внутри обработчика не портит прерванный код
    for (int i = 0; i < 10; i++)
        x = x * 1.01;
    (void)x;
}

int main(int argc, char** argv) {
    char buf[256];

    if (argc > 1 && strcmp(argv[1], "child") == 0) {    // для проверки exec
        printf("child argv[2]=%s HOME=%s\n", argc > 2 ? argv[2] : "-", getenv("HOME") ? getenv("HOME") : "-");
        return 7;
    }

    // 1. printf с плавающей точкой и libm
    snprintf(buf, sizeof(buf), "%.3f %.2e %g", 3.14159, 12345.678, sqrt(2.0));
    check("printf float", strcmp(buf, "3.142 1.23e+04 1.41421") == 0, buf);

    // 2. malloc: мелкие и большой блок (mmap)
    char* small = malloc(100);
    char* big = malloc(8 << 20);
    int ok = small && big;
    if (ok) {
        memset(big, 0x5A, 8 << 20);
        ok = big[0] == 0x5A && big[(8 << 20) - 1] == 0x5A;
    }
    free(big);
    free(small);
    check("malloc 8 MB", ok, "");

    // 3. файлы: запись, seek, чтение, stat
    FILE* fp = fopen("/LTEST.TMP", "w");
    ok = fp != NULL;
    if (fp) {
        for (int i = 0; i < 1000; i++)
            fprintf(fp, "line %d\n", i);
        fclose(fp);
    }
    struct stat st;
    ok = ok && stat("/LTEST.TMP", &st) == 0 && S_ISREG(st.st_mode);
    snprintf(buf, sizeof(buf), "size %ld", (long)st.st_size);
    check("fopen/fprintf/stat", ok && st.st_size == 8890, buf);
    fp = fopen("/LTEST.TMP", "r");
    ok = 0;
    if (fp) {
        fseek(fp, -9, SEEK_END);
        if (fgets(buf, sizeof(buf), fp))
            ok = strcmp(buf, "line 999\n") == 0;
        fseek(fp, 0, SEEK_SET);
        ok = ok && fgets(buf, sizeof(buf), fp) && strcmp(buf, "line 0\n") == 0;
        fclose(fp);
    }
    check("fseek/fgets", ok, "");
    int fd = open("/LTEST.TMP", O_RDWR);
    ok = fd >= 0 && ftruncate(fd, 10) == 0 && lseek(fd, 0, SEEK_END) == 10;
    close(fd);
    check("ftruncate/lseek", ok, "");
    unlink("/LTEST.TMP");
    check("unlink", stat("/LTEST.TMP", &st) != 0 && errno == ENOENT, strerror(errno));

    // 4. каталоги
    DIR* d = opendir("/DOCS");
    int n = 0, found = 0;
    if (d) {
        struct dirent* e;
        while ((e = readdir(d))) {
            n++;
            if (strcasecmp(e->d_name, "POEM.TXT") == 0)
                found = 1;
        }
        closedir(d);
    }
    snprintf(buf, sizeof(buf), "%d entries", n);
    check("opendir/readdir", d && found, buf);
    ok = mkdir("/LTDIR", 0755) == 0 && chdir("/LTDIR") == 0 && getcwd(buf, sizeof(buf)) &&
         strcasecmp(buf, "/LTDIR") == 0;
    check("mkdir/chdir/getcwd", ok, buf);
    chdir("/");
    check("rmdir", rmdir("/LTDIR") == 0, "");

    // 5. время и окружение
    time_t t = time(NULL);
    struct tm* tm = gmtime(&t);
    struct timespec ts1, ts2;
    clock_gettime(CLOCK_MONOTONIC, &ts1);
    usleep(200 * 1000);
    clock_gettime(CLOCK_MONOTONIC, &ts2);
    long ms = (ts2.tv_sec - ts1.tv_sec) * 1000 + (ts2.tv_nsec - ts1.tv_nsec) / 1000000;
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d, slept %ld ms", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, ms);
    check("time/usleep", tm->tm_year + 1900 >= 2024 && ms >= 180 && ms < 600, buf);
    check("getenv PATH", getenv("PATH") != NULL, getenv("PATH"));
    struct utsname u;
    uname(&u);
    check("uname", strcmp(u.machine, "x86_64") == 0, u.sysname);

    // 6. fork + pipe + wait
    int p[2];
    pipe(p);
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        const char* msg = "hello from child";
        write(p[1], msg, strlen(msg));
        _exit(42);
    }
    close(p[1]);
    memset(buf, 0, sizeof(buf));
    ssize_t got = read(p[0], buf, sizeof(buf) - 1);
    close(p[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    check("fork/pipe", got > 0 && strcmp(buf, "hello from child") == 0, buf);
    snprintf(buf, sizeof(buf), "status %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    check("waitpid", WIFEXITED(status) && WEXITSTATUS(status) == 42, buf);

    // 7. fork + execve себя
    pid = fork();
    if (pid == 0) {
        char* av[] = { argv[0], "child", "xyz", NULL };
        char* ev[] = { "HOME=/home/test", NULL };
        execve("/bin/ltest", av, ev);    // /bin -> /BIN, имя без .ELF
        _exit(99);
    }
    waitpid(pid, &status, 0);
    snprintf(buf, sizeof(buf), "status %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    check("execve", WIFEXITED(status) && WEXITSTATUS(status) == 7, buf);

    // 8. сигналы
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    double before = 2.0 / 3.0;
    kill(getpid(), SIGUSR1);
    check("sigaction+kill", got_sig == SIGUSR1 && before == 2.0 / 3.0, "");
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    got_sig = 0;
    sigprocmask(SIG_BLOCK, &m, NULL);
    kill(getpid(), SIGUSR1);
    int blocked_ok = got_sig == 0;
    sigprocmask(SIG_UNBLOCK, &m, NULL);
    check("sigprocmask", blocked_ok && got_sig == SIGUSR1, "");
    pid = fork();
    if (pid == 0) {
        pause();
        _exit(0);
    }
    usleep(100 * 1000);
    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    check("kill child (SIGTERM)", WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM, "");

    // 9. errno
    errno = 0;
    int r = open("/NO/SUCH/FILE", O_RDONLY);
    check("errno ENOENT", r < 0 && errno == ENOENT, strerror(errno));

    printf("ltest: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
