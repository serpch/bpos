// ============================================
// BpOS — минимальный доступ к PCI (механизм #1: порты 0xCF8/0xCFC)
// ============================================

#include "pci.h"
#include "io.h"

#define PCI_ADDR 0xCF8
#define PCI_DATA 0xCFC

u32 pci_read32(u8 bus, u8 dev, u8 func, u8 off) {
    u32 addr = 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11)
             | ((u32)func << 8) | (off & 0xFC);
    outl(PCI_ADDR, addr);
    return inl(PCI_DATA);
}

u32 pci_find_bar0(u16 vendor, u16 device) {
    for (u8 dev = 0; dev < 32; dev++) {
        u32 id = pci_read32(0, dev, 0, 0x00);
        if ((id & 0xFFFF) == vendor && (id >> 16) == device)
            return pci_read32(0, dev, 0, 0x10) & ~0xFu;
    }
    return 0;
}

void pci_write32(u8 bus, u8 dev, u8 func, u8 off, u32 value) {
    u32 addr = 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11)
             | ((u32)func << 8) | (off & 0xFC);
    outl(PCI_ADDR, addr);
    outl(PCI_DATA, value);
}

// номер слота устройства vendor:device на шине 0 или -1
int pci_find(u16 vendor, u16 device) {
    for (u8 dev = 0; dev < 32; dev++) {
        u32 id = pci_read32(0, dev, 0, 0x00);
        if ((id & 0xFFFF) == vendor && (id >> 16) == device)
            return dev;
    }
    return -1;
}
