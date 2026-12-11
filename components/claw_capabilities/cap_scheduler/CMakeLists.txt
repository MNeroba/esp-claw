set(srcs
    "src/cap_scheduler.c"
    "src/cap_scheduler_parser.c"
    "src/cap_scheduler_store.c"
    "src/claw_automation.c"
    "src/claw_automation_acceptance.c"
    "src/claw_automation_cap.c"
    "src/claw_automation_delivery.c"
    "src/claw_automation_delivery_retry.c"
    "src/claw_automation_delivery_retry_io.c"
    "src/claw_automation_draft.c"
    "src/claw_automation_link.c"
    "src/claw_automation_retry.c"
    "src/claw_automation_schedule.c"
    "src/claw_automation_store.c"
)
if(CONFIG_APP_CLAW_ENABLE_CLI)
    list(APPEND srcs "src/cmd_cap_scheduler.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS
        "include"
    REQUIRES
        claw_cap
        claw_core
        claw_event_router
        claw_manager
        claw_utils
        console
        nvs_flash
    PRIV_REQUIRES
        esp_hw_support
)
