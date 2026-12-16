/*
 * Copyright (c) 2020 The ZMK Contributors (hold-tap event capture/release machinery)
 * Copyright 2022-2024 Google LLC (Achordion algorithm, by Pascal Getreuer)
 *
 * SPDX-License-Identifier: MIT
 *
 * "zmk,behavior-achordion": a hold-tap that reproduces the home-row-mod setup of the QMK
 * keymap this board's owner used on a Keyball44, rather than ZMK's hold-tap flavors:
 *
 *   1. QMK tapping layer (PERMISSIVE_HOLD, TAPPING_TERM, QUICK_TAP_TERM)
 *      - released within tapping-term-ms, before any later-pressed key is released -> tap
 *      - another key pressed AND released inside the hold-tap (nested)              -> hold
 *      - tapping-term-ms expires while still held                                  -> hold
 *      - tapped, then pressed again within quick-tap-ms of the *release*, with no
 *        other key pressed in between                                              -> tap (held, auto-repeats)
 *
 *   2. Achordion (getreuer.info/posts/keyboards/achordion), applied when layer 1 says "hold":
 *      the key is not held yet, it is "unsettled" until the next key press decides:
 *      - next key is in hold-trigger-key-positions (opposite hand or thumbs)      -> hold
 *      - next key is a same-hand achordion hold-tap that QMK would itself resolve
 *        as held (held past its tapping term / nested press)                       -> hold
 *      - any other same-hand key                                                   -> tap, sent
 *        immediately as press+release, then the other key is processed
 *      - released with no other key pressed                                        -> hold (mod tap)
 *      - achordion-timeout-ms after the key went down                              -> hold
 *      Modifiers in eager-mods (Shift/Ctrl in the QMK config) are pressed as soon as the key
 *      becomes unsettled and are withdrawn if it settles as a tap.
 *      Only one key is managed by achordion at a time: while that key is down, other achordion
 *      keys get layer 1 only, exactly like achordion's single-key state machine in QMK.
 *      achordion-timeout-ms = 0 skips layer 2 (QMK achordion_timeout() == 0: thumb keys).
 *
 * Event capture / release is the same mechanism as ZMK's behavior_hold_tap.c: while a key is
 * undecided, later key events are captured and re-raised once it is decided, in order.
 */

#define DT_DRV_COMPAT zmk_behavior_achordion

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>

#include <drivers/behavior.h>
#include <dt-bindings/zmk/hid_usage_pages.h>
#include <dt-bindings/zmk/keys.h>
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/keymap.h>
#include <zmk/keys.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define MAX_HELD CONFIG_ZMK_BEHAVIOR_ACHORDION_MAX_HELD
#define MAX_CAPTURED_EVENTS CONFIG_ZMK_BEHAVIOR_ACHORDION_MAX_CAPTURED_EVENTS
#define POSITION_NOT_USED INT32_MAX

#if DT_NODE_EXISTS(DT_NODELABEL(trans))
#define TRANS_BEHAVIOR_NAME DEVICE_DT_NAME(DT_NODELABEL(trans))
#endif

struct behavior_achordion_config {
    int32_t tapping_term_ms;
    int32_t quick_tap_ms;
    int32_t achordion_timeout_ms;
    uint8_t eager_mods;
    const char *hold_behavior_dev;
    const char *tap_behavior_dev;
    size_t hold_trigger_key_positions_len;
    const int32_t *hold_trigger_key_positions;
};

struct behavior_achordion_data {
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    struct behavior_parameter_metadata_set set;
#endif
};

enum status {
    ST_UNDECIDED,
    ST_TAP,      // tap binding is pressed and stays pressed until the key is released
    ST_TAP_DONE, // achordion tap: already pressed and released, key release does nothing
    ST_HOLD,     // hold binding is pressed until the key is released
};

enum phase {
    PH_TAPPING,   // QMK tapping: waiting for release / nested key / tapping term
    PH_UNSETTLED, // achordion: QMK said hold, waiting for the next key press or the timeout
    PH_WAIT_OTHER // achordion: next key is a same-hand hold-tap still in its own tapping term
};

