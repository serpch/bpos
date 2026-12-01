// ping [-c N] ХОСТ — ICMP echo раз в секунду, время ответа и итог
#include "libbp.h"

int main(int argc, char** argv) {
    int count = 4, i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-c") == 0) {
        count = atoi(argv[i + 1]);
        i += 2;
    }
    if (i >= argc || count <= 0) {
        print("usage: ping [-c N] <host>\n");
        return 2;
    }
    u32 ip;
    int rc = resolve(argv[i], &ip);
    if (rc < 0) {
        printf("ping: %s: %s\n", argv[i], strerror(rc));
        return 2;
    }
    char addr[16];
    ip_format(ip, addr);
    printf("PING %s (%s): 32 data bytes\n", argv[i], addr);
    int got = 0;
    u32 mn = 0xFFFFFFFF, mx = 0, sum = 0;
    for (int seq = 1; seq <= count; seq++) {
        u64 start = uptime_ticks();
        u32 rtt = 0;
        rc = ping(ip, (u32)seq, &rtt);
        if (rc == 0) {
            got++;
            if (rtt < mn) mn = rtt;
            if (rtt > mx) mx = rtt;
            sum += rtt;
            printf("reply from %s: seq=%d time=%u.%03u ms\n", addr, seq, rtt / 1000, rtt % 1000);
        } else {
            printf("seq=%d: %s\n", seq, strerror(rc));
        }
        u64 spent = uptime_ticks() - start;
        if (seq < count && spent < 100)
            sleep_ms((100 - spent) * 10);
    }
    printf("--- %s: %d sent, %d received, %d%% loss", addr, count, got, (count - got) * 100 / count);
    if (got)
        printf(", rtt min/avg/max %u.%03u/%u.%03u/%u.%03u ms",
               mn / 1000, mn % 1000, sum / got / 1000, sum / got % 1000, mx / 1000, mx % 1000);
    print("\n");
    return got ? 0 : 1;
}
