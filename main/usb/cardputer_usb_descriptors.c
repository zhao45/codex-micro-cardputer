#include <string.h>

#include "codex_control_transport.h"
#include "tusb.h"
#include "usage_hid.h"
#include "uac_descriptors.h"

enum {
    ITF_NUM_AUDIO_CONTROL = 0,
    ITF_NUM_AUDIO_STREAMING_MIC,
    ITF_NUM_CODEX_HID,
    ITF_NUM_USAGE,
    ITF_NUM_TOTAL,
};

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
    STRID_MICROPHONE,
    STRID_CODEX_HID,
    STRID_USAGE,
};

#define CODEX_VID 0x303A
#define CODEX_PID 0x8360
#define EPNUM_AUDIO_OUT 0x01
#define EPNUM_AUDIO_IN 0x82
#define EPNUM_AUDIO_FB 0x81
#define EPNUM_HID_OUT 0x03
#define EPNUM_HID_IN 0x83
#define CONFIG_TOTAL_LEN \
    (TUD_CONFIG_DESC_LEN + TUD_AUDIO_DEVICE_DESC_LEN + TUD_HID_INOUT_DESC_LEN + TUD_HID_DESC_LEN)

static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = CODEX_VID,
    .idProduct = CODEX_PID,
    .bcdDevice = 0x0401,
    .iManufacturer = STRID_MANUFACTURER,
    .iProduct = STRID_PRODUCT,
    .iSerialNumber = STRID_SERIAL,
    .bNumConfigurations = 1,
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

// Separate vendor page 0xFF42. Quota updates must never claim Codex USB priority.
static const uint8_t usage_report[] = {
    0x06, 0x42, 0xFF, 0x09, 0x01, 0xA1, 0x01,  // Application collection
    0x85, USAGE_REPORT_ID, 0x15, 0, 0x26, 0xFF, 0x00,
    0x75, 8, 0x95, USAGE_PAYLOAD_SIZE, 0x09, 0x02, 0xB1, 0x02, // Feature
    0xC0,
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    if (instance == USAGE_HID_INSTANCE) return usage_report;
    const codex_transport_profile_t *profile = codex_control_transport_profile();
    return profile->report_map;
}

static uint8_t desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_AUDIO_DESCRIPTOR(ITF_NUM_AUDIO_CONTROL, STRID_MICROPHONE,
                         EPNUM_AUDIO_OUT, EPNUM_AUDIO_IN, EPNUM_AUDIO_FB),
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_CODEX_HID, STRID_CODEX_HID,
                             HID_ITF_PROTOCOL_NONE,
                             0,
                             EPNUM_HID_OUT, EPNUM_HID_IN,
                             CFG_TUD_HID_EP_BUFSIZE, 4),
    TUD_HID_DESCRIPTOR(ITF_NUM_USAGE, STRID_USAGE, HID_ITF_PROTOCOL_NONE,
                       sizeof(usage_report), 0x84, 16, 32),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    const codex_transport_profile_t *profile = codex_control_transport_profile();
    if (profile->report_map == NULL || profile->report_map_size == 0 ||
        profile->report_map_size > UINT16_MAX) {
        return NULL;
    }

    // TUD_HID_INOUT_DESCRIPTOR starts with a standard interface descriptor,
    // followed by the HID descriptor. Patch wDescriptorLength from the shared
    // transport profile so the USB descriptor cannot drift from the report map.
    const size_t hid_descriptor_offset =
        TUD_CONFIG_DESC_LEN + TUD_AUDIO_DEVICE_DESC_LEN + sizeof(tusb_desc_interface_t);
    const size_t report_length_offset = hid_descriptor_offset + 7;
    desc_configuration[report_length_offset] =
        (uint8_t)(profile->report_map_size & 0xff);
    desc_configuration[report_length_offset + 1] =
        (uint8_t)(profile->report_map_size >> 8);
    return desc_configuration;
}

static const char *const string_desc_arr[] = {
    (const char[]){0x09, 0x04},
    "Community Project",
    "Codex Micro (Cardputer)",
    "CARDPUTER-ADV",
    "Cardputer ADV Microphone",
    "Codex Micro",
    "Cardputer Usage",
};

static uint16_t desc_string[32];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    uint8_t count;
    if (index == STRID_LANGID) {
        memcpy(&desc_string[1], string_desc_arr[0], 2);
        count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) return NULL;
        const char *string = string_desc_arr[index];
        count = (uint8_t)strlen(string);
        if (count > 31) count = 31;
        for (uint8_t i = 0; i < count; ++i) desc_string[1 + i] = string[i];
    }
    desc_string[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * count + 2));
    return desc_string;
}
