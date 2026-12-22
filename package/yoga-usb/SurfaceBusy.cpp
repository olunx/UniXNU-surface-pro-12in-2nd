// SPDX-License-Identifier: MIT
// Which IOKit services have not finished matching. The system's network configuration gives a new interface its name only once IOKit is
// quiet, and other services wait for that too (UniXNU-sheng notes the same in package/LegacyDisplayProbe.cpp: en0 named after 240 s). In
// boot 15 of 2026-12-22 the modem's interface was published and never named, and the log could not say whether IOKit was quiet.
// One line when the busy count or the set of busy leaves changes, looked at with every fourth status report (about every 16 s) for the
// first ten minutes. Class names only. A busy leaf is a busy service none of whose children is busy: where the matching is stuck.
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>

extern "C" void surface_busy_report(unsigned report)
{
    static uint32_t lastBusy = ~0u;
    static char last[240];
    if (report % 4 || report > 160) return;
    IOService *root = IOService::getServiceRoot();
    const uint32_t busy = root ? root->getBusyState() : 0;
    char line[240];
    int at = 0;
    unsigned leaves = 0;
    line[0] = 0;
    if (busy) {
        if (IORegistryIterator *all = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively)) {
            while (OSObject *object = all->getNextObject()) {
                IOService *service = OSDynamicCast(IOService, object);
                if (!service || !service->getBusyState()) continue;
                bool below = false;
                if (OSIterator *children = service->getChildIterator(gIOServicePlane)) {
                    while (OSObject *child = children->getNextObject()) {
                        IOService *c = OSDynamicCast(IOService, child);
                        if (c && c->getBusyState()) { below = true; break; }
                    }
                    children->release();
                }
                if (below) continue;
                if (leaves++ < 5 && at < static_cast<int>(sizeof(line)) - 64)
                    at += snprintf(line + at, sizeof(line) - static_cast<size_t>(at), " %s(%u)", service->getMetaClass()->getClassName(), unsigned(service->getBusyState()));
            }
            all->release();
        }
    }
    if (busy == lastBusy && !strncmp(line, last, sizeof(last))) return;
    lastBusy = busy;
    strlcpy(last, line, sizeof(last));
    IOLog("Surface IOKit: busy %u, %u leaves:%s\n", busy, leaves, busy ? line : " quiet");
}
