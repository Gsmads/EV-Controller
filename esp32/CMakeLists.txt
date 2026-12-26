# Прошивка Блока 1 (ESP32, плата KinCony KC868-A6) — проект ESP-IDF
# (ADR-0046, ADR-0047). Сборка: idf.py build; заливка: idf.py flash monitor.
# Ядро без фреймворка лежит в core/ и тестируется на компьютере (tests/),
# сюда оно входит компонентом components/ev_core.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ev_block1)

# Проект проверен на этих версиях ESP-IDF, они же в CI. Другая соберёт его, но
# может вести себя иначе: с 5.5.5 пульт открывался и молчал (AUDIT W-20)
set(EV_IDF_TESTED 6.1.1 5.5.3)
if(NOT "$ENV{IDF_VERSION}" IN_LIST EV_IDF_TESTED)
    list(JOIN EV_IDF_TESTED " и " EV_IDF_TESTED_TEXT)
    message(WARNING "ESP-IDF $ENV{IDF_VERSION}: проект проверен на ${EV_IDF_TESTED_TEXT} (esp32/README.md)")
endif()
