#pragma once

#include "host/ble_hs.h"

// Registers the services of a Bluetooth mouse and lets a computer pair with it. Before the host starts.
void mouse_init(void);
void mouse_describe(struct ble_hs_adv_fields *fields);
