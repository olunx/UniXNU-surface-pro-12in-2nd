// SPDX-License-Identifier: MIT
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>

bool yogaUsbStart(const char **reason);
bool yogaUsbRootRange(uint64_t *first, uint64_t *last, const char **reason);
IOReturn yogaUsbRead4k(uint8_t lun, uint64_t lba, uint32_t blocks, void *buffer);
bool yogaUsbLogOpen(uint64_t lba, uint32_t blocks, const uint8_t identity[16]);
bool yogaUsbLogLock(bool panic, bool queue = false);
void yogaUsbLogUnlock(bool panic);
bool yogaUsbLogRead(uint32_t block, uint8_t *bytes, uint32_t count);
bool yogaUsbLogWrite(uint32_t block, const uint8_t *bytes, uint32_t count);
bool yogaUsbLogSync();
// The Data partition (surface-data=): the persistent store's window, in 4096-byte blocks from its start.
bool yogaUsbDataConfigured();
bool yogaUsbDataOpen(uint64_t blocks, const char **why);
bool yogaUsbDataFresh();
bool yogaUsbDataIO(bool write, uint64_t block, uint8_t *data, uint64_t count);
bool yogaUsbDataSync();
// The last thing before the machine goes off: the disk writes its cache out, if the bus can still be had.
void yogaUsbBeforePowerOff();
void surfacePowerInstall();
void yogaSampleReport();
uint64_t yogaWriterProgress();
bool yogaCriticalPending();
void yogaSampleProgress(uint64_t report, uint8_t phase);
