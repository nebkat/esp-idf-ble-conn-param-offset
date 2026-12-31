#include "mouse.h"

#include "host/ble_gatt.h"

#define HID_SERVICE 0x1812
#define APPEARANCE_MOUSE 0x03c2

static const uint8_t report_map[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, // Generic Desktop, Mouse, Application
    0x85, 0x01, 0x09, 0x01, 0xa1, 0x00, // Report 1, Pointer, Physical
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, // 3 buttons
    0x95, 0x01, 0x75, 0x05, 0x81, 0x03, // padding
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06, // X, Y
    0xc0, 0xc0,
};
static const uint8_t hid_information[] = { 0x11, 0x01, 0x00, 0x03 };
static const uint8_t report_reference[] = { 0x01, 0x01 };
static const uint8_t pnp_id[] = { 0x02, 0x3a, 0x30, 0x01, 0x40, 0x00, 0x01 };
static uint8_t protocol_mode = 1;
static int8_t report[3];
static uint16_t report_handle;

struct value {
    const void *data;
    uint16_t length;
};
#define VALUE(x) (&(struct value) { x, sizeof(x) })

static int access_value(uint16_t link, uint16_t attribute, struct ble_gatt_access_ctxt *context, void *arg) {
    const struct value *value = arg;
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return 0;
    return os_mbuf_append(context->om, value->data, value->length) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

#define READ_PAIRED (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180a),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(0x2a50), .access_cb = access_value, .arg = VALUE(pnp_id), .flags = BLE_GATT_CHR_F_READ },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(HID_SERVICE),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(0x2a4a), .access_cb = access_value, .arg = VALUE(hid_information), .flags = READ_PAIRED },
            { .uuid = BLE_UUID16_DECLARE(0x2a4b), .access_cb = access_value, .arg = VALUE(report_map), .flags = READ_PAIRED },
            { .uuid = BLE_UUID16_DECLARE(0x2a4c), .access_cb = access_value, .arg = VALUE(report), .flags = BLE_GATT_CHR_F_WRITE_NO_RSP },
            { .uuid = BLE_UUID16_DECLARE(0x2a4e), .access_cb = access_value, .arg = &(struct value) { &protocol_mode, 1 }, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP },
            {
                .uuid = BLE_UUID16_DECLARE(0x2a4d),
                .access_cb = access_value,
                .arg = VALUE(report),
                .flags = READ_PAIRED | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &report_handle,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(0x2908), .access_cb = access_value, .arg = VALUE(report_reference), .att_flags = BLE_ATT_F_READ },
                    { 0 },
                },
            },
            { 0 },
        },
    },
    { 0 },
};

void mouse_init(void) {
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ESP_ERROR_CHECK(ble_gatts_count_cfg(services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(services));
}

void mouse_describe(struct ble_hs_adv_fields *fields) {
    static const ble_uuid16_t hid = BLE_UUID16_INIT(HID_SERVICE);
    fields->appearance = APPEARANCE_MOUSE;
    fields->appearance_is_present = 1;
    fields->uuids16 = &hid;
    fields->num_uuids16 = 1;
    fields->uuids16_is_complete = 1;
}
