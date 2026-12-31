#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"

#include "controller.h"
#include "mouse.h"

#define NAME_PREFIX "slot-"
#define SLOT_US 1250
#define SUPERVISION_TIMEOUT 600 // 6 s, in 10 ms
#define MAX_LINKS 10

static char name[sizeof("mouse-0000")];
static uint8_t own_address_type;
static bool advertising_wanted;
static bool linked[MAX_LINKS];
static bool mouse;

static char wanted_peer[sizeof(name)];
static uint16_t wanted_interval;

static SemaphoreHandle_t update_done;
static volatile int update_status;
static SemaphoreHandle_t read_done;
static volatile int read_status;

// The latest of each on a link, for the commands that check them.
static volatile uint16_t controller_slot[MAX_LINKS];
static volatile uint16_t moved_by[MAX_LINKS];

void ble_store_config_init(void);
static int gap_event(struct ble_gap_event *event, void *arg);

static double milliseconds(uint16_t slots) {
    return slots * SLOT_US / 1000.0;
}

static void print_slots(const uint16_t *slots) {
    if (slots[0] == NO_SLOT) printf(" none");
    for (int i = 0; i < MAX_NAMED_SLOTS && slots[i] != NO_SLOT; i++) printf(" %u", slots[i]);
}

static void controller_events_task(void *arg) {
    controller_event_t event;
    while (true) {
        xQueueReceive(controller_events, &event, portMAX_DELAY);
        switch (event.type) {
        case REQUEST_SENT:
            if (event.link < MAX_LINKS) controller_slot[event.link] = event.controller_slot;
            printf("[%u] sent a request for %.2f ms, slots:", event.link, milliseconds(event.interval));
            print_slots(event.slots);
            if (event.controller_slot != event.slots[0]) printf(" (the controller had put %d)", (int16_t) event.controller_slot);
            printf("\n");
            break;
        case LINK_MOVED:
            if (event.link < MAX_LINKS) moved_by[event.link] = event.offset;
            printf("[%u] link moves by %u slots, interval %.2f ms, at event %u\n", event.link, event.offset,
                   milliseconds(event.interval), event.instant);
            break;
        }
    }
}

static int advertise(void) {
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .name = (uint8_t *) name,
        .name_len = strlen(name),
        .name_is_complete = 1,
    };
    if (mouse) mouse_describe(&fields);
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_ITVL_MS(30),
        .itvl_max = BLE_GAP_ADV_ITVL_MS(50),
    };
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc == 0) rc = ble_gap_adv_start(own_address_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    return rc == BLE_HS_EALREADY ? 0 : rc;
}

static void found(const struct ble_gap_disc_desc *report) {
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, report->data, report->length_data) != 0 || fields.name == NULL) return;
    if (fields.name_len != strlen(name) || memcmp(fields.name, wanted_peer, strlen(wanted_peer)) != 0) return;
    if (ble_gap_disc_cancel() != 0) return;

    printf("connecting to %.*s\n", fields.name_len, fields.name);
    struct ble_gap_conn_params params = {
        .scan_itvl = 0x10,
        .scan_window = 0x10,
        .itvl_min = wanted_interval,
        .itvl_max = wanted_interval,
        .supervision_timeout = SUPERVISION_TIMEOUT,
    };
    int rc = ble_gap_connect(own_address_type, &report->addr, 10000, &params, gap_event, NULL);
    if (rc != 0) printf("connecting failed: 0x%x\n", rc);
}

static int gap_event(struct ble_gap_event *event, void *arg) {
    struct ble_gap_conn_desc link;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        found(&event->disc);
        break;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        printf("no board found\n");
        break;
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            printf("connecting failed: 0x%x\n", event->connect.status);
        } else if (ble_gap_conn_find(event->connect.conn_handle, &link) == 0) {
            if (link.conn_handle < MAX_LINKS) linked[link.conn_handle] = true;
            printf("[%u] connected as %s, interval %.2f ms\n", link.conn_handle,
                   link.role == BLE_GAP_ROLE_MASTER ? "central" : "peripheral", milliseconds(link.conn_itvl));
        }
        if (advertising_wanted) advertise();
        if (mouse && event->connect.status == 0) ble_gap_security_initiate(event->connect.conn_handle);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        link = event->disconnect.conn;
        if (link.conn_handle < MAX_LINKS) linked[link.conn_handle] = false;
        printf("[%u] disconnected: 0x%x%s\n", link.conn_handle, event->disconnect.reason,
               event->disconnect.reason == BLE_HS_HCI_ERR(BLE_ERR_CONN_SPVN_TMO) ? " (timed out)" : "");
        update_status = BLE_HS_ENOTCONN;
        xSemaphoreGive(update_done);
        if (advertising_wanted) advertise();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        printf("[%u] encrypted: 0x%x\n", event->enc_change.conn_handle, event->enc_change.status);
        break;
    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ble_gap_conn_find(event->conn_update.conn_handle, &link) == 0) {
            printf("[%u] update finished: status 0x%x, interval %.2f ms, latency %u, timeout %u ms\n", link.conn_handle,
                   event->conn_update.status, milliseconds(link.conn_itvl), link.conn_latency, link.supervision_timeout * 10);
        }
        update_status = event->conn_update.status;
        xSemaphoreGive(update_done);
        break;
    default:
        break;
    }
    return 0;
}

