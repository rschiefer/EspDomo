# Runs the web UI's JavaScript in V8 against API responses from the simulated stick.
#   make -C test/ui PYTHON=/path/to/python   (needs: pip install mini-racer qrcode)
ROOT   := ../..
CORE   := $(ROOT)/components/zwave_core
HUB    := $(ROOT)/components/hub
CAM    := $(ROOT)/components/cam
MESHL  := $(ROOT)/components/meshlight
CJSON  := $(or $(IDF_PATH),/opt/esp/idf)/components/json/cJSON
PYTHON ?= python3

.PHONY: run clean
run: build/api.json
	$(PYTHON) run_ui.py build/api.json $(ROOT)/main/web/index.html
	$(PYTHON) run_home.py build/api.json $(ROOT)/main/web/home.html
	$(PYTHON) run_qr.py $(ROOT)/main/web

build/uidump: uidump.c $(wildcard $(CORE)/src/*.c $(CORE)/include/*.h $(HUB)/src/*.c $(HUB)/include/*.h $(CAM)/src/*.c $(CAM)/include/*.h $(MESHL)/src/*.c $(MESHL)/include/*.h ../host/*.c ../host/*.h)
	@mkdir -p build
	$(CC) -std=c11 -O1 -g -D_DEFAULT_SOURCE -DZW_HOST_BUILD -DTESTING_NO_MAIN \
	  -I$(CORE)/include -I$(CORE)/src -I$(HUB)/include -I$(CAM)/include -I$(MESHL)/include -I$(CJSON) -I../host \
	  uidump.c ../host/harness.c ../host/sim.c ../host/mock_port.c ../host/testing.c \
	  $(CORE)/src/*.c $(HUB)/src/*.c $(CAM)/src/*.c $(MESHL)/src/*.c $(CJSON)/cJSON.c -lm -o $@

build/api.json: build/uidump
	./build/uidump > $@

clean:
	rm -rf build
