OUTPUT_DIR := build
OBJ_DIR := $(OUTPUT_DIR)/obj

ifeq ($(OS),Windows_NT)
# Windows-specific vars; if you did a custom install of MinGW, or if you are using some
# other compiler, then you might need to change some of these values
    #BIN_DIR := C:/MinGW/bin
    BIN_DIR := C:/msys64/mingw64/bin
    GCC := $(BIN_DIR)/gcc
    LD := $(BIN_DIR)/ld
    MKDIR := mkdir -p
    RMDIR := rm -rf
    PYTHON := python
else
    ifeq ($(shell uname -s),Linux)
# Linux-specific vars
        GCC := gcc
        LD := ld
        MKDIR := mkdir -p
        RMDIR := rm -rf
        PYTHON := python3
    endif
endif

OUTPUT_DIR := build
TEST_PROG := $(OUTPUT_DIR)/test_app_timer

SRC_FILES := app_timer_test_access.c test_app_timer.c unity/src/unity.c
INCLUDES := -Iunity/src -I../
CFLAGS := -Wall -std=c99

# test_app_timer_options.c is built and run once for each of these build option combinations
OPTIONS_SRC_FILES := app_timer_test_access.c test_app_timer_options.c unity/src/unity.c
OPTIONS_CONFIGS := default resetting stats freerunning continuous reconfig int_for_handler count16 wide
OPTIONS_CFLAGS_default :=
OPTIONS_CFLAGS_resetting := -DSIM_RESETTING_COUNTER
OPTIONS_CFLAGS_stats := -DAPP_TIMER_STATS_ENABLE
OPTIONS_CFLAGS_freerunning := -DAPP_TIMER_FREERUNNING_COUNTER
OPTIONS_CFLAGS_continuous := -DAPP_TIMER_CONTINUOUS_COUNTER
OPTIONS_CFLAGS_reconfig := -DAPP_TIMER_RECONFIG_WITHOUT_STOPPING
OPTIONS_CFLAGS_int_for_handler := -DAPP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER
OPTIONS_CFLAGS_count16 := -DAPP_TIMER_COUNT_UINT16
OPTIONS_CFLAGS_wide := -DAPP_TIMER_CONTINUOUS_COUNTER -DAPP_TIMER_STATS_ENABLE \
                       -DAPP_TIMER_ENABLE_INTERRUPTS_FOR_HANDLER -DAPP_TIMER_COUNT_UINT16 \
                       -DAPP_TIMER_PERIOD_UINT64 -DAPP_TIMER_RUNNING_COUNT_UINT64 -DAPP_TIMER_INT_UINT64
OPTIONS_PROGS := $(addprefix $(OUTPUT_DIR)/test_app_timer_options_,$(OPTIONS_CONFIGS))

# test_arduino_app_timer.c tests the arduino UNO hardware model, using a stand-in for the Arduino core
ARDUINO_MODEL_DIR := ../example_hw_models/arduino_uno/hw_model
ARDUINO_SRC_FILES := app_timer_test_access.c test_arduino_app_timer.c $(ARDUINO_MODEL_DIR)/arduino_app_timer.c unity/src/unity.c
ARDUINO_INCLUDES := -Iarduino_stub -I$(ARDUINO_MODEL_DIR)
ARDUINO_CONFIGS := default continuous int_for_handler
ARDUINO_PROGS := $(addprefix $(OUTPUT_DIR)/test_arduino_app_timer_,$(ARDUINO_CONFIGS))

# test_polling_app_timer.c tests the polling hardware model, using a fake system clock (it includes timing.c)
POLLING_MODEL_DIR := ../example_hw_models/polling/hw_model
POLLING_SRC_FILES := app_timer_test_access.c test_polling_app_timer.c $(POLLING_MODEL_DIR)/polling_app_timer.c unity/src/unity.c
POLLING_CONFIGS := default continuous running64
OPTIONS_CFLAGS_running64 := -DAPP_TIMER_CONTINUOUS_COUNTER -DAPP_TIMER_RUNNING_COUNT_UINT64 -DAPP_TIMER_PERIOD_UINT64
POLLING_PROGS := $(addprefix $(OUTPUT_DIR)/test_polling_app_timer_,$(POLLING_CONFIGS))

# Files that every test program is built from, so that a change to any of them rebuilds it
COMMON_DEPS := ../app_timer.c ../app_timer_api.h app_timer_test_access.c app_timer_test_access.h \
               unity/src/unity.c Makefile

# Each test program's output is shown, and also saved to <program>.testresults to be summarized at the end
TEST_RESULTS := $(addsuffix .testresults,$(TEST_PROG) $(OPTIONS_PROGS) $(ARDUINO_PROGS) $(POLLING_PROGS))

