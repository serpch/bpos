#ifndef BPOS_PCI_H
#define BPOS_PCI_H

#include "types.h"

u32 pci_read32(u8 bus, u8 dev, u8 func, u8 off);
// найти устройство vendor:device на шине 0; вернуть BAR0 (без флагов) или 0
u32 pci_find_bar0(u16 vendor, u16 device);
void pci_write32(u8 bus, u8 dev, u8 func, u8 off, u32 value);
int  pci_find(u16 vendor, u16 device);  // слот на шине 0 или -1

#endif
