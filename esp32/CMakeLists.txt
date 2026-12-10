# Прошивка Блока 1 (ESP32, плата KinCony KC868-A6) — проект ESP-IDF 5.5
# (ADR-0046, ADR-0047). Сборка: idf.py build; заливка: idf.py flash monitor.
# Ядро без фреймворка лежит в core/ и тестируется на компьютере (tests/),
# сюда оно входит компонентом components/ev_core.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ev_block1)