# gcovr is used for coverage reports (pip install gcovr); override if it's not on your PATH
GCOVR ?= gcovr
COVERAGE_DIR := $(OUTPUT_DIR)/coverage

.PHONY: clean test coverage coverage_report check_gcovr

default: all

all: clean test

debug: CFLAGS += -g -O0
debug: test

# Build every test program with coverage instrumentation, run them all, and report the
# combined coverage of app_timer.c across all builds (each build only compiles some of
# the #ifdef'd code, so only the combined coverage is meaningful). The report is shown
# here, and written as browsable HTML to build/coverage/index.html.
coverage: CFLAGS += --coverage -O0
coverage: check_gcovr clean
	@$(MAKE) --no-print-directory CFLAGS="$(CFLAGS)" test; status=$$?; \
	$(MAKE) --no-print-directory coverage_report && exit $$status

check_gcovr:
	@command -v $(firstword $(GCOVR)) > /dev/null 2>&1 || { \
		echo "gcovr not found. Install it ('sudo apt install gcovr' or 'pipx install gcovr'),"; \
		echo "or give its location: make coverage GCOVR=/path/to/gcovr"; \
		exit 1; }

coverage_report: check_gcovr
	@$(MKDIR) $(COVERAGE_DIR)
	@$(GCOVR) $(OUTPUT_DIR) --root .. --filter ../app_timer.c --object-directory . \
		--txt --print-summary --html-details $(COVERAGE_DIR)/index.html
	@echo "HTML coverage report: $(COVERAGE_DIR)/index.html"

# Run every test program (even if some fail), then print the totals and the failed tests.
# Fails if any test failed, or if a test program crashed before printing its results.
test: $(TEST_RESULTS)
	@unfinished=""; \
	for f in $(TEST_RESULTS); do \
		grep -qE '^[0-9]+ Tests [0-9]+ Failures' $$f || unfinished="$$unfinished $$f"; \
	done; \
	if [ -n "$$unfinished" ]; then \
		echo "These test programs did not finish (crashed?), see their output:"; \
		for f in $$unfinished; do echo "    $$f"; done; \
		exit 1; \
	fi
	@$(PYTHON) unity/auto/unity_test_summary.py $(OUTPUT_DIR)/ ""
	@if grep -q ':FAIL' $(TEST_RESULTS); then \
		echo "Failed tests are in (full output of each build):"; \
		grep -l ':FAIL' $(TEST_RESULTS) | sed 's/^/    /'; \
		exit 1; \
	fi

$(TEST_RESULTS): %.testresults: %
	@echo "Running $<"
	@./$< 2>&1 | tee $@ || true

$(TEST_PROG): test_app_timer.c $(COMMON_DEPS) | $(OUTPUT_DIR)
	$(GCC) $(CFLAGS) $(SRC_FILES) $(INCLUDES) -o $@

$(OPTIONS_PROGS): $(OUTPUT_DIR)/test_app_timer_options_%: test_app_timer_options.c $(COMMON_DEPS) | $(OUTPUT_DIR)
	$(GCC) $(CFLAGS) $(OPTIONS_CFLAGS_$*) $(OPTIONS_SRC_FILES) $(INCLUDES) -o $@

$(ARDUINO_PROGS): $(OUTPUT_DIR)/test_arduino_app_timer_%: test_arduino_app_timer.c arduino_stub/Arduino.h \
		$(ARDUINO_MODEL_DIR)/arduino_app_timer.c $(ARDUINO_MODEL_DIR)/arduino_app_timer.h $(COMMON_DEPS) | $(OUTPUT_DIR)
	$(GCC) $(CFLAGS) $(OPTIONS_CFLAGS_$*) $(ARDUINO_SRC_FILES) $(ARDUINO_INCLUDES) $(INCLUDES) -o $@

$(POLLING_PROGS): $(OUTPUT_DIR)/test_polling_app_timer_%: test_polling_app_timer.c \
		$(wildcard $(POLLING_MODEL_DIR)/*.c $(POLLING_MODEL_DIR)/*.h) $(COMMON_DEPS) | $(OUTPUT_DIR)
	$(GCC) $(CFLAGS) $(OPTIONS_CFLAGS_$*) $(POLLING_SRC_FILES) -I$(POLLING_MODEL_DIR) $(INCLUDES) -o $@

$(OUTPUT_DIR):
	$(MKDIR) $(OUTPUT_DIR)

clean:
	@$(RMDIR) $(OUTPUT_DIR)
	@echo "Outputs removed"
