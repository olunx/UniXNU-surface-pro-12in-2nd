// SPDX-License-Identifier: MIT
#pragma once

#include <IOKit/IOReturn.h>
#include <stdint.h>

bool yogaUsbStart(const char **reason);
bool yogaUsbRootRange(uint64_t *first, uint64_t *last, const char **reason);
IOReturn yogaUsbRead4k(uint8_t lun, uint64_t lba, uint32_t blocks, void *buffer);
// known: how many bytes of the identity are given (16, or 4 with surface-logs=).
bool yogaUsbLogOpen(uint64_t lba, uint32_t blocks, const uint8_t *identity, unsigned known = 16);
// surface-logs=<first sector>,<regions>,<first 4 bytes of the disk's identity>: the logs, 1 GiB further on the wireless firmware image.
bool yogaUsbLogsArgument(uint64_t *first, unsigned *count, uint8_t identity[4]);
bool yogaUsbInnerLogs(uint64_t *first, unsigned *count, uint8_t identity[4]);     // the same in a start from the internal disk; false in any other
bool yogaUsbLogLock(bool panic, bool queue = false);
void yogaUsbLogUnlock(bool panic);
bool yogaUsbLogRead(uint32_t block, uint8_t *bytes, uint32_t count);
bool yogaUsbLogWrite(uint32_t block, const uint8_t *bytes, uint32_t count);
bool yogaUsbLogSync();
// The wireless firmware image, read only. count 0 asks whether there is a surface-logs argument to find it by.
bool yogaUsbFirmwareRead(uint32_t block, uint8_t *bytes, uint32_t count);
// The sensors' register, 1 MiB in partition 4 (1.5 GiB from its start); never on the internal disk.
bool yogaUsbSensorsRead(uint32_t block, uint8_t *bytes, uint32_t count);
bool yogaUsbSensorsWrite(uint32_t block, const uint8_t *bytes, uint32_t count);
// The Data partition (surface-data=): the persistent store's window, in 4096-byte blocks from its start.
bool yogaUsbDataConfigured();
bool yogaUsbDataOpen(uint64_t blocks, const char **why);
bool yogaUsbDataFresh();
bool yogaUsbDataIO(bool write, uint64_t block, uint8_t *data, uint64_t count);
bool yogaUsbDataSync();
// The last thing before the machine goes off: the disk writes its cache out, if the bus can still be had.
void yogaUsbBeforePowerOff();
void surfacePowerInstall();
void surfaceIdleInstall();      // SurfaceIdle.cpp: idle cores in the firmware's retention state, when asked for
void yogaSampleReport();
uint64_t yogaWriterProgress();
bool yogaCriticalPending();
void yogaSampleProgress(uint64_t report, uint8_t phase);