struct active_key {
    int32_t position;
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    uint8_t source;
#endif
    uint32_t param_hold;
    uint32_t param_tap;
    int64_t timestamp;
    const struct behavior_achordion_config *config;
    enum status status;
    enum phase phase;
    bool interrupted; // another key went down while in PH_TAPPING (QMK tap.interrupted)
    bool quick_tap;   // pressed as a QMK sequential tap
    bool eager;       // eager mod is pressed
    struct k_work_delayable work;
    bool work_is_cancelled;
};

static struct active_key active_keys[MAX_HELD];

// Key whose following events are being captured (only one at a time, like hold-tap).
static struct active_key *undecided = NULL;

// Key currently managed by achordion, from QMK's hold decision until its release
// (achordion_state != STATE_RELEASED in QMK).
static struct active_key *achordion_owner = NULL;

// First key pressed after the undecided key (the one achordion decides on).
static struct {
    int32_t position; // -1: none yet
    int64_t timestamp;
    // set when that key is itself an achordion hold-tap (QMK: IS_QK_MOD_TAP / IS_QK_LAYER_TAP)
    const struct behavior_achordion_config *config;
} other = {.position = -1};

// QMK sequential-tap tracking: the last key resolved as a tap, and when it was released.
static struct {
    int32_t position;
    int64_t timestamp;
    bool valid;
} last_tap = {.position = -1, .valid = false};

// True while we press/release our own eager mod, so the keycode listener lets it through.
static bool self_invoking = false;

/* ---- captured events (same scheme as behavior_hold_tap.c) ---------------------------------- */

enum captured_event_tag {
    ET_NONE,
    ET_POS_CHANGED,
    ET_CODE_CHANGED,
};

union captured_event_data {
    struct zmk_position_state_changed_event position;
    struct zmk_keycode_state_changed_event keycode;
};

struct captured_event {
    enum captured_event_tag tag;
    union captured_event_data data;
};

static struct captured_event captured_events[MAX_CAPTURED_EVENTS] = {};

static int capture_event(struct captured_event *data) {
    for (int i = 0; i < MAX_CAPTURED_EVENTS; i++) {
        if (captured_events[i].tag == ET_NONE) {
            captured_events[i] = *data;
            return 0;
        }
    }
    LOG_ERR("achordion: too many captured events");
    return -ENOMEM;
}

static bool have_captured_keydown_event(uint32_t position) {
    for (int i = 0; i < MAX_CAPTURED_EVENTS; i++) {
        struct captured_event *ev = &captured_events[i];
        if (ev->tag == ET_NONE) {
            return false;
        }
        if (ev->tag != ET_POS_CHANGED) {
            continue;
        }
        if (ev->data.position.data.position == position && ev->data.position.data.state) {
            return true;
        }
    }
    return false;
}

const struct zmk_listener zmk_listener_behavior_achordion;

// Re-raise captured events in order. A key that becomes undecided again while they are being
// re-raised captures the rest into the slots already emptied (see behavior_hold_tap.c).
static void release_captured_events(void) {
    if (undecided != NULL) {
        return;
    }

    for (int i = 0; i < MAX_CAPTURED_EVENTS; i++) {
        struct captured_event *captured_event = &captured_events[i];
        enum captured_event_tag tag = captured_event->tag;

        if (tag == ET_NONE) {
            return;
        }

        captured_events[i].tag = ET_NONE;
        if (undecided != NULL) {
            k_msleep(10);
        }

        switch (tag) {
        case ET_CODE_CHANGED:
            ZMK_EVENT_RAISE_AT(captured_event->data.keycode, behavior_achordion);
            break;
        case ET_POS_CHANGED:
            ZMK_EVENT_RAISE_AT(captured_event->data.position, behavior_achordion);
            break;
        default:
            break;
        }
    }
}

/* ---- key slots ------------------------------------------------------------------------------ */

static struct active_key *find_key(uint32_t position) {
    for (int i = 0; i < MAX_HELD; i++) {
        if (active_keys[i].position == position) {
            return &active_keys[i];
        }
    }
    return NULL;
}

