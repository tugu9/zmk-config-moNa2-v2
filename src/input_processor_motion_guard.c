/*
 * Motion guard input processor
 *
 * Drops tiny trackball movements caused by vibration (e.g. while typing) without
 * touching deliberate motion.
 *
 *   - Resting deadzone: once the ball has been still for `rest-ms`, motion is held
 *     back until it adds up to `rest-threshold` counts (|x| + |y|) within `window-ms`.
 *     If it does, everything held back is released, so no intentional motion is lost.
 *     If it doesn't, it is discarded as jitter.
 *   - Typing guard: for `typing-guard-ms` after any key press (either half), the
 *     threshold is raised to `typing-threshold` within `typing-window-ms`, so keystroke
 *     vibration is ignored but grabbing the ball still works. Motion held back during the
 *     typing guard is discarded when it ends, so it can't help meet the lower threshold.
 *   - While the ball is moving, every event passes through untouched.
 *
 * Put it first in the listener's input-processors chain.
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_input_processor_motion_guard

#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>
#include <drivers/input_processor.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

struct motion_guard_config {
    uint32_t rest_ms;
    uint32_t window_ms;
    uint32_t rest_threshold;
    uint32_t typing_guard_ms;
    uint32_t typing_window_ms;
    uint32_t typing_threshold;
};

struct motion_guard_data {
    bool open;               /* true while the ball is moving and events pass through */
    uint32_t last_motion_ms; /* last time any motion event arrived (passed or dropped) */
    bool pending_typing;     /* pending motion was collected under the typing guard */
    uint32_t pending_start_ms;
    int32_t pending_x, pending_y; /* motion held back while closed */
    int32_t carry_x, carry_y;     /* released motion still owed to the other axis */
};

/* Shared by all instances; written from the event manager, read from the input thread. */
static atomic_t last_key_press_ms = ATOMIC_INIT(0);
static atomic_t key_pressed_once = ATOMIC_INIT(0);

static int position_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (ev != NULL && ev->state) {
        atomic_set(&last_key_press_ms, (atomic_val_t)k_uptime_get_32());
        atomic_set(&key_pressed_once, 1);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(motion_guard, position_listener);
ZMK_SUBSCRIPTION(motion_guard, zmk_position_state_changed);

static bool typing_recently(const struct motion_guard_config *cfg, uint32_t now) {
    if (!atomic_get(&key_pressed_once)) {
        return false;
    }
    uint32_t last = (uint32_t)atomic_get(&last_key_press_ms);
    return (now - last) < cfg->typing_guard_ms;
}

static int motion_guard_handle_event(const struct device *dev, struct input_event *event,
                                     uint32_t param1, uint32_t param2,
                                     struct zmk_input_processor_state *state) {
    const struct motion_guard_config *cfg = dev->config;
    struct motion_guard_data *data = dev->data;

    if (event->type != INPUT_EV_REL ||
        (event->code != INPUT_REL_X && event->code != INPUT_REL_Y)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    bool is_x = event->code == INPUT_REL_X;
    uint32_t now = k_uptime_get_32();

    /* Ball has been still long enough: close the gate again. */
    if (data->open && (now - data->last_motion_ms) > cfg->rest_ms) {
        data->open = false;
        data->pending_x = data->pending_y = 0;
        data->carry_x = data->carry_y = 0;
    }
    data->last_motion_ms = now;

    if (data->open) {
        /* Hand over motion released on the other axis when the gate opened. */
        int32_t *carry = is_x ? &data->carry_x : &data->carry_y;
        if (*carry) {
            event->value += *carry;
            *carry = 0;
        }
        return ZMK_INPUT_PROC_CONTINUE;
    }

    /* Closed: accumulate within the window, start over once it expires or typing starts/ends. */
    bool typing = typing_recently(cfg, now);
    uint32_t window = typing ? cfg->typing_window_ms : cfg->window_ms;
    if ((data->pending_x == 0 && data->pending_y == 0) || typing != data->pending_typing ||
        (now - data->pending_start_ms) > window) {
        data->pending_x = data->pending_y = 0;
        data->pending_start_ms = now;
        data->pending_typing = typing;
    }
    if (is_x) {
        data->pending_x += event->value;
    } else {
        data->pending_y += event->value;
    }

    uint32_t threshold = typing ? cfg->typing_threshold : cfg->rest_threshold;
    uint32_t total = abs(data->pending_x) + abs(data->pending_y);

    if (total < threshold) {
        return ZMK_INPUT_PROC_STOP; /* jitter, for now */
    }

    /* Deliberate motion: open the gate and release everything held back. */
    data->open = true;
    if (is_x) {
        event->value = data->pending_x;
        data->carry_y = data->pending_y;
    } else {
        event->value = data->pending_y;
        data->carry_x = data->pending_x;
    }
    data->pending_x = data->pending_y = 0;
    LOG_DBG("motion guard opened (total %u >= %u)", total, threshold);
    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api motion_guard_driver_api = {
    .handle_event = motion_guard_handle_event,
};

static int motion_guard_init(const struct device *dev) { return 0; }

#define MOTION_GUARD_INST(n)                                                                       \
    static struct motion_guard_data motion_guard_data_##n = {0};                                   \
    static const struct motion_guard_config motion_guard_config_##n = {                            \
        .rest_ms = DT_INST_PROP(n, rest_ms),                                                       \
        .window_ms = DT_INST_PROP(n, window_ms),                                                   \
        .rest_threshold = DT_INST_PROP(n, rest_threshold),                                         \
        .typing_guard_ms = DT_INST_PROP(n, typing_guard_ms),                                       \
        .typing_window_ms = DT_INST_PROP(n, typing_window_ms),                                     \
        .typing_threshold = DT_INST_PROP(n, typing_threshold),                                     \
    };                                                                                             \
    DEVICE_DT_INST_DEFINE(n, motion_guard_init, NULL, &motion_guard_data_##n,                      \
                          &motion_guard_config_##n, POST_KERNEL,                                   \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &motion_guard_driver_api);

DT_INST_FOREACH_STATUS_OKAY(MOTION_GUARD_INST)
