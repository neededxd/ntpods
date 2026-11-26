// SPDX-License-Identifier: MIT
#include <string.h>
#include "tusb.h"
#include "pico/unique_id.h"
#include "usb_descriptors.h"

static const tusb_desc_device_t device = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200, .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON, .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = 64, .idVendor = 0xcafe, .idProduct = 0x4012,
    .bcdDevice = 0x0100, .iManufacturer = 1, .iProduct = 2,
    .iSerialNumber = 3, .bNumConfigurations = 1
};
#define CONFIG_LENGTH (TUD_CONFIG_DESC_LEN + 2*TUD_CDC_DESC_LEN + TUD_AUDIO_HEADSET_STEREO_DESC_LEN)
static const uint8_t configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_LENGTH, 0, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_HCI, 6, 0x81, 8, 0x02, 0x82, 64),
    TUD_CDC_DESCRIPTOR(ITF_NUM_PCM, 7, 0x83, 8, 0x04, 0x84, 64),
    TUD_AUDIO_HEADSET_STEREO_DESCRIPTOR(4, 0x05, 0x85, 0x86)
};
TU_VERIFY_STATIC(sizeof(configuration) == CONFIG_LENGTH, "USB descriptor length mismatch");
uint8_t const *tud_descriptor_device_cb(void) { return (const uint8_t *)&device; }
uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    return index == 0 ? configuration : NULL;
}
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t result[64];
    static char serial[2*PICO_UNIQUE_BOARD_ID_SIZE_BYTES+1];
    const char *strings[] = {NULL, "NTPods", "NTPods IF820", serial,
        "NTPods IF820 Audio", "NTPods IF820 Audio", "NTPods IF820 HCI", "NTPods IF820 PCM"};
    if (index == 0) { result[0] = 0x0304; result[1] = 0x0409; return result; }
    if (index >= sizeof(strings)/sizeof(strings[0])) return NULL;
    if (index == 3) pico_get_unique_board_id_string(serial, sizeof(serial));
    size_t n = strlen(strings[index]);
    if (n > 63) n = 63;
    result[0] = (uint16_t)(0x0300 | (2*n+2));
    for (size_t i=0;i<n;i++) result[i+1] = (uint8_t)strings[index][i];
    return result;
}