static struct active_key *store_key(struct zmk_behavior_binding_event *event, uint32_t param_hold,
                                    uint32_t param_tap,
                                    const struct behavior_achordion_config *config) {
    for (int i = 0; i < MAX_HELD; i++) {
        struct active_key *k = &active_keys[i];
        if (k->position != POSITION_NOT_USED) {
            continue;
        }
        k->position = event->position;
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        k->source = event->source;
#endif
        k->param_hold = param_hold;
        k->param_tap = param_tap;
        k->timestamp = event->timestamp;
        k->config = config;
        k->status = ST_UNDECIDED;
        k->phase = PH_TAPPING;
        k->interrupted = false;
        k->quick_tap = false;
        k->eager = false;
        k->work_is_cancelled = false;
        return k;
    }
    return NULL;
}

static void clear_key(struct active_key *k) {
    k->position = POSITION_NOT_USED;
    k->status = ST_UNDECIDED;
    k->work_is_cancelled = false;
    k->eager = false;
}

/* ---- bindings ------------------------------------------------------------------------------- */

static int invoke(struct active_key *k, const char *dev, uint32_t param, bool pressed) {
    struct zmk_behavior_binding_event event = {
        .position = k->position,
        .timestamp = k->timestamp,
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = k->source,
#endif
    };
    struct zmk_behavior_binding binding = {.behavior_dev = dev, .param1 = param};
    return zmk_behavior_invoke_binding(&binding, event, pressed);
}

static void press_hold(struct active_key *k) {
    invoke(k, k->config->hold_behavior_dev, k->param_hold, true);
}
static void release_hold(struct active_key *k) {
    invoke(k, k->config->hold_behavior_dev, k->param_hold, false);
}
static void press_tap(struct active_key *k) {
    invoke(k, k->config->tap_behavior_dev, k->param_tap, true);
}
static void release_tap(struct active_key *k) {
    invoke(k, k->config->tap_behavior_dev, k->param_tap, false);
}

// achordion_eager_mod(): is the hold binding a modifier listed in eager-mods?
static bool has_eager_mod(const struct active_key *k) {
    if (k->config->eager_mods == 0) {
        return false;
    }
    uint8_t page = ZMK_HID_USAGE_PAGE(k->param_hold);
    uint16_t id = ZMK_HID_USAGE_ID(k->param_hold);
    if (page != 0 && page != HID_USAGE_KEY) {
        return false;
    }
    if (id < HID_USAGE_KEY_KEYBOARD_LEFTCONTROL || id > HID_USAGE_KEY_KEYBOARD_RIGHT_GUI) {
        return false;
    }
    return (k->config->eager_mods & BIT(id - HID_USAGE_KEY_KEYBOARD_LEFTCONTROL)) != 0;
}

static void press_eager(struct active_key *k) {
    if (k->eager || !has_eager_mod(k)) {
        return;
    }
    LOG_DBG("%d achordion eager mod pressed", k->position);
    self_invoking = true;
    press_hold(k);
    self_invoking = false;
    k->eager = true;
}

static void release_eager(struct active_key *k) {
    if (!k->eager) {
        return;
    }
    LOG_DBG("%d achordion eager mod released", k->position);
    self_invoking = true;
    release_hold(k);
    self_invoking = false;
    k->eager = false;
}

/* ---- keymap lookups ------------------------------------------------------------------------- */

static const struct behavior_driver_api behavior_achordion_driver_api;

