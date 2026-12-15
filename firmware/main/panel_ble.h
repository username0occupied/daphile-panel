#pragma once

typedef enum {
    PANEL_BLE_OFF, PANEL_BLE_STARTING, PANEL_BLE_AVAILABLE,
    PANEL_BLE_PAIRING, PANEL_BLE_CONNECTED, PANEL_BLE_ERROR,
} panel_ble_state_t;

void panel_ble_start(void);
void panel_ble_toggle(void);
panel_ble_state_t panel_ble_state(void);
// -1 when there is no pairing code on screen.
int panel_ble_passkey(void);
