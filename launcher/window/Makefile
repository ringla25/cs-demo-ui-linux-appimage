# cs-demo-ui's window on Linux (SDL3 and OpenGL). `make` builds ./cs-demo-ui; hud-launcher must sit next to it.

CXX ?= g++
VERSION ?= $(shell git -C ../.. describe --tags --always 2>/dev/null || echo dev)-linux
CXXFLAGS = -std=c++17 -O2 -Wall -Wno-switch -Wno-unknown-pragmas -DNDEBUG -DIMGUI_USE_WCHAR32 \
		   -DHUD_VERSION='"$(VERSION)"' -DHUD_FONTS_DIR=$(abspath ../../fonts/saira-semi-condensed) \
		   $(shell pkg-config --cflags sdl3)
# tools/appimage.sh links SDL3 in by setting SDL_LIBS to its static library.
SDL_LIBS ?= $(shell pkg-config --libs sdl3)
LIBS = $(SDL_LIBS) -lGL -ldl -pthread
LDFLAGS ?=

PLUGIN = ../../plugin/cs2-server-plugin
IMGUI = $(PLUGIN)/deps/imgui
INCLUDE_DIRS = -I. -I../core -I../../shared -I$(PLUGIN) -I$(IMGUI) -I$(IMGUI)/backends

SRC_FILES = main_linux.cpp window_ui.cpp \
			../core/command_line.cpp ../core/config.cpp ../core/demo_kind.cpp ../core/events.cpp \
			../core/recent.cpp ../core/window_model.cpp \
			../../shared/text.cpp ../../shared/posix_files.cpp \
			$(IMGUI)/imgui.cpp $(IMGUI)/imgui_draw.cpp $(IMGUI)/imgui_tables.cpp $(IMGUI)/imgui_widgets.cpp \
			$(IMGUI)/backends/imgui_impl_sdl3.cpp $(IMGUI)/backends/imgui_impl_opengl3.cpp

TARGET = cs-demo-ui

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC_FILES) $(wildcard *.h ../core/*.h ../../shared/*.h)
	$(CXX) $(CXXFLAGS) $(INCLUDE_DIRS) -o $@ $(SRC_FILES) $(LIBS) $(LDFLAGS)

clean:
	rm -f $(TARGET)