// The achordion config of the binding at `position` on the current layer state, or NULL if that
// binding is not an achordion hold-tap.
static const struct behavior_achordion_config *achordion_config_at(uint32_t position) {
    for (int idx = ZMK_KEYMAP_LAYERS_LEN - 1; idx >= 0; idx--) {
        zmk_keymap_layer_id_t id = zmk_keymap_layer_index_to_id(idx);
        if (id == ZMK_KEYMAP_LAYER_ID_INVAL || !zmk_keymap_layer_active(id)) {
            continue;
        }
        const struct zmk_behavior_binding *binding =
            zmk_keymap_get_layer_binding_at_idx(id, position);
        if (binding == NULL || binding->behavior_dev == NULL) {
            continue;
        }
#ifdef TRANS_BEHAVIOR_NAME
        if (strcmp(binding->behavior_dev, TRANS_BEHAVIOR_NAME) == 0) {
            continue;
        }
#endif
        const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
        if (dev != NULL && dev->api == &behavior_achordion_driver_api) {
            return dev->config;
        }
        return NULL;
    }
    return NULL;
}

// achordion_chord(): true if pressing `position` while `k` is unsettled makes `k` a hold.
static bool is_hold_trigger(const struct active_key *k, int32_t position) {
    for (int i = 0; i < k->config->hold_trigger_key_positions_len; i++) {
        if (k->config->hold_trigger_key_positions[i] == position) {
            return true;
        }
    }
    return false;
}

/* ---- decisions ------------------------------------------------------------------------------ */

static inline const char *status_str(enum status s) {
    switch (s) {
    case ST_TAP:
        return "tap";
    case ST_TAP_DONE:
        return "tap (achordion)";
    case ST_HOLD:
        return "hold";
    default:
        return "undecided";
    }
}

static int64_t deadline(const struct active_key *k) {
    switch (k->phase) {
    case PH_TAPPING:
        return k->timestamp + k->config->tapping_term_ms;
    case PH_UNSETTLED:
        return k->timestamp + k->config->achordion_timeout_ms;
    case PH_WAIT_OTHER:
    default:
        return MIN(k->timestamp + k->config->achordion_timeout_ms,
                   other.timestamp + other.config->tapping_term_ms);
    }
}

static void reschedule(struct active_key *k) {
    int64_t left = deadline(k) - k_uptime_get();
    k_work_reschedule(&k->work, K_MSEC(MAX(left, 0)));
}

static void settle(struct active_key *k, enum status status) {
    if (undecided == k) {
        undecided = NULL;
    }
    k->status = status;
    LOG_DBG("%d decided %s", k->position, status_str(status));

    switch (status) {
    case ST_HOLD:
        if (!k->eager) {
            press_hold(k);
        }
        break;
    case ST_TAP:
        release_eager(k);
        press_tap(k);
        break;
    case ST_TAP_DONE:
        release_eager(k);
        press_tap(k);
        release_tap(k);
        break;
    default:
        break;
    }

    release_captured_events();
}

enum other_result {
    OTHER_PENDING,
    OTHER_TAP,
    OTHER_HOLD,
};

// How QMK's tapping layer resolves the "other" achordion hold-tap, from the events captured
// after it: tap if it is released first, hold if a key pressed after it is released first
// (permissive hold) or if any event arrives after its tapping term ran out.
static enum other_result resolve_other(void) {
    int64_t other_deadline = other.timestamp + other.config->tapping_term_ms;
    int32_t pressed_after[MAX_CAPTURED_EVENTS];
    int pressed_after_len = 0;
    bool seen_other = false;

    for (int i = 0; i < MAX_CAPTURED_EVENTS; i++) {
        struct captured_event *ev = &captured_events[i];
        if (ev->tag == ET_NONE) {
            break;
        }
        if (ev->tag != ET_POS_CHANGED) {
            continue;
        }
        const struct zmk_position_state_changed *pe = &ev->data.position.data;
        if (!seen_other) {
            seen_other = pe->state && pe->position == other.position;
            continue;
        }
        if (pe->timestamp >= other_deadline) {
            return OTHER_HOLD;
        }
        if (pe->state) {
            pressed_after[pressed_after_len++] = pe->position;
            continue;
        }
        if (pe->position == other.position) {
            return OTHER_TAP;
        }
        for (int j = 0; j < pressed_after_len; j++) {
            if (pressed_after[j] == pe->position) {
                return OTHER_HOLD;
            }
        }
    }
    return OTHER_PENDING;
}

