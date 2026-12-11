/**
 * @file usb_descriptors.c
 * @brief MJPEG configuration descriptors for the P4 and S31 factory USB devices.
 */
#include <stdio.h>
#include <string.h>
#include "factory_video.h"
#include "esp_mac.h"
#include "tusb.h"

#define VC_TERMINALS (TUD_VIDEO_DESC_CAMERA_TERM_LEN + TUD_VIDEO_DESC_OUTPUT_TERM_LEN)
#define VS_FORMAT \
    (TUD_VIDEO_DESC_CS_VS_FMT_MJPEG_LEN + TUD_VIDEO_DESC_CS_VS_FRM_MJPEG_CONT_LEN + \
     TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING_LEN)
#define FRAME_INTERVAL (10000000U / FACTORY_VIDEO_FPS)
#define VIDEO_EP 0x81

#if CONFIG_IDF_TARGET_ESP32S31
/* Alternate 0 stops the stream; alternate 1 reserves one packet per USB service interval. */
#define VIDEO_ALT0_ENDPOINTS 0
#define VIDEO_TRANSPORT_LEN (TUD_VIDEO_DESC_STD_VS_LEN + sizeof(tusb_desc_endpoint_t))
#define VIDEO_TRANSPORT(bulk_packet) \
    TUD_VIDEO_DESC_STD_VS(1, 1, 1, 0), \
    TUD_VIDEO_DESC_EP_ISO(VIDEO_EP, CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE, 1)
#else
#define VIDEO_ALT0_ENDPOINTS 1
#define VIDEO_TRANSPORT_LEN sizeof(tusb_desc_endpoint_t)
#define VIDEO_TRANSPORT(bulk_packet) TUD_VIDEO_DESC_EP_BULK(VIDEO_EP, bulk_packet, 0)
#endif

#define VIDEO_LENGTH \
    (TUD_VIDEO_DESC_IAD_LEN + TUD_VIDEO_DESC_STD_VC_LEN + TUD_VIDEO_DESC_CS_VC_LEN + 1 + VC_TERMINALS + \
     TUD_VIDEO_DESC_STD_VS_LEN + TUD_VIDEO_DESC_CS_VS_IN_LEN + 1 + VS_FORMAT + VIDEO_TRANSPORT_LEN)

#if CFG_TUD_CDC
#define INTERFACES 4
#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + VIDEO_LENGTH + TUD_CDC_DESC_LEN)
#define CDC_INTERFACES(packet) TUD_CDC_DESCRIPTOR(2, 0, 0x82, 8, 0x03, 0x83, packet),
#else
#define INTERFACES 2
#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + VIDEO_LENGTH)
#define CDC_INTERFACES(packet)
#endif

#define FACTORY_CONFIG(packet) \
    TUD_CONFIG_DESCRIPTOR(1, INTERFACES, 0, CONFIG_LEN, 0, 250), \
    TUD_VIDEO_DESC_IAD(0, 2, 0), \
    TUD_VIDEO_DESC_STD_VC(0, 0, 0), \
    TUD_VIDEO_DESC_CS_VC(0x0150, VC_TERMINALS, 27000000, 1), \
    TUD_VIDEO_DESC_CAMERA_TERM(1, 0, 0, 0, 0, 0, 0), \
    TUD_VIDEO_DESC_OUTPUT_TERM(2, VIDEO_TT_STREAMING, 0, 1, 0), \
    TUD_VIDEO_DESC_STD_VS(1, 0, VIDEO_ALT0_ENDPOINTS, 0), \
    TUD_VIDEO_DESC_CS_VS_INPUT(1, VS_FORMAT, VIDEO_EP, 0, 2, 0, 0, 0, 0), \
    TUD_VIDEO_DESC_CS_VS_FMT_MJPEG(1, 1, 0, 1, 0, 0, 0, 0), \
    TUD_VIDEO_DESC_CS_VS_FRM_MJPEG_CONT(1, 0, FACTORY_VIDEO_WIDTH, FACTORY_VIDEO_HEIGHT, \
        FACTORY_VIDEO_WIDTH * FACTORY_VIDEO_HEIGHT, FACTORY_JPEG_CAPACITY * 8U * FACTORY_VIDEO_FPS, \
        FACTORY_JPEG_CAPACITY, FRAME_INTERVAL, FRAME_INTERVAL, FRAME_INTERVAL, FRAME_INTERVAL), \
    TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING(1, 1, 4), \
    VIDEO_TRANSPORT(packet), \
    CDC_INTERFACES(packet)

static const uint8_t s_high_speed[] = {FACTORY_CONFIG(512)};
static const uint8_t s_full_speed[] = {FACTORY_CONFIG(64)};
_Static_assert(sizeof(s_high_speed) == CONFIG_LEN, "USB configuration length");
static const tusb_desc_device_t s_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = 2,
    .bDeviceProtocol = 1,
    .bMaxPacketSize0 = 64,
    .idVendor = CONFIG_WT_FACTORY_USB_VID,
    .idProduct = CONFIG_WT_FACTORY_USB_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

const uint8_t *tud_descriptor_device_cb(void)
{
    return (const uint8_t *)&s_device;
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return tud_speed_get() == TUSB_SPEED_HIGH ? s_high_speed : s_full_speed;
}

const uint8_t *tud_descriptor_device_qualifier_cb(void)
{
    static const uint8_t qualifier[] = {10, TUSB_DESC_DEVICE_QUALIFIER, 0, 2, TUSB_CLASS_MISC, 2, 1, 64, 1,
                                        0};
    return qualifier;
}

const uint8_t *tud_descriptor_other_speed_configuration_cb(uint8_t index)
{
    (void)index;
    static uint8_t other[CONFIG_LEN];
    memcpy(other, tud_speed_get() == TUSB_SPEED_HIGH ? s_full_speed : s_high_speed, sizeof(other));
    other[1] = TUSB_DESC_OTHER_SPEED_CONFIG;
    return other;
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t language)
{
    (void)language;
    static uint16_t desc[32];
    static char serial[13];
    const char *strings[] = {"", "Wireless-Tag", "Wireless-Tag Camera", serial};
    if (index >= sizeof(strings) / sizeof(strings[0])) {
        return NULL;
    }
    if (index == 0) {
        desc[0] = (TUSB_DESC_STRING << 8) | 4;
        desc[1] = 0x0409;
        return desc;
    }
    if (index == 3 && !serial[0]) {
        uint8_t mac[6];
        if (esp_efuse_mac_get_default(mac) != ESP_OK) {
            return NULL;
        }
        snprintf(serial, sizeof(serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4],
                 mac[5]);
    }
    size_t len = strlen(strings[index]);
    desc[0] = (TUSB_DESC_STRING << 8) | (2 + 2 * len);
    for (size_t i = 0; i < len; ++i) {
        desc[i + 1] = (uint8_t)strings[index][i];
    }
    return desc;
}
