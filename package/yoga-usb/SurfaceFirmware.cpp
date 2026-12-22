// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SurfaceFirmware.h"
#include "YogaUsbTransport.h"
#include "usb_msc.h"
#include <IOKit/IOLib.h>

extern "C" bool yoga_bootlog_ready(void);

int surface_firmware_get(const char *name, uint8_t **data, size_t *size)
{
    *data = nullptr;
    *size = 0;
    if (!yogaUsbFirmwareRead(0, nullptr, 0)) return -1;
    for (unsigned n = 0; !yoga_bootlog_ready(); ++n) {      // the disk is up once the log is
        if (n == 60) return -2;
        IOSleep(1000);
    }
    constexpr uint32_t chunk = YOGA_USB_READ_BYTES / 4096;
    uint8_t *head = static_cast<uint8_t *>(IOMallocData(4096));
    if (!head) return -6;
    SurfaceFirmwareEntry entry = {};
    int result = yogaUsbFirmwareRead(0, head, 1) ? surface_firmware_find(head, name, &entry) : -5;
    IOFreeData(head, 4096);
    if (result) return result;
    const uint32_t blocks = (entry.bytes + 4095) / 4096;
    uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(blocks * 4096ul));
    if (!bytes) return -6;
    for (uint32_t done = 0; done < blocks && !result; done += chunk) {
        const uint32_t count = blocks - done < chunk ? blocks - done : chunk;
        if (!yogaUsbFirmwareRead(entry.block + done, bytes + done * 4096ul, count)) result = -5;
        else if (done / chunk % 16 == 15) IOSleep(1);       // the system reads from the same disk
    }
    if (!result && surface_firmware_sum(0, bytes, entry.bytes) != entry.sum) result = -5;
    if (result) {
        IOFreeData(bytes, blocks * 4096ul);
        return result;
    }
    *data = bytes;
    *size = entry.bytes;
    return 0;
}
