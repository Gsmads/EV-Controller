# Ядро без фреймворка (esp32/core) и общий с Nano код кадров (firmware/):
# тот же исходник, что проверяют тесты на компьютере (esp32/tests).
idf_component_register(
    SRCS "../../core/nano_frame.cpp"
         "../../core/nano_link.cpp"
         "../../core/ctl_arbiter.cpp"
         "../../core/web_json.cpp"
         "../../core/web_bridge.cpp"
         "../../core/start_auth.cpp"
         "../../core/ds1307.cpp"
         "../../core/flashlight.cpp"
         "../../core/lights.cpp"
         "../../core/dash.cpp"
         "../../core/wifi_plan.cpp"
         "../../../firmware/util_cobs.cpp"
         "../../../firmware/util_crc.cpp"
    INCLUDE_DIRS "../../core" "../../../firmware")
