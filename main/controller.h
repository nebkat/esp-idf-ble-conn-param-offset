#pragma once

#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define MAX_NAMED_SLOTS 6
#define NO_SLOT 0xffff

typedef enum {
    REQUEST_SENT,
    LINK_MOVED,
} controller_event_type_t;

typedef struct {
    controller_event_type_t type;
    uint16_t link;
    uint16_t interval;
    // What the controller itself put in the request, before the choice below was applied.
    uint16_t controller_slot;
    uint16_t slots[MAX_NAMED_SLOTS];
    // LINK_MOVED: how far the link moves, in 1.25 ms slots.
    uint16_t offset;
    uint16_t instant;
} controller_event_t;

extern QueueHandle_t controller_events;

void controller_hooks_init(void);

// Requests go out exactly as the controller fills them.
void controller_slots_auto(void);
// Requests name these slots, best first. No slots means "no preference".
void controller_slots_named(const uint16_t *slots, size_t count);
