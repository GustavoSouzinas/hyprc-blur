CXX ?= c++
BUILD_DIR := build
PLUGIN := $(BUILD_DIR)/hyprc-blur.so
TEST_BIN := $(BUILD_DIR)/motion_history_test
RASTER_TEST_BIN := $(BUILD_DIR)/blur_rasterizer_test
PATH_TEST_BIN := $(BUILD_DIR)/exposure_path_test

# Hyprland 0.57.2 and its current headers use C++23 library facilities
# (std::expected, std::print/println and string_view::contains).
PLUGIN_CXXFLAGS := -std=c++23 -O2 -Wall -Wextra -Wpedantic -fPIC
# The standalone motion-history tests intentionally remain independent of
# Hyprland and can be built with C++20.
TEST_CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wpedantic
HYPR_CFLAGS := $(shell pkg-config --cflags hyprland 2>/dev/null)
HYPR_LIBS := $(shell pkg-config --libs hyprland 2>/dev/null)

.PHONY: all plugin test benchmark clean inspect

all: plugin

plugin: $(PLUGIN)

$(BUILD_DIR):
	mkdir -p $@

$(PLUGIN): src/plugin.cpp src/motion_history.cpp src/motion_history.hpp src/blur_rasterizer.cpp src/blur_rasterizer.hpp src/exposure_path.cpp src/exposure_path.hpp | $(BUILD_DIR)
	@test -n "$(HYPR_CFLAGS)" || (echo "ERROR: pkg-config could not find the 'hyprland' development package."; echo "Install the headers matching the running Hyprland build, then retry."; exit 1)
	$(CXX) $(PLUGIN_CXXFLAGS) $(HYPR_CFLAGS) -shared src/plugin.cpp src/motion_history.cpp src/blur_rasterizer.cpp src/exposure_path.cpp -o $@ $(HYPR_LIBS)

$(TEST_BIN): tests/motion_history_test.cpp src/motion_history.cpp src/motion_history.hpp | $(BUILD_DIR)
	$(CXX) $(TEST_CXXFLAGS) tests/motion_history_test.cpp src/motion_history.cpp -o $@

$(RASTER_TEST_BIN): tests/blur_rasterizer_test.cpp src/blur_rasterizer.cpp src/blur_rasterizer.hpp | $(BUILD_DIR)
	$(CXX) $(TEST_CXXFLAGS) tests/blur_rasterizer_test.cpp src/blur_rasterizer.cpp -o $@

$(PATH_TEST_BIN): tests/exposure_path_test.cpp src/exposure_path.cpp src/exposure_path.hpp src/motion_history.hpp src/blur_rasterizer.hpp | $(BUILD_DIR)
	$(CXX) $(TEST_CXXFLAGS) tests/exposure_path_test.cpp src/exposure_path.cpp -o $@

test: $(TEST_BIN) $(RASTER_TEST_BIN) $(PATH_TEST_BIN)
	./$(TEST_BIN)
	./$(RASTER_TEST_BIN)
	./$(PATH_TEST_BIN)

$(BUILD_DIR)/rasterizer_benchmark: benchmarks/rasterizer_benchmark.cpp src/blur_rasterizer.cpp src/blur_rasterizer.hpp | $(BUILD_DIR)
	$(CXX) $(TEST_CXXFLAGS) -Isrc benchmarks/rasterizer_benchmark.cpp src/blur_rasterizer.cpp -o $@

benchmark: $(BUILD_DIR)/rasterizer_benchmark
	./$(BUILD_DIR)/rasterizer_benchmark

inspect:
	./scripts/inspect.sh

clean:
	rm -rf $(BUILD_DIR)