// Asks for new timing and waits until the link has it.
static int request(uint16_t handle, uint16_t interval, uint16_t latency) {
    struct ble_gap_upd_params params = {
        .itvl_min = interval,
        .itvl_max = interval,
        .latency = latency,
        .supervision_timeout = SUPERVISION_TIMEOUT,
    };
    xSemaphoreTake(update_done, 0);
    int rc = ble_gap_update_params(handle, &params);
    if (rc != 0) return rc;
    if (!xSemaphoreTake(update_done, pdMS_TO_TICKS(40000))) return BLE_HS_ETIMEOUT;
    return update_status;
}

static int name_read(uint16_t handle, const struct ble_gatt_error *error, struct ble_gatt_attr *attribute, void *arg) {
    if (error->status == 0) return 0;
    read_status = error->status;
    xSemaphoreGive(read_done);
    return 0;
}

static int refused(uint16_t handle, const struct ble_gatt_error *error, struct ble_gatt_attr *attribute, void *arg) {
    bool answered = error->status == 0 || (error->status > BLE_HS_ERR_ATT_BASE && error->status < BLE_HS_ERR_HCI_BASE);
    read_status = answered ? BLE_HS_EDONE : error->status;
    xSemaphoreGive(read_done);
    return 0;
}

// Without a length, reads the peer's name. With one, writes that many bytes to an attribute that can't be written: the
// peer's refusal is the answer, and nothing changes there.
static int ask(uint16_t handle, int length) {
    static const uint8_t bytes[512];
    if (length > 0) return ble_gattc_write_flat(handle, 1, bytes, length, refused, NULL);
    return ble_gattc_read_by_uuid(handle, 1, 0xffff, BLE_UUID16_DECLARE(BLE_SVC_GAP_CHR_UUID16_DEVICE_NAME), name_read, NULL);
}

// Asks over and over, so that a link that stalls shows up as a slow answer.
static int ping(uint16_t handle, int duration_ms, int length) {
    int64_t start = esp_timer_get_time();
    int64_t slowest = 0, total = 0;
    int answers = 0, rc = 0;
    while (rc == 0 && esp_timer_get_time() - start < duration_ms * 1000LL) {
        int64_t asked = esp_timer_get_time();
        xSemaphoreTake(read_done, 0);
        rc = ask(handle, length);
        if (rc != 0) break;
        // ATT gives up on an answer after 30 s
        if (!xSemaphoreTake(read_done, pdMS_TO_TICKS(40000))) rc = BLE_HS_ETIMEOUT;
        else if (read_status != BLE_HS_EDONE) rc = read_status;

        int64_t took = esp_timer_get_time() - asked;
        if (took > slowest) slowest = took;
        if (rc != 0) break;
        total += took;
        answers++;
    }
    printf("[%u] %d answers, average %lld ms, slowest %lld ms", handle, answers, answers ? total / answers / 1000 : 0, slowest / 1000);
    if (rc != 0) printf(", then failed: 0x%x", rc);
    printf("\n");
    return rc;
}

static bool link_argument(int argc, char **argv, struct ble_gap_conn_desc *link) {
    if (argc >= 2 && ble_gap_conn_find(atoi(argv[1]), link) == 0) return true;
    printf("give the number of a link, see `status`\n");
    return false;
}

static uint16_t interval_argument(const char *text) {
    double slots = atof(text) * 1000 / SLOT_US;
    return slots >= 6 && slots <= 3200 ? (uint16_t) (slots + 0.5) : 0;
}

static int status_command(int argc, char **argv) {
    printf("this board is %s%s\n", name, ble_gap_adv_active() ? ", advertising" : "");
    for (int i = 0; i < MAX_LINKS; i++) {
        struct ble_gap_conn_desc link;
        if (!linked[i] || ble_gap_conn_find(i, &link) != 0) continue;
        printf("[%d] %s, interval %.2f ms (%u slots), timeout %u ms\n", i,
               link.role == BLE_GAP_ROLE_MASTER ? "central" : "peripheral", milliseconds(link.conn_itvl), link.conn_itvl,
               link.supervision_timeout * 10);
    }
    return 0;
}

