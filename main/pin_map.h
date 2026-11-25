#pragma once
#include "driver/gpio.h"

#define I2C0_SDA             GPIO_NUM_1
#define I2C0_SCL             GPIO_NUM_2

#define AMOLED_TE            GPIO_NUM_5
#define AMOLED_RST           GPIO_NUM_6
#define AMOLED_CS            GPIO_NUM_7
#define AMOLED_CLK           GPIO_NUM_8
#define AMOLED_D0            GPIO_NUM_9
#define AMOLED_D1            GPIO_NUM_10
#define AMOLED_D2            GPIO_NUM_11
#define AMOLED_D3            GPIO_NUM_12
#define AMOLED_PWREN         GPIO_NUM_13

#define BUZZER_CTRL_PWM      GPIO_NUM_48
#define RGB_PWM              GPIO_NUM_38

#define IMU_IRQ              GPIO_NUM_14
#define PMIC_IRQ             GPIO_NUM_21
#define RTC_IRQ              GPIO_NUM_45
#define TP_IRQ               GPIO_NUM_4

#define TP_RST               GPIO_NUM_3

#define TF_CARD_DET          GPIO_NUM_46

#define SDIO_D0              GPIO_NUM_15
#define SDIO_CLK             GPIO_NUM_16
#define SDIO_CMD             GPIO_NUM_17

#define FREE_GPIO1           GPIO_NUM_42
#define FREE_GPIO2           GPIO_NUM_41
#define FREE_GPIO3           GPIO_NUM_40
#define FREE_GPIO4           GPIO_NUM_39
#define FREE_GPIO5           GPIO_NUM_18
/* Only FREE6..8 share the onboard 1-bit TF bus. */
#define FREE_GPIO6           SDIO_CMD
#define FREE_GPIO7           SDIO_CLK
#define FREE_GPIO8           SDIO_D0
