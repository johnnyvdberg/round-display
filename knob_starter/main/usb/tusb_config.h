/* tusb_config.h — TinyUSB configuration for USB drive mode (usbdisk.c): one MSC interface,
 * device mode, full speed on the S3's internal PHY. main/CMakeLists.txt puts this folder on
 * TinyUSB's include path. */
#pragma once

#define CFG_TUSB_RHPORT0_MODE       (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#define CFG_TUSB_OS                 OPT_OS_FREERTOS
#define CFG_TUD_DWC2_SLAVE_ENABLE   1
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN          TU_ATTR_ALIGNED(4)
#define CFG_TUSB_DEBUG              0
#define CFG_TUD_ENDPOINT0_SIZE      64

#define CFG_TUD_MSC                 1
/* Transfer buffer: 8 sectors per SD command. Lives in internal RAM, so SDMMC can DMA from it. */
#define CFG_TUD_MSC_EP_BUFSIZE      (8 * 512)
