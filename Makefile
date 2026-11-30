# fastchart: `make` builds ./fastchart, `make test` runs the document self-test.
CXX ?= g++
CXXFLAGS ?= -O2 -g
STD = -std=c++20
# SDL2 headers: system package if installed (libsdl2-dev), else the copy in third_party/sdl2
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null || echo -Ithird_party/sdl2/SDL2 -Ithird_party/sdl2 -D_REENTRANT)
SDL_LIBS := $(shell pkg-config --libs sdl2 2>/dev/null || echo -l:libSDL2-2.0.so.0)
CPPFLAGS += -Ithird_party/imgui -Ithird_party/stb $(SDL_CFLAGS)
LDLIBS += $(SDL_LIBS) -lepoxy -lX11 -lXi -lpthread -ldl

APP_SRC = src/main.cpp src/canvas.cpp src/ui.cpp src/settings.cpp src/theme.cpp src/platform.cpp src/backup.cpp src/doc.cpp src/render.cpp src/export.cpp src/svg.cpp
APP_HDR = src/icons.h src/app.h src/doc.h src/render.h src/settings.h src/theme.h src/platform.h src/backup.h src/export.h
IMGUI_SRC = $(addprefix third_party/imgui/,imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_impl_sdl2.cpp imgui_impl_opengl3.cpp)
OBJ = $(patsubst %.cpp,build/%.o,$(APP_SRC) $(IMGUI_SRC))

# BIN=build/fc-dev builds a second binary and leaves ./fastchart alone (themes/ and assets/ are then found from the cwd).
# Linked aside and renamed, so a running or scripted ./fastchart never sees a half-written file.
BIN ?= fastchart
$(BIN): $(OBJ)
	$(CXX) $(LDFLAGS) -o $@.new $^ $(LDLIBS) && mv -f $@.new $@

build/src/%.o: src/%.cpp $(APP_HDR)
	@mkdir -p $(dir $@)
	$(CXX) $(STD) $(CXXFLAGS) -Wall -Wextra $(CPPFLAGS) -c $< -o $@

build/src/ui.o: assets/MaterialIcons-Regular.ttf  # compiled in with .incbin

# the ImGui GL backend uses epoxy instead of its own loader, so GLX and EGL both work
build/third_party/imgui/imgui_impl_opengl3.o: third_party/imgui/imgui_impl_opengl3.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(STD) $(CXXFLAGS) $(CPPFLAGS) -DIMGUI_IMPL_OPENGL_LOADER_CUSTOM -include epoxy/gl.h -c $< -o $@

build/third_party/%.o: third_party/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(STD) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

test: build/doc_test
	./build/doc_test

build/doc_test: tests/doc_test.cpp src/doc.cpp src/doc.h
	@mkdir -p build
	$(CXX) $(STD) -O1 -g -fsanitize=address,undefined -Wall -Wextra tests/doc_test.cpp src/doc.cpp -o $@

clean:
	rm -rf build fastchart


# drives the real UI with tests/ui_test.txt (needs a display) and diffs the document dumps
# Tests get their own config and data folders: the user's settings and backups stay out of them.
TEST_ENV = XDG_CONFIG_HOME=$(CURDIR)/build/xdg/config XDG_DATA_HOME=$(CURDIR)/build/xdg/data
uitest: fastchart
	rm -rf build/xdg
	$(TEST_ENV) ./fastchart -gpu default -size 1600,1000 -script tests/ui_test.txt | grep -v '^fastchart:\|^wrote\|^X errors\|^touchpad\|^video' | sed 's/ t=[0-9.]*//' > build/ui_test.out
	diff -u tests/ui_test.expected build/ui_test.out && echo "uitest: ok"
	$(TEST_ENV) sh tests/backup_test.sh
	sh tests/headless_test.sh

.PHONY: test uitest clean
