#include "usb_network.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "dhcpserver/dhcpserver.h"
#include "class/net/net_device.h"
#include "device/usbd_pvt.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "lwip/esp_netif_net_stack.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_net.h"

static const char *TAG = "usb_network";
static atomic_uint usb_state;
static atomic_uint lease_address;
static atomic_bool received_frame;

enum {
    DHCP_GRACE_US = 12000000, LINK_DOWN_US = 1800000,
    ENUM_GRACE_US = 5000000, DEVICE_DOWN_US = 1200000, MAX_USB_REATTACHES = 2,
};

// Odd values are active USB sessions. Changing the value invalidates any old LMS reply.
unsigned usb_network_session(void)
{
    unsigned state = atomic_load(&usb_state);
    return (state & 1) && gpio_get_level(USB_VBUS_GPIO) ? state : 0;
}

uint32_t usb_network_peer(void)
{
    uint32_t address = atomic_load(&lease_address);
    return address ? address : ESP_IP4TOADDR(192, 168, 77, 2);
}

static void usb_event(tinyusb_event_t *event, void *arg)
{
    unsigned state = atomic_load(&usb_state);
    switch (event->id) {
    case TINYUSB_EVENT_ATTACHED:
        atomic_store(&lease_address, 0);
        atomic_store(&received_frame, false);
        atomic_store(&usb_state, (state | 1u) + 2u);
        ESP_LOGI(TAG, "USB device configured");
        break;
    case TINYUSB_EVENT_DETACHED:
        atomic_store(&usb_state, state & ~1u);
        atomic_store(&lease_address, 0);
        ESP_LOGI(TAG, "USB device detached");
        break;
    default:
        break;
    }
}

static void dhcp_lease(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_assigned_ip_to_client_t *lease = data;
    if (lease->esp_netif == arg && usb_network_session()) {
        atomic_store(&lease_address, lease->ip.addr);
        ESP_LOGI(TAG, "USB host address: " IPSTR, IP2STR(&lease->ip));
    }
}

static void notify_link_down(void *context)
{
    if (usb_network_session() == (uintptr_t)context && tud_mounted() && !atomic_load(&lease_address)) {
        ESP_LOGI(TAG, "No address or LMS response; lowering NCM carrier");
        tud_network_link_state(TINYUSB_PORT_FULL_SPEED_0, false);
    }
}

static void notify_link_up(void *context)
{
    if (usb_network_session() == (uintptr_t)context && tud_mounted()) {
        tud_network_link_state(TINYUSB_PORT_FULL_SPEED_0, true);
        ESP_LOGI(TAG, "NCM carrier raised");
    }
}

static void detach_usb(void *context)
{
    if (!gpio_get_level(USB_VBUS_GPIO)) return;
    atomic_fetch_and(&usb_state, ~1u);
    atomic_store(&lease_address, 0);
    tud_disconnect();
    ESP_LOGI(TAG, "Retrying USB enumeration (software disconnect)");
}

static void attach_usb(void *context)
{
    tud_connect();
}

void usb_network_recover(bool lms_online)
{
    enum { WAIT_ENUM, WAIT_IP, RAISE_AGAIN, WAIT_IP_AGAIN, REATTACH, DONE };
    static int phase;
    static unsigned watched_session;
    static unsigned attempts;
    static int64_t deadline;
    unsigned session = usb_network_session();
    int64_t now = esp_timer_get_time();
    bool vbus = gpio_get_level(USB_VBUS_GPIO);
    if (phase == REATTACH) {
        if (now < deadline) return;
        usbd_defer_func(attach_usb, NULL, false);
        phase = WAIT_ENUM;
        deadline = now + ENUM_GRACE_US;
        return;
    }
    if (!vbus) {
        attempts = 0;
        watched_session = 0;
        phase = WAIT_ENUM;
        deadline = 0;
        return;
    }
    if ((lms_online || atomic_load(&lease_address)) && phase != RAISE_AGAIN) {
        attempts = 0;
        phase = DONE;
        watched_session = session;
        return;
    }
    if (session && session != watched_session) {
        watched_session = session;
        phase = WAIT_IP;
        deadline = now + DHCP_GRACE_US;
    } else if (!session && (watched_session || !deadline)) {
        watched_session = 0;
        phase = WAIT_ENUM;
        deadline = now + ENUM_GRACE_US;
    }
    if (phase == DONE || now < deadline) return;

    // Update TinyUSB link and USB state in the USB task.
    void *context = (void *)(uintptr_t)session;
    switch (phase) {
    case RAISE_AGAIN:
        usbd_defer_func(notify_link_up, context, false);
        phase = WAIT_IP_AGAIN;
        deadline = now + DHCP_GRACE_US;
        break;
    case WAIT_IP:
        usbd_defer_func(notify_link_down, context, false);
        phase = RAISE_AGAIN;
        deadline = now + LINK_DOWN_US;
        break;
    case WAIT_IP_AGAIN:
    case WAIT_ENUM:
        if (attempts >= MAX_USB_REATTACHES) {
            ESP_LOGW(TAG, "USB network recovery exhausted; waiting for a new connection");
            phase = DONE;
            break;
        }
        ++attempts;
        usbd_defer_func(detach_usb, NULL, false);
        watched_session = 0;
        phase = REATTACH;
        deadline = now + DEVICE_DOWN_US;
        break;
    }
}

