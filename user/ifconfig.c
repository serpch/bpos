// ifconfig [-d] — сетевая карта: адрес, маска, шлюз, DNS, счётчики; -d — запросить DHCP заново
#include "libbp.h"

static void ip(const char* label, u32 a) {
    char s[16];
    ip_format(a, s);
    printf("%s%s", label, s);
}

int main(int argc, char** argv) {
    net_info n;
    netinfo(&n);
    if (!n.up) {
        printf("no network card (QEMU: -nic user,model=e1000)\n");
        return 1;
    }
    if (argc > 1 && !strcmp(argv[1], "-d")) {
        sysctl(SYSCTL_DHCP);
        printf("dhcp: requesting address (see ifconfig / dmesg)\n");
        return 0;
    }
    printf("eth0  e1000  %s\n", n.configured ? "UP (DHCP)" : "waiting for DHCP");
    printf("      MAC %02x:%02x:%02x:%02x:%02x:%02x\n", n.mac[0], n.mac[1], n.mac[2], n.mac[3],
           n.mac[4], n.mac[5]);
    ip("      inet ", n.ip);
    ip("  mask ", n.mask);
    ip("\n      gateway ", n.gw);
    ip("  dns ", n.dns);
    printf("\n      rx %u packets (%u bytes), tx %u packets (%u bytes)\n", n.rx_packets, n.rx_bytes,
           n.tx_packets, n.tx_bytes);
    return 0;
}
