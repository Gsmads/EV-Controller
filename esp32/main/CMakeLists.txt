# Оболочка вокруг ядра: UART к Nano, задача моста, WiFi, веб и WebSocket,
# разрешение запуска: PIN во флеше, часы DS1307 на I2C (ADR-0048);
# свет: входы и реле KC868 на I2C, настройки во флеше (ADR-0049).
idf_component_register(
    SRCS "main.cpp"
         "ev_bridge.cpp"
         "nano_uart.cpp"
         "wifi_mgr.cpp"
         "web_server.cpp"
         "web_files.cpp"
         "i2c_bus.cpp"
         "rtc.cpp"
         "auth_store.cpp"
         "kc868_io.cpp"
         "lights_store.cpp"
         "ota.cpp"
    INCLUDE_DIRS ".")

# Веб вшивается в прошивку: tools/gui/static (тот же, что раздаёт мост)
# и страницы ESP32 из esp32/web. pack_web.py сжимает файлы gzip и пишет
# заголовок web_assets.h в каталог сборки; изменился любой файл — заголовок
# пересобирается.
set(WEB_STATIC "${COMPONENT_DIR}/../../tools/gui/static")
set(WEB_ESP32  "${COMPONENT_DIR}/../web")
set(WEB_PACK   "${COMPONENT_DIR}/../tools/pack_web.py")
set(WEB_OUT    "${CMAKE_CURRENT_BINARY_DIR}/web_assets.h")
file(GLOB_RECURSE WEB_FILES CONFIGURE_DEPENDS "${WEB_STATIC}/*" "${WEB_ESP32}/*")
idf_build_get_property(python PYTHON)
add_custom_command(OUTPUT "${WEB_OUT}"
    COMMAND "${python}" "${WEB_PACK}" "${WEB_OUT}" "${WEB_STATIC}" "${WEB_ESP32}"
    DEPENDS ${WEB_FILES} "${WEB_PACK}"
    VERBATIM)
add_custom_target(ev_web_assets DEPENDS "${WEB_OUT}")
add_dependencies(${COMPONENT_LIB} ev_web_assets)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_property(DIRECTORY "${COMPONENT_DIR}" APPEND PROPERTY ADDITIONAL_CLEAN_FILES "${WEB_OUT}")