static bool is_dhcp(const void *buffer, size_t size)
{
    const uint8_t *bytes = buffer;
    if (size < 42 || bytes[12] != 0x08 || bytes[13] != 0x00 || bytes[23] != 17) return false;
    size_t udp = 14 + (bytes[14] & 0x0f) * 4;
    if (udp < 34 || size < udp + 8 || bytes[udp] || bytes[udp + 2]) return false;
    return (bytes[udp + 1] == 67 && bytes[udp + 3] == 68) ||
           (bytes[udp + 1] == 68 && bytes[udp + 3] == 67);
}

static esp_err_t ethernet_to_usb(void *handle, void *buffer, size_t size)
{
    bool dhcp = is_dhcp(buffer, size);
    esp_err_t result = tinyusb_net_send_sync(buffer, size, NULL, pdMS_TO_TICKS(100));
    if (dhcp) ESP_LOGI(TAG, "DHCP reply to USB: %s", esp_err_to_name(result));
    return result;
}

static esp_err_t usb_to_ethernet(void *buffer, uint16_t size, void *arg)
{
    if (size == 0) {
        return ESP_OK;
    }
    if (!atomic_exchange(&received_frame, true)) {
        ESP_LOGI(TAG, "First Ethernet frame received from USB host");
    }
    if (is_dhcp(buffer, size)) ESP_LOGI(TAG, "DHCP request received from USB host");
    void *frame = malloc(size);
    if (!frame) {
        return ESP_ERR_NO_MEM;
    }
    // TinyUSB owns the original frame, and esp-netif owns the copy.
    memcpy(frame, buffer, size);
    return esp_netif_receive(arg, frame, size, NULL);
}

static void free_ethernet_frame(void *handle, void *buffer)
{
    free(buffer);
}

void usb_network_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    const esp_netif_ip_info_t ip = {
        .ip.addr = ESP_IP4TOADDR(192, 168, 77, 1),
        .netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0),
    };
    const esp_netif_inherent_config_t base = {
        .flags = ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP,
        .ip_info = &ip,
        .if_key = "USB_NCM",
        .if_desc = "USB NCM",
    };
    const esp_netif_driver_ifconfig_t driver = {
        .handle = &usb_state,
        .transmit = ethernet_to_usb,
        .driver_free_rx_buffer = free_ethernet_frame,
    };
    const struct esp_netif_netstack_config stack = {
        .lwip.init_fn = ethernetif_init,
        .lwip.input_fn = ethernetif_input,
    };
    const esp_netif_config_t config = {
        .base = &base,
        .driver = &driver,
        .stack = &stack,
    };
    esp_netif_t *netif = esp_netif_new(&config);
    ESP_ERROR_CHECK(netif ? ESP_OK : ESP_ERR_NO_MEM);

    uint8_t controller_mac[6];
    ESP_ERROR_CHECK(esp_read_mac(controller_mac, ESP_MAC_BASE));
    controller_mac[0] = (controller_mac[0] & 0xfe) | 0x02;
    ESP_ERROR_CHECK(esp_netif_set_mac(netif, controller_mac));

    dhcps_lease_t pool = {
        .enable = true,
        .start_ip.addr = ESP_IP4TOADDR(192, 168, 77, 2),
        .end_ip.addr = ESP_IP4TOADDR(192, 168, 77, 8),
    };
    uint8_t omit = 0;
    ESP_ERROR_CHECK(esp_netif_dhcps_option(netif, ESP_NETIF_OP_SET, ESP_NETIF_REQUESTED_IP_ADDRESS,
                                          &pool, sizeof(pool)));
    ESP_ERROR_CHECK(esp_netif_dhcps_option(netif, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS,
                                          &omit, sizeof(omit)));
    ESP_ERROR_CHECK(esp_netif_dhcps_option(netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                                          &omit, sizeof(omit)));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, dhcp_lease, netif));
    esp_netif_action_start(netif, NULL, 0, NULL);

    tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG();
    usb.phy.self_powered = true;
    usb.phy.vbus_monitor_io = USB_VBUS_GPIO;
    usb.event_cb = usb_event;
    ESP_ERROR_CHECK(tinyusb_driver_install(&usb));

    tinyusb_net_config_t network = {
        .on_recv_callback = usb_to_ethernet,
        .user_context = netif,
    };
    memcpy(network.mac_addr, controller_mac, sizeof(controller_mac));
    network.mac_addr[5] ^= 1;
    ESP_ERROR_CHECK(tinyusb_net_init(&network));
    ESP_LOGI(TAG, "CDC-NCM ready at " IPSTR, IP2STR(&ip.ip));
}
