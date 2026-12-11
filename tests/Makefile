# ============================================================================
#  Makefile for EV Controller desktop unit tests
#
#  Usage:
#    make          - Build all tests
#    make run      - Build and run all tests
#    make clean    - Remove built binaries
#    make verbose  - Run tests with -Wall -Wextra warnings shown
#
#  Requirements: g++ (any modern version with C++11 support)
# ============================================================================

CXX      := g++
CXXFLAGS := -std=c++11 -Wall -Wextra -O2
FW       := ../firmware

# All test binaries
TESTS := test_util_math test_cfg_settings test_svc_ramp test_util_ring test_svc_speed test_svc_pedals test_cfg_params test_util_cobs test_app_protocol test_drv_hc595 test_svc_motor test_svc_safety test_app_control test_drv_pca9535 test_svc_link test_svc_mode test_svc_current test_svc_steer

.PHONY: all run clean verbose help

all: $(TESTS)

# --- Individual tests ---

test_util_math: test_util_math.c $(FW)/util_math.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_cfg_settings: test_cfg_settings.c $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_ramp: test_svc_ramp.cpp $(FW)/svc_ramp.cpp $(FW)/util_math.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_util_ring: test_util_ring.c $(FW)/util_ring.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_speed: test_svc_speed.c $(FW)/svc_speed.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_pedals: test_svc_pedals.c $(FW)/svc_pedals.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_math.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_cfg_params: test_cfg_params.c $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_util_cobs: test_util_cobs.c $(FW)/util_cobs.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_motor: test_svc_motor.c $(FW)/svc_motor.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_app_control: test_app_control.c $(FW)/app_control.cpp $(FW)/app_telemetry.cpp $(FW)/svc_current.cpp $(FW)/svc_steer.cpp $(FW)/app_protocol.cpp $(FW)/svc_safety.cpp $(FW)/svc_motor.cpp $(FW)/drv_hc595.cpp $(FW)/drv_pca9535.cpp $(FW)/svc_power.cpp $(FW)/svc_link.cpp $(FW)/svc_mode.cpp $(FW)/svc_pedals.cpp $(FW)/svc_ramp.cpp $(FW)/svc_speed.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_cobs.cpp $(FW)/util_math.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_safety: test_svc_safety.c $(FW)/svc_safety.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_drv_hc595: test_drv_hc595.c $(FW)/drv_hc595.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_drv_pca9535: test_drv_pca9535.c $(FW)/drv_pca9535.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_link: test_svc_link.c $(FW)/svc_link.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_mode: test_svc_mode.c $(FW)/svc_mode.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_current: test_svc_current.c $(FW)/svc_current.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/util_crc.cpp $(FW)/util_rom.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_svc_steer: test_svc_steer.c $(FW)/svc_steer.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

test_app_protocol: test_app_protocol.c $(FW)/app_protocol.cpp $(FW)/svc_safety.cpp $(FW)/cfg_settings.cpp $(FW)/cfg_params.cpp $(FW)/svc_pedals.cpp $(FW)/svc_speed.cpp $(FW)/util_crc.cpp $(FW)/util_cobs.cpp $(FW)/util_math.cpp $(FW)/util_rom.cpp $(FW)/svc_link.cpp
	$(CXX) $(CXXFLAGS) -I$(FW) -o $@ $^

# --- Run all ---

# Каждый тест из TESTS запускается: перечислять их здесь второй раз нельзя,
# иначе новый тест можно забыть, и CI будет зелёным, не запуская его.
run: all
	@set -e; for t in $(TESTS); do \
		echo ""; \
		echo "============================================"; \
		echo "  Running $$t"; \
		echo "============================================"; \
		./$$t; \
	done
	@echo ""
	@echo "============================================"
	@echo "  All tests completed."
	@echo "============================================"

# --- Verbose build (show all warnings) ---

verbose: CXXFLAGS += -Wpedantic -Wshadow -Wcast-align -Wconversion
verbose: clean all

# --- Cleanup ---

clean:
	rm -f $(TESTS)

# --- Help ---

help:
	@echo "EV Controller Desktop Unit Tests"
	@echo ""
	@echo "Targets:"
	@echo "  make          Build all tests"
	@echo "  make run      Build and run all tests"
	@echo "  make verbose  Build with extra warnings"
	@echo "  make clean    Remove built binaries"
	@echo "  make help     Show this help"
