# hud-launcher for Linux. `make` builds ./hud-launcher; `make package` also builds the window (../window) and gathers
# both with the plugin, the Vulkan layer and hud-history in ../../out/linux/cs-demo-ui/.

CXX ?= g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wno-switch -Wno-unknown-pragmas -DNDEBUG -DHUD_VERSION='"$(VERSION)"'
LDFLAGS ?=
VERSION ?= $(shell git -C ../.. describe --tags --always 2>/dev/null || echo dev)-linux

PLUGIN = ../../plugin/cs2-server-plugin
INCLUDE_DIRS = -I../core -I../../shared -I$(PLUGIN)

SRC_FILES = main.cpp \
			../core/command_line.cpp \
			../core/config.cpp \
			../core/events.cpp \
			../core/status.cpp \
			../core/demo_kind.cpp \
			../core/history_cache.cpp \
			../core/journal.cpp \
			../core/player.cpp \
			../core/summary.cpp \
			../core/vdf.cpp \
			../../shared/gameinfo_session.cpp \
			../../shared/text.cpp \
			../../shared/posix_files.cpp \
			$(PLUGIN)/hud_shot_index.cpp \
			$(PLUGIN)/hud_kills.cpp \
			$(PLUGIN)/hud_panel_model.cpp \
			$(PLUGIN)/hud_history_file.cpp \
			$(PLUGIN)/hud_history_store.cpp \
			$(PLUGIN)/hud_recovery.cpp \
			$(PLUGIN)/hud_game_shot.cpp \
			$(PLUGIN)/hud_shots.cpp \
			$(PLUGIN)/hud_weapon.cpp \
			$(PLUGIN)/hud_speed_history.cpp

TARGET = hud-launcher
OUT = ../../out/linux/cs-demo-ui

.PHONY: all package clean

all: $(TARGET)

$(TARGET): $(SRC_FILES) $(wildcard ../core/*.h ../../shared/*.h)
	$(CXX) $(CXXFLAGS) $(INCLUDE_DIRS) -o $@ $(SRC_FILES) -pthread $(LDFLAGS)

package: $(TARGET)
	$(MAKE) -C ../window
	mkdir -p $(OUT)
	rm -f $(OUT)/cs-demo-ui
	cp ../window/cs-demo-ui $(TARGET) ../../static/cs2/libserver.so ../../static/cs2/libcsdm_vulkan_layer.so $(OUT)/
	if [ -f ../../out/linux/hud-history ]; then cp ../../out/linux/hud-history $(OUT)/; fi
	cp ../../LICENSE ../../THIRD-PARTY-NOTICES.md $(OUT)/

clean:
	rm -f $(TARGET)