// Achordion: `k` is unsettled and `other` was pressed. Decide, or wait for `other` to resolve.
static void evaluate_chord(struct active_key *k) {
    if (is_hold_trigger(k, other.position)) {
        settle(k, ST_HOLD);
        return;
    }
    if (other.config == NULL) {
        settle(k, ST_TAP_DONE);
        return;
    }
    switch (resolve_other()) {
    case OTHER_TAP:
        settle(k, ST_TAP_DONE);
        return;
    case OTHER_HOLD:
        settle(k, ST_HOLD);
        return;
    default:
        LOG_DBG("%d achordion waiting for same-hand hold-tap %d", k->position, other.position);
        k->phase = PH_WAIT_OTHER;
        press_eager(k);
        reschedule(k);
        return;
    }
}

// QMK's tapping layer resolved `k` as held (tapping term expired, or permissive hold).
static void qmk_hold(struct active_key *k) {
    if (k->config->achordion_timeout_ms <= 0 || achordion_owner != NULL) {
        settle(k, ST_HOLD);
        return;
    }
    achordion_owner = k;
    if (other.position < 0) {
        LOG_DBG("%d achordion unsettled", k->position);
        k->phase = PH_UNSETTLED;
        press_eager(k);
        reschedule(k);
        return;
    }
    evaluate_chord(k);
}

static void on_deadline(struct active_key *k) {
    switch (k->phase) {
    case PH_TAPPING:
        LOG_DBG("%d tapping term expired", k->position);
        qmk_hold(k);
        break;
    case PH_UNSETTLED:
        LOG_DBG("%d achordion timeout", k->position);
        settle(k, ST_HOLD);
        break;
    case PH_WAIT_OTHER:
        // either the achordion timeout, or the other hold-tap got held past its tapping term
        LOG_DBG("%d achordion timeout or %d held", k->position, other.position);
        settle(k, ST_HOLD);
        break;
    }
}

// Apply every deadline that passed before `now`, so that late or replayed events are judged with
// the state they would have seen in real time.
static void advance(int64_t now) {
    while (undecided != NULL && now >= deadline(undecided)) {
        on_deadline(undecided);
    }
}

/* ---- behavior API --------------------------------------------------------------------------- */

