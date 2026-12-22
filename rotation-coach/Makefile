# Cross-compiles the addon to a Windows x64 DLL with mingw-w64.
#   macOS:  brew install mingw-w64 && make
#   Linux:  apt install g++-mingw-w64-x86-64 make xxd && make
#   make test    -> runs the rotation engine tests natively (no Windows needed)
#   make release -> clean build + tests, stages dist/RotationCoach.dll for a GitHub release

CXX      := x86_64-w64-mingw32-g++
HOSTCXX  ?= c++
OUT      := build/RotationCoach.dll

# Single source for the addon version: the VERSION file (major.minor.build, e.g. 0.2.0).
VERSION  := $(strip $(shell cat VERSION))
VPARTS   := $(subst ., ,$(VERSION))
VERDEFS  := -DADDON_VER_MAJOR=$(word 1,$(VPARTS)) -DADDON_VER_MINOR=$(word 2,$(VPARTS)) -DADDON_VER_BUILD=$(word 3,$(VPARTS))

CXXFLAGS := $(VERDEFS) -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type \
            -DNDEBUG -DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN \
            -Ivendor -Ivendor/imgui -Ibuild -Isrc
LDFLAGS  := -shared -static -static-libgcc -static-libstdc++ -Wl,--gc-sections -s

SRC      := src/entry.cpp src/rotation.cpp
IMGUI    := vendor/imgui/imgui.cpp vendor/imgui/imgui_draw.cpp vendor/imgui/imgui_tables.cpp vendor/imgui/imgui_widgets.cpp
OBJ      := $(patsubst %.cpp,build/obj/%.o,$(SRC) $(IMGUI))

all: $(OUT)

$(OUT): $(OBJ)
	$(CXX) $(OBJ) -o $@ $(LDFLAGS)
	@echo "Built $@"

build/default_rotation.inc: rotations/power_luminary.json
	@mkdir -p build
	(echo 'static const unsigned char kDefaultRotation[] = {'; xxd -i < $<; echo '};') > $@

build/obj/src/entry.o: build/default_rotation.inc src/rotation.h VERSION
build/obj/src/rotation.o: src/rotation.h

build/obj/vendor/imgui/%.o: vendor/imgui/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -w -c $< -o $@

build/obj/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

test: build/engine_test
	./build/engine_test rotations/power_luminary.json

build/engine_test: tests/engine_test.cpp src/rotation.cpp src/rotation.h
	@mkdir -p build
	$(HOSTCXX) -std=c++17 -O1 -Wall -Ivendor -Isrc tests/engine_test.cpp src/rotation.cpp -o $@

# Clean build + tests, then stages the DLL in ../dist ready to attach to a GitHub release.
release:
	@echo "$(VERSION)" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$$' || { echo "VERSION must look like 0.2.0 (found '$(VERSION)')"; exit 1; }
	$(MAKE) clean
	$(MAKE) test
	$(MAKE) all
	@mkdir -p ../dist
	cp $(OUT) ../dist/RotationCoach.dll
	@echo ""
	@echo "Release v$(VERSION) is staged in dist/RotationCoach.dll. To publish it:"
	@echo "  1. Commit and push (including dist/RotationCoach.dll and VERSION)."
	@echo "  2. On GitHub: Releases > Draft a new release, tag v$(VERSION), attach dist/RotationCoach.dll, publish."
	@echo "     With the GitHub CLI:  gh release create v$(VERSION) ../dist/RotationCoach.dll --title v$(VERSION) --notes \"...\""
	@echo "Nexus only offers the update if v$(VERSION) is higher than the version players have installed."

clean:
	rm -rf build

.PHONY: all test release clean
