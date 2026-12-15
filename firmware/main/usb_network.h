#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"

#define USB_VBUS_GPIO GPIO_NUM_16

void usb_network_start(void);
void usb_network_recover(bool lms_online);
unsigned usb_network_session(void);
uint32_t usb_network_peer(void);
