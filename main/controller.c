// Shows and changes the time slots in LL_CONNECTION_PARAM_REQ, which the controller has no API for.
// These functions are in the closed controller library or the ROM, so they are wrapped at link time
// (-Wl,--wrap in CMakeLists.txt).

#include "controller.h"

#include <stdbool.h>
#include <string.h>

#define LL_CONNECTION_PARAM_REQ 0x0f

// The PDU as the controller holds it in memory: the fields of the specification, naturally aligned.
typedef struct {
    uint8_t opcode;
    uint16_t interval_min;
    uint16_t interval_max;
    uint16_t latency;
    uint16_t timeout;
    uint8_t preferred_periodicity;
    uint16_t reference_event;
    uint16_t offsets[MAX_NAMED_SLOTS];
} connection_param_req_t;
_Static_assert(offsetof(connection_param_req_t, offsets) == 14, "layout");
_Static_assert(sizeof(connection_param_req_t) == 26, "layout");

QueueHandle_t controller_events;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bool automatic = true;
static uint16_t named_slots[MAX_NAMED_SLOTS];

void __real_r_llc_llcp_send_eco(uint8_t link, void *pdu, void *callback);
uint8_t __real_r_lld_con_param_update(uint8_t link, uint8_t window_size, uint16_t window_offset, uint16_t interval,
                                      uint16_t latency, uint16_t timeout, uint16_t instant);

void controller_hooks_init(void) {
    controller_events = xQueueCreate(32, sizeof(controller_event_t));
    configASSERT(controller_events);
}

void controller_slots_auto(void) {
    portENTER_CRITICAL(&lock);
    automatic = true;
    portEXIT_CRITICAL(&lock);
}

void controller_slots_named(const uint16_t *slots, size_t count) {
    portENTER_CRITICAL(&lock);
    automatic = false;
    for (size_t i = 0; i < MAX_NAMED_SLOTS; i++) named_slots[i] = i < count ? slots[i] : NO_SLOT;
    portEXIT_CRITICAL(&lock);
}

static void report(const controller_event_t *event) {
    if (xPortInIsrContext()) xQueueSendFromISR(controller_events, event, NULL);
    else xQueueSend(controller_events, event, 0);
}

void __wrap_r_llc_llcp_send_eco(uint8_t link, void *pdu, void *callback) {
    connection_param_req_t *request = pdu;
    if (request->opcode == LL_CONNECTION_PARAM_REQ) {
        controller_event_t event = {
            .type = REQUEST_SENT,
            .link = link,
            .interval = request->interval_max,
            .controller_slot = request->offsets[0],
        };
        portENTER_CRITICAL(&lock);
        if (!automatic) memcpy(request->offsets, named_slots, sizeof(named_slots));
        portEXIT_CRITICAL(&lock);
        memcpy(event.slots, request->offsets, sizeof(event.slots));
        report(&event);
    }
    __real_r_llc_llcp_send_eco(link, pdu, callback);
}

uint8_t __wrap_r_lld_con_param_update(uint8_t link, uint8_t window_size, uint16_t window_offset, uint16_t interval,
                                      uint16_t latency, uint16_t timeout, uint16_t instant) {
    controller_event_t event = {
        .type = LINK_MOVED,
        .link = link,
        .interval = interval,
        .offset = window_offset,
        .instant = instant,
    };
    report(&event);
    return __real_r_lld_con_param_update(link, window_size, window_offset, interval, latency, timeout, instant);
}
