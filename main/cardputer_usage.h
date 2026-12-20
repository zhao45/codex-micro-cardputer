#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "usb/usage_hid.h"

struct usage_display_t {
    char period[12] = "--";
    char remaining[6] = "--";
    char reset[16] = "--";
    int64_t expires_us = 0;
};

// Payload after report ID: CQU1, LE minutes, percent left, MM DD hh mm,
// LE lifetime in seconds, reserved byte. Zero minutes explicitly clears the LCD.
static inline bool decode_usage(const uint8_t *data, uint16_t len, int64_t now,
                                usage_display_t &out)
{
    if (!data || len != USAGE_PAYLOAD_SIZE || memcmp(data, "CQU1", 4) || data[15]) return false;
    uint32_t minutes = 0;
    for (unsigned i = 0; i < 4; ++i) minutes |= uint32_t(data[4 + i]) << (8 * i);
    usage_display_t next;
    if (!minutes) {
        out = next;
        return true;
    }
    const unsigned left = data[8], month = data[9], day = data[10];
    const unsigned hour = data[11], minute = data[12], ttl = data[13] | (data[14] << 8);
    if (left > 100 || ttl == 0 || ttl > 420) return false;
    if (month || day || hour || minute) {
        static const unsigned days[] = {0,31,29,31,30,31,30,31,31,30,31,30,31};
        if (!month || month > 12 || !day || day > days[month] || hour > 23 || minute > 59)
            return false;
        snprintf(next.reset, sizeof(next.reset), "%02u/%02u %02u:%02u", month, day, hour, minute);
    }
    unsigned n = minutes;
    char unit = 'M';
    if (minutes % 10080 == 0) { n = minutes / 10080; unit = 'W'; }
    else if (minutes % 1440 == 0) { n = minutes / 1440; unit = 'D'; }
    else if (minutes % 60 == 0) { n = minutes / 60; unit = 'H'; }
    if (n > 99999) return false;
    snprintf(next.period, sizeof(next.period), "%u%c", n, unit);
    snprintf(next.remaining, sizeof(next.remaining), "%u%%", left);
    next.expires_us = now + int64_t(ttl) * 1000000;
    out = next;
    return true;
}
