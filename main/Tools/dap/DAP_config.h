#pragma once

#include <stdint.h>
#include "sdkconfig.h"
#include "compiler.h"
#include "opal_dap_board.h"

#define CPU_CLOCK                (CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000U)
#define IO_PORT_WRITE_CYCLES     1U
#define DAP_SWD                  1
#define DAP_JTAG                 0
#define DAP_JTAG_DEV_CNT          1U
#define DAP_DEFAULT_PORT          1U
#define DAP_DEFAULT_SWJ_CLOCK     1000000U
#define DAP_PACKET_SIZE           64U
#define DAP_PACKET_COUNT         1U
#define DAP_UART                 0
#define DAP_UART_USB_COM_PORT    0
#define SWO_UART                 0
#define SWO_MANCHESTER           0
#define SWO_STREAM               0
#define TIMESTAMP_CLOCK           0U
#define TARGET_FIXED             0

#define DAP_SETUP()              ((void)0)
#define RESET_TARGET()           0U
#define TIMESTAMP_GET()          0U
#define LED_CONNECTED_OUT(bit)   ((void)(bit))
#define LED_RUNNING_OUT(bit)     ((void)(bit))
#define PORT_SWD_SETUP()         opal_dap_swd_connect()
#define PORT_OFF()               opal_dap_swd_disconnect()
#define PIN_SWCLK_TCK_SET()      opal_dap_swd_clock(1)
#define PIN_SWCLK_TCK_CLR()      opal_dap_swd_clock(0)
#define PIN_SWCLK_TCK_IN()       opal_dap_swd_clock_input()
#define PIN_SWDIO_TMS_SET()      opal_dap_swd_write(1)
#define PIN_SWDIO_TMS_CLR()      opal_dap_swd_write(0)
#define PIN_SWDIO_TMS_IN()       opal_dap_swd_read()
#define PIN_SWDIO_IN()           opal_dap_swd_read()
#define PIN_SWDIO_OUT(bit)       opal_dap_swd_write((bit) & 1U)
#define PIN_SWDIO_OUT_ENABLE()   opal_dap_swd_direction(true)
#define PIN_SWDIO_OUT_DISABLE()  opal_dap_swd_direction(false)
#define PIN_TDI_OUT(bit)         ((void)(bit))
#define PIN_nTRST_OUT(bit)       ((void)(bit))
#define PIN_nRESET_OUT(bit)      ((void)(bit))
#define PIN_TDI_IN()             0U
#define PIN_TDO_IN()             0U
#define PIN_nTRST_IN()           0U
#define PIN_nRESET_IN()          0U

static inline uint8_t opal_dap_unused_string(char *buffer)
{
    (void)buffer;
    return 0;
}

/* The checked dispatcher answers all public DAP_Info packets. */
#define DAP_GetVendorString                 opal_dap_unused_string
#define DAP_GetProductString                opal_dap_unused_string
#define DAP_GetSerNumString                 opal_dap_unused_string
#define DAP_GetTargetDeviceVendorString     opal_dap_unused_string
#define DAP_GetTargetDeviceNameString       opal_dap_unused_string
#define DAP_GetTargetBoardVendorString      opal_dap_unused_string
#define DAP_GetTargetBoardNameString        opal_dap_unused_string
#define DAP_GetProductFirmwareVersionString opal_dap_unused_string
