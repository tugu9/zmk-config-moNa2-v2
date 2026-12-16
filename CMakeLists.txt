# Custom code built into the firmware when this repo is loaded as a ZMK module (zephyr/module.yml).
if(CONFIG_ZMK_INPUT_PROCESSOR_MOTION_GUARD)
    target_sources(app PRIVATE src/input_processor_motion_guard.c)
endif()
if(CONFIG_ZMK_BEHAVIOR_ACHORDION)
    target_sources(app PRIVATE src/behaviors/behavior_achordion.c)
endif()
