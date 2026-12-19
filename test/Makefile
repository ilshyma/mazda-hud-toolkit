# Host unit tests (built with native g++, run on Linux / GitHub Actions).
HOST_CXX      ?= g++
HOST_CXXFLAGS := -std=gnu++11 -O2 -Wall -Wextra -Werror=format -I../src/patches
BUILD         := build

.PHONY: all test clean

all: $(BUILD)/merge_test $(BUILD)/merge_test_diag

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/merge_test: merge_test.cpp ../src/patches/svcjcinavi/merge.cpp | $(BUILD)
	$(HOST_CXX) $(HOST_CXXFLAGS) $< -ldl -o $@

# Also compile with verbose logging + HUD_NAV_DIAG enabled so all LOGV /
# NAV_DIAG format strings are strictly type-checked with -Werror.
$(BUILD)/merge_test_diag: merge_test.cpp ../src/patches/svcjcinavi/merge.cpp | $(BUILD)
	$(HOST_CXX) $(HOST_CXXFLAGS) -DLOG_LEVEL=0 -DHUD_NAV_DIAG $< -ldl -lpthread -o $@

test: all
	./$(BUILD)/merge_test
	./$(BUILD)/merge_test_diag >/dev/null

clean:
	rm -rf $(BUILD)