static int advertise_command(int argc, char **argv) {
    advertising_wanted = argc < 2 || strcmp(argv[1], "off") != 0;
    int rc = advertising_wanted ? advertise() : ble_gap_adv_stop();
    printf("%s: 0x%x\n", advertising_wanted ? name : "advertising stopped", rc);
    return 0;
}

static int connect_command(int argc, char **argv) {
    wanted_interval = argc >= 2 ? interval_argument(argv[1]) : 24;
    if (wanted_interval == 0) {
        printf("usage: connect [ms] [board]\n");
        return 1;
    }
    snprintf(wanted_peer, sizeof(wanted_peer), "%s", argc >= 3 ? argv[2] : NAME_PREFIX);
    struct ble_gap_disc_params params = { .filter_duplicates = 1 };
    int rc = ble_gap_disc(own_address_type, 10000, &params, gap_event, NULL);
    if (rc != 0) printf("scanning failed: 0x%x\n", rc);
    return 0;
}

static int drop_command(int argc, char **argv) {
    struct ble_gap_conn_desc link;
    if (!link_argument(argc, argv, &link)) return 1;
    return ble_gap_terminate(link.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
}

static int slots_command(int argc, char **argv) {
    uint16_t slots[MAX_NAMED_SLOTS];
    if (argc < 2 || argc > 1 + MAX_NAMED_SLOTS) {
        printf("usage: slots auto | none | <slot> [slot...], up to %d\n", MAX_NAMED_SLOTS);
        return 1;
    }
    if (strcmp(argv[1], "auto") == 0) {
        controller_slots_auto();
    } else if (strcmp(argv[1], "none") == 0) {
        controller_slots_named(NULL, 0);
    } else {
        for (int i = 1; i < argc; i++) {
            char *end;
            unsigned long slot = strtoul(argv[i], &end, 10);
            if (*end != '\0' || slot >= 3200) {
                printf("not a slot: %s\n", argv[i]);
                return 1;
            }
            slots[i - 1] = slot;
        }
        controller_slots_named(slots, argc - 1);
    }
    return 0;
}

static int request_command(int argc, char **argv) {
    struct ble_gap_conn_desc link;
    if (!link_argument(argc, argv, &link)) return 1;
    uint16_t interval = argc >= 3 ? interval_argument(argv[2]) : link.conn_itvl;
    if (interval == 0) {
        printf("usage: request <link> [ms] [latency]\n");
        return 1;
    }
    int rc = request(link.conn_handle, interval, argc >= 4 ? atoi(argv[3]) : 0);
    if (rc != 0) printf("request failed: 0x%x\n", rc);
    return 0;
}

static int ping_command(int argc, char **argv) {
    struct ble_gap_conn_desc link;
    if (!link_argument(argc, argv, &link)) return 1;
    int length = argc >= 4 ? atoi(argv[3]) : 0;
    if (length < 0 || length > ble_att_mtu(link.conn_handle) - 3) {
        printf("give at most %d bytes on this link\n", ble_att_mtu(link.conn_handle) - 3);
        return 1;
    }
    ping(link.conn_handle, (argc >= 3 ? atoi(argv[2]) : 5) * 1000, length);
    return 0;
}

static int survey_command(int argc, char **argv) {
    struct ble_gap_conn_desc link;
    if (!link_argument(argc, argv, &link)) return 1;
    if (link.conn_handle >= MAX_LINKS) return 1;
    int count = argc >= 3 ? atoi(argv[2]) : 50;
    int *picked = calloc(link.conn_itvl, sizeof(int));
    if (picked == NULL) return 1;

    int named = 0, unnamed = 0, followed = 0, failed = 0;
    controller_slots_auto();
    for (int i = 0; i < count; i++) {
        controller_slot[link.conn_handle] = NO_SLOT;
        moved_by[link.conn_handle] = NO_SLOT;
        int rc = request(link.conn_handle, link.conn_itvl, link.conn_latency);
        if (rc == BLE_HS_ENOTCONN) break;
        uint16_t slot = controller_slot[link.conn_handle];
        if (rc != 0) failed++;
        else if (slot >= link.conn_itvl) unnamed++;
        else {
            named++;
            picked[slot]++;
            followed += moved_by[link.conn_handle] == slot;
        }
    }
    printf("\n%d requests named a slot, %d named none, %d failed; the link moved to the named slot %d times\n", named,
           unnamed, failed, followed);
    for (int i = 0; i < link.conn_itvl; i++) {
        if (picked[i] > 0) printf("  slot %2d: %d\n", i, picked[i]);
    }
    free(picked);
    return 0;
}

static int sweep_command(int argc, char **argv) {
    struct ble_gap_conn_desc link;
    if (!link_argument(argc, argv, &link)) return 1;
    int duration_ms = (argc >= 3 ? atoi(argv[2]) : 3) * 1000;
    const uint16_t next = 1;
    controller_slots_named(&next, 1);
    for (int i = 0; i < link.conn_itvl; i++) {
        printf("\nposition %d of %u\n", i, link.conn_itvl);
        if (ping(link.conn_handle, duration_ms, argc >= 4 ? atoi(argv[3]) : 0) != 0) break;
        int rc = request(link.conn_handle, link.conn_itvl, link.conn_latency);
        if (rc != 0) printf("request failed: 0x%x\n", rc);
        if (rc == BLE_HS_ENOTCONN) break;
    }
    controller_slots_auto();
    return 0;
}

static int mouse_command(int argc, char **argv) {
    nvs_handle_t storage;
    if (argc < 2 || nvs_open("slot", NVS_READWRITE, &storage) != ESP_OK) {
        printf("usage: mouse on | off\n");
        return 1;
    }
    ESP_ERROR_CHECK(nvs_set_u8(storage, "mouse", strcmp(argv[1], "on") == 0));
    ESP_ERROR_CHECK(nvs_commit(storage));
    nvs_close(storage);
    esp_restart();
}

static int restart_command(int argc, char **argv) {
    esp_restart();
}

static const esp_console_cmd_t commands[] = {
    { .command = "status", .help = "This board's name and its links", .func = status_command },
    { .command = "adv", .help = "Let centrals connect: adv [off]", .func = advertise_command },
    { .command = "connect", .help = "Connect to another board as its central: connect [ms] [board]", .func = connect_command },
    { .command = "drop", .help = "Disconnect: drop <link>", .func = drop_command },
    { .command = "slots", .help = "What later requests name: slots auto | none | <slot> [slot...]", .func = slots_command },
    { .command = "request", .help = "Ask for new timing: request <link> [ms] [latency]", .func = request_command },
    { .command = "ping", .help = "Time answers from the other side: ping <link> [seconds] [bytes]", .func = ping_command },
    { .command = "survey", .help = "Count the slots the controller picks by itself: survey <link> [requests]", .func = survey_command },
    { .command = "sweep", .help = "Move the link one slot at a time and ping at each: sweep <link> [seconds] [bytes]", .func = sweep_command },
    { .command = "mouse", .help = "Act as a Bluetooth mouse, after a restart: mouse on | off", .func = mouse_command },
    { .command = "restart", .help = "Restart this board", .func = restart_command },
};

static void on_sync(void) {
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &own_address_type));
    uint8_t address[6];
    ESP_ERROR_CHECK(ble_hs_id_copy_addr(own_address_type, address, NULL));
    if (mouse) {
        // A computer remembers a device's services by its address, so the mouse needs one of its own.
        address[5] |= 0xc0;
        ESP_ERROR_CHECK(ble_hs_id_set_rnd(address));
        own_address_type = BLE_OWN_ADDR_RANDOM;
    }
    snprintf(name, sizeof(name), "%s%02x%02x", mouse ? "mouse-" : NAME_PREFIX, address[1], address[0]);
    ble_svc_gap_device_name_set(name);
    printf("this board is %s, type `help` for the commands\n", name);
}

static void host_task(void *arg) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void app_main(void) {
    esp_err_t rc = nvs_flash_init();
    if (rc == ESP_ERR_NVS_NO_FREE_PAGES || rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        rc = nvs_flash_init();
    }
    ESP_ERROR_CHECK(rc);

    update_done = xSemaphoreCreateBinary();
    read_done = xSemaphoreCreateBinary();
    controller_hooks_init();
    xTaskCreate(controller_events_task, "events", 4096, NULL, configMAX_PRIORITIES - 5, NULL);

    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_svc_gap_init();
    nvs_handle_t storage;
    uint8_t stored = 0;
    if (nvs_open("slot", NVS_READONLY, &storage) == ESP_OK) {
        nvs_get_u8(storage, "mouse", &stored);
        nvs_close(storage);
    }
    mouse = stored;
    if (mouse) mouse_init();
    ble_store_config_init();
    nimble_port_freertos_init(host_task);

    esp_console_repl_t *repl;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "slot>";
    repl_config.task_stack_size = 6144;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t device = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&device, &repl_config, &repl));
#else
    esp_console_dev_uart_config_t device = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&device, &repl_config, &repl));
#endif
    esp_console_register_help_command();
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&commands[i]));
    }
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
