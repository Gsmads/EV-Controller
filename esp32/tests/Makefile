# ============================================================================
#  Тесты ядра прошивки ESP32 на компьютере (ADR-0046)
#
#  make run    — собрать и прогнать все тесты и сторожа
#  make clean  — убрать бинарники
#
#  Ядро (esp32/core) не знает ни часов, ни UART, ни фреймворка, поэтому
#  проверяется так же, как сервисы Nano. Кодирование кадров и CRC — общий
#  код с прошивкой Nano (firmware/util_cobs, firmware/util_crc).
# ============================================================================

CXX      := g++
CXXFLAGS := -std=c++11 -Wall -Wextra -O2
CORE     := ../core
FW       := ../../firmware
INC      := -I$(CORE) -I$(FW)

TESTS := test_nano_frame test_nano_link test_ctl_arbiter test_web_json test_web_bridge test_start_auth test_ds1307 test_flashlight test_lights test_dash test_wifi_plan

.PHONY: all run clean

all: $(TESTS)

test_nano_frame: test_nano_frame.cpp $(CORE)/nano_frame.cpp $(FW)/util_cobs.cpp $(FW)/util_crc.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_nano_link: test_nano_link.cpp $(CORE)/nano_link.cpp $(CORE)/nano_frame.cpp $(FW)/util_cobs.cpp $(FW)/util_crc.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_ctl_arbiter: test_ctl_arbiter.cpp $(CORE)/ctl_arbiter.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_web_json: test_web_json.cpp $(CORE)/web_json.cpp $(CORE)/wifi_plan.cpp $(CORE)/lights.cpp $(CORE)/flashlight.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_ds1307: test_ds1307.cpp $(CORE)/ds1307.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_start_auth: test_start_auth.cpp $(CORE)/start_auth.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_flashlight: test_flashlight.cpp $(CORE)/flashlight.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_lights: test_lights.cpp $(CORE)/lights.cpp $(CORE)/flashlight.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_dash: test_dash.cpp $(CORE)/dash.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_wifi_plan: test_wifi_plan.cpp $(CORE)/wifi_plan.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

test_web_bridge: test_web_bridge.cpp $(CORE)/web_bridge.cpp $(CORE)/web_json.cpp $(CORE)/nano_link.cpp $(CORE)/start_auth.cpp \
                 $(CORE)/wifi_plan.cpp $(CORE)/lights.cpp $(CORE)/flashlight.cpp \
                 $(CORE)/ctl_arbiter.cpp $(CORE)/nano_frame.cpp $(FW)/util_cobs.cpp $(FW)/util_crc.cpp
	$(CXX) $(CXXFLAGS) $(INC) -o $@ $^

# Каждый тест из TESTS запускается: второго списка здесь нет, иначе новый
# тест можно забыть, и CI будет зелёным, не запуская его.
run: all
	@set -e; for t in $(TESTS); do \
		echo ""; echo "=== $$t ==="; ./$$t; \
	done
	@echo ""; echo "=== check_arbiter_vs_bridge ==="
	@python3 check_arbiter_vs_bridge.py
	@echo ""; echo "=== check_json_vs_bridge ==="
	@python3 check_json_vs_bridge.py

clean:
	rm -f $(TESTS)