static int on_binding_pressed(struct zmk_behavior_binding *binding,
                              struct zmk_behavior_binding_event event) {
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    const struct behavior_achordion_config *cfg = dev->config;

    if (undecided != NULL) {
        LOG_ERR("achordion: another key is undecided");
        return ZMK_BEHAVIOR_OPAQUE;
    }

    struct active_key *k = store_key(&event, binding->param1, binding->param2, cfg);
    if (k == NULL) {
        LOG_ERR("achordion: more than %d keys held", MAX_HELD);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    // QMK sequential tap: tapped, then pressed again within QUICK_TAP_TERM of the release.
    if (last_tap.valid && last_tap.position == event.position &&
        event.timestamp < last_tap.timestamp + cfg->quick_tap_ms) {
        LOG_DBG("%d quick tap", event.position);
        k->quick_tap = true;
        settle(k, ST_TAP);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    LOG_DBG("%d new undecided key", event.position);
    undecided = k;
    other.position = -1;
    other.config = NULL;
    reschedule(k);
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_binding_released(struct zmk_behavior_binding *binding,
                               struct zmk_behavior_binding_event event) {
    struct active_key *k = find_key(event.position);
    if (k == NULL) {
        LOG_ERR("achordion: key %d released but not tracked", event.position);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    int work_cancel_result = k_work_cancel_delayable(&k->work);

    if (k == undecided) {
        advance(event.timestamp);
    }
    if (k == undecided) {
        switch (k->phase) {
        case PH_TAPPING:
            settle(k, ST_TAP); // released within the tapping term
            break;
        case PH_UNSETTLED:
            settle(k, ST_HOLD); // achordion: released with no other key -> hold press+release
            break;
        case PH_WAIT_OTHER:
            settle(k, ST_TAP_DONE); // not reached: this release is captured while waiting
            break;
        }
    }

    switch (k->status) {
    case ST_TAP:
        release_tap(k);
        last_tap.position = k->position;
        last_tap.timestamp = event.timestamp;
        last_tap.valid = k->quick_tap || !k->interrupted;
        break;
    case ST_HOLD:
        release_hold(k);
        break;
    default:
        break;
    }

    if (achordion_owner == k) {
        achordion_owner = NULL;
    }

    if (work_cancel_result == -EINPROGRESS) {
        k->work_is_cancelled = true;
    } else {
        clear_key(k);
    }
    return ZMK_BEHAVIOR_OPAQUE;
}

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
static int achordion_parameter_metadata(const struct device *dev,
                                        struct behavior_parameter_metadata *param_metadata) {
    const struct behavior_achordion_config *cfg = dev->config;
    struct behavior_achordion_data *data = dev->data;
    struct behavior_parameter_metadata child_meta;
    int err;

    err = behavior_get_parameter_metadata(zmk_behavior_get_binding(cfg->hold_behavior_dev),
                                          &child_meta);
    if (err < 0) {
        return err;
    }
    if (child_meta.sets_len > 0) {
        data->set.param1_values = child_meta.sets[0].param1_values;
        data->set.param1_values_len = child_meta.sets[0].param1_values_len;
    }

    err = behavior_get_parameter_metadata(zmk_behavior_get_binding(cfg->tap_behavior_dev),
                                          &child_meta);
    if (err < 0) {
        return err;
    }
    if (child_meta.sets_len > 0) {
        data->set.param2_values = child_meta.sets[0].param1_values;
        data->set.param2_values_len = child_meta.sets[0].param1_values_len;
    }

    param_metadata->sets = &data->set;
    param_metadata->sets_len = 1;
    return 0;
}
#endif

static const struct behavior_driver_api behavior_achordion_driver_api = {
    .binding_pressed = on_binding_pressed,
    .binding_released = on_binding_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .get_parameter_metadata = achordion_parameter_metadata,
#endif
};

/* ---- event listeners ------------------------------------------------------------------------ */

static int position_state_changed_listener(const zmk_event_t *eh) {
    struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);

    // QMK: pressing any other key ends the sequential-tap window of the last tapped key.
    if (ev->state && ev->position != last_tap.position) {
        last_tap.valid = false;
    }

    if (undecided == NULL) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    advance(ev->timestamp);
    if (undecided == NULL) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    struct active_key *k = undecided;

    if (k->position == ev->position) {
        if (ev->state) {
            LOG_ERR("achordion listener must run before the keymap");
            return ZMK_EV_EVENT_BUBBLE;
        }
        if (k->phase == PH_WAIT_OTHER) {
            // QMK keeps this release queued behind the other key's tapping decision.
            struct captured_event capture = {
                .tag = ET_POS_CHANGED,
                .data = {.position = copy_raised_zmk_position_state_changed(ev)},
            };
            capture_event(&capture);
            return ZMK_EV_EVENT_CAPTURED;
        }
        return ZMK_EV_EVENT_BUBBLE; // -> on_binding_released
    }

    if (!ev->state && !have_captured_keydown_event(ev->position)) {
        // release of a key pressed before this one: QMK processes it right away
        return ZMK_EV_EVENT_BUBBLE;
    }

    LOG_DBG("%d capturing %d %s", k->position, ev->position, ev->state ? "down" : "up");
    struct captured_event capture = {
        .tag = ET_POS_CHANGED,
        .data = {.position = copy_raised_zmk_position_state_changed(ev)},
    };
    capture_event(&capture);

    switch (k->phase) {
    case PH_TAPPING:
        if (ev->state) {
            k->interrupted = true;
            if (other.position < 0) {
                other.position = ev->position;
                other.timestamp = ev->timestamp;
                other.config = achordion_config_at(ev->position);
            }
        } else {
            LOG_DBG("%d permissive hold", k->position);
            qmk_hold(k);
        }
        break;
    case PH_UNSETTLED:
        if (ev->state) {
            other.position = ev->position;
            other.timestamp = ev->timestamp;
            other.config = achordion_config_at(ev->position);
            evaluate_chord(k);
        }
        break;
    case PH_WAIT_OTHER:
        switch (resolve_other()) {
        case OTHER_TAP:
            settle(k, ST_TAP_DONE);
            break;
        case OTHER_HOLD:
            settle(k, ST_HOLD);
            break;
        default:
            break;
        }
        break;
    }
    return ZMK_EV_EVENT_CAPTURED;
}

static int keycode_state_changed_listener(const zmk_event_t *eh) {
    struct zmk_keycode_state_changed *ev = as_zmk_keycode_state_changed(eh);

    if (undecided == NULL || self_invoking || !is_mod(ev->usage_page, ev->keycode)) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    // Modifier changes from keys pressed earlier keep their order relative to the undecided key.
    struct captured_event capture = {
        .tag = ET_CODE_CHANGED,
        .data = {.keycode = copy_raised_zmk_keycode_state_changed(ev)},
    };
    capture_event(&capture);
    return ZMK_EV_EVENT_CAPTURED;
}

static int behavior_achordion_listener(const zmk_event_t *eh) {
    if (as_zmk_position_state_changed(eh) != NULL) {
        return position_state_changed_listener(eh);
    } else if (as_zmk_keycode_state_changed(eh) != NULL) {
        return keycode_state_changed_listener(eh);
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(behavior_achordion, behavior_achordion_listener);
ZMK_SUBSCRIPTION(behavior_achordion, zmk_position_state_changed);
ZMK_SUBSCRIPTION(behavior_achordion, zmk_keycode_state_changed);

static void timer_work_handler(struct k_work *item) {
    struct k_work_delayable *d_work = k_work_delayable_from_work(item);
    struct active_key *k = CONTAINER_OF(d_work, struct active_key, work);

    if (k->work_is_cancelled) {
        clear_key(k);
        return;
    }
    if (k == undecided) {
        advance(k_uptime_get());
    }
}

static int behavior_achordion_init(const struct device *dev) {
    static bool init_first_run = true;

    if (init_first_run) {
        for (int i = 0; i < MAX_HELD; i++) {
            k_work_init_delayable(&active_keys[i].work, timer_work_handler);
            active_keys[i].position = POSITION_NOT_USED;
        }
    }
    init_first_run = false;
    return 0;
}

#define ACH_INST(n)                                                                                \
    static const int32_t hold_trigger_key_positions_##n[] =                                       \
        DT_INST_PROP(n, hold_trigger_key_positions);                                               \
    static const struct behavior_achordion_config behavior_achordion_config_##n = {                \
        .tapping_term_ms = DT_INST_PROP(n, tapping_term_ms),                                       \
        .quick_tap_ms = DT_INST_PROP(n, quick_tap_ms) >= 0 ? DT_INST_PROP(n, quick_tap_ms)         \
                                                            : DT_INST_PROP(n, tapping_term_ms),    \
        .achordion_timeout_ms = DT_INST_PROP(n, achordion_timeout_ms),                             \
        .eager_mods = DT_INST_PROP(n, eager_mods),                                                 \
        .hold_behavior_dev = DEVICE_DT_NAME(DT_INST_PHANDLE_BY_IDX(n, bindings, 0)),               \
        .tap_behavior_dev = DEVICE_DT_NAME(DT_INST_PHANDLE_BY_IDX(n, bindings, 1)),                \
        .hold_trigger_key_positions = hold_trigger_key_positions_##n,                              \
        .hold_trigger_key_positions_len = DT_INST_PROP_LEN(n, hold_trigger_key_positions),         \
    };                                                                                             \
    static struct behavior_achordion_data behavior_achordion_data_##n = {};                        \
    BEHAVIOR_DT_INST_DEFINE(n, behavior_achordion_init, NULL, &behavior_achordion_data_##n,        \
                            &behavior_achordion_config_##n, POST_KERNEL,                           \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &behavior_achordion_driver_api);

DT_INST_FOREACH_STATUS_OKAY(ACH_INST)

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
