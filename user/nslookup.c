// nslookup ИМЯ... — IPv4-адрес по имени (DNS-сервер — из DHCP)
#include "libbp.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        print("usage: nslookup <name>...\n");
        return 2;
    }
    net_info ni;
    netinfo(&ni);
    char dns[16];
    ip_format(ni.dns, dns);
    printf("server: %s\n", dns);
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        u32 ip;
        int r = resolve(argv[i], &ip);
        if (r < 0) {
            printf("%s: %s\n", argv[i], strerror(r));
            rc = 1;
            continue;
        }
        char a[16];
        ip_format(ip, a);
        printf("%s has address %s\n", argv[i], a);
    }
    return rc;
}
