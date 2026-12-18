# Host unit tests for components/zwave_core (no ESP-IDF needed).
#   make -C test/host          build + run
#   make -C test/host run T=engine   run tests whose name contains "engine"

ROOT     := ../..
CORE     := $(ROOT)/components/zwave_core
HUB      := $(ROOT)/components/hub
CAM      := $(ROOT)/components/cam
NETSCAN  := $(ROOT)/components/netscan
KASA     := $(ROOT)/components/kasa
PRESENCE := $(ROOT)/components/presence
MESHL    := $(ROOT)/components/meshlight
NETPLUG  := $(ROOT)/components/netplug
TUYA     := $(ROOT)/components/tuya
WEATHER  := $(ROOT)/components/weather
CJSON    := $(or $(IDF_PATH),/opt/esp/idf)/components/json/cJSON
BUILD    := build

CC       ?= gcc
CFLAGS   := -MMD -MP -std=c11 -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter \
            -fsanitize=address,undefined -fno-omit-frame-pointer \
            -D_DEFAULT_SOURCE -DZW_HOST_BUILD \
            -I$(CORE)/include -I$(CORE)/src -I$(HUB)/include -I$(CAM)/include -I$(NETSCAN)/include -I$(KASA)/include -I$(PRESENCE)/include -I$(MESHL)/include -I$(NETPLUG)/include -I$(TUYA)/include -I$(WEATHER)/include -I$(CJSON) -I.
LDFLAGS  := -fsanitize=address,undefined -lm

CORE_SRC := $(wildcard $(CORE)/src/*.c)
HUB_SRC  := $(wildcard $(HUB)/src/*.c)
CAM_SRC  := $(wildcard $(CAM)/src/*.c)
NS_SRC   := $(wildcard $(NETSCAN)/src/*.c)
KASA_SRC := $(wildcard $(KASA)/src/*.c)
PRESENCE_SRC := $(wildcard $(PRESENCE)/src/*.c)
MESHL_SRC := $(wildcard $(MESHL)/src/*.c)
NETPLUG_SRC := $(wildcard $(NETPLUG)/src/*.c)
TUYA_SRC := $(wildcard $(TUYA)/src/*.c)
WX_SRC   := $(wildcard $(WEATHER)/src/*.c)
TEST_SRC := $(wildcard *.c)
OBJS     := $(patsubst $(CORE)/src/%.c,$(BUILD)/core/%.o,$(CORE_SRC)) \
            $(patsubst $(HUB)/src/%.c,$(BUILD)/hub/%.o,$(HUB_SRC)) \
            $(patsubst $(CAM)/src/%.c,$(BUILD)/cam/%.o,$(CAM_SRC)) \
            $(patsubst $(NETSCAN)/src/%.c,$(BUILD)/netscan/%.o,$(NS_SRC)) \
            $(patsubst $(KASA)/src/%.c,$(BUILD)/kasa/%.o,$(KASA_SRC)) \
            $(patsubst $(PRESENCE)/src/%.c,$(BUILD)/presence/%.o,$(PRESENCE_SRC)) \
            $(patsubst $(MESHL)/src/%.c,$(BUILD)/meshlight/%.o,$(MESHL_SRC)) \
            $(patsubst $(NETPLUG)/src/%.c,$(BUILD)/netplug/%.o,$(NETPLUG_SRC)) \
            $(patsubst $(TUYA)/src/%.c,$(BUILD)/tuya/%.o,$(TUYA_SRC)) \
            $(patsubst $(WEATHER)/src/%.c,$(BUILD)/weather/%.o,$(WX_SRC)) \
            $(patsubst %.c,$(BUILD)/test/%.o,$(TEST_SRC)) \
            $(BUILD)/main/rf_govee.o $(BUILD)/main/rf_davis.o $(BUILD)/main/rf_share.o $(BUILD)/main/rf_mc.o $(BUILD)/main/rf_ft0203.o \
            $(BUILD)/cjson/cJSON.o

.PHONY: all run clean
all: run

$(BUILD)/core/%.o: $(CORE)/src/%.c $(wildcard $(CORE)/include/*.h $(CORE)/src/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/main/%.o: $(ROOT)/main/%.c $(ROOT)/main/rf_govee.h $(ROOT)/main/rf_davis.h $(ROOT)/main/rf_share.h $(ROOT)/main/rf_mc.h $(ROOT)/main/rf_ft0203.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(ROOT)/main -c $< -o $@

$(BUILD)/hub/%.o: $(HUB)/src/%.c $(wildcard $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/cam/%.o: $(CAM)/src/%.c $(wildcard $(CAM)/include/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/netscan/%.o: $(NETSCAN)/src/%.c $(wildcard $(NETSCAN)/include/*.h $(KASA)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kasa/%.o: $(KASA)/src/%.c $(wildcard $(KASA)/include/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/test/%.o: %.c $(wildcard *.h $(CORE)/include/*.h $(CORE)/src/*.h $(HUB)/include/*.h $(CAM)/include/*.h $(NETSCAN)/include/*.h $(KASA)/include/*.h $(PRESENCE)/include/*.h $(MESHL)/include/*.h $(NETPLUG)/include/*.h $(TUYA)/include/*.h $(WEATHER)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/netplug/%.o: $(NETPLUG)/src/%.c $(wildcard $(NETPLUG)/include/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/weather/%.o: $(WEATHER)/src/%.c $(wildcard $(WEATHER)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/tuya/%.o: $(TUYA)/src/%.c $(wildcard $(TUYA)/include/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/presence/%.o: $(PRESENCE)/src/%.c $(wildcard $(PRESENCE)/include/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/meshlight/%.o: $(MESHL)/src/%.c $(wildcard $(MESHL)/include/*.h $(HUB)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/cjson/cJSON.o: $(CJSON)/cJSON.c
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -g -O1 -fsanitize=address,undefined -c $< -o $@

$(BUILD)/tests: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@

run: $(BUILD)/tests
	./$(BUILD)/tests $(T)

clean:
	rm -rf $(BUILD)

# header dependencies from -MMD: a changed header rebuilds every file that includes it
-include $(OBJS:.o=.d)
