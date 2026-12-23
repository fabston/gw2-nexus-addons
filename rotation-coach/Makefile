# Cross-compiles the addon to a Windows x64 DLL with mingw-w64.
#   macOS:  brew install mingw-w64 && make
#   Linux:  apt install g++-mingw-w64-x86-64 make xxd && make
#   make test    -> runs the rotation engine tests natively (no Windows needed)
#   make release -> clean build + tests, stages dist/RotationCoach.dll
#   make publish -> make release, then creates the GitHub release that Nexus updates from

CXX      := x86_64-w64-mingw32-g++
HOSTCXX  ?= c++
OUT      := build/RotationCoach.dll
REPO     := fabston/gw2-nexus-addons

# Single source for the addon version: the VERSION file (major.minor.build, e.g. 0.2.0).
VERSION  := $(strip $(shell cat VERSION))
VPARTS   := $(subst ., ,$(VERSION))
VERDEFS  := -DADDON_VER_MAJOR=$(word 1,$(VPARTS)) -DADDON_VER_MINOR=$(word 2,$(VPARTS)) -DADDON_VER_BUILD=$(word 3,$(VPARTS))

CXXFLAGS := $(VERDEFS) -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type \
            -DNDEBUG -DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN \
            -Ivendor -Ivendor/imgui -Ibuild -Isrc
LDFLAGS  := -shared -static -static-libgcc -static-libstdc++ -Wl,--gc-sections -s -lwinmm -lwininet

SRC      := src/entry.cpp src/rotation.cpp src/gamebinds.cpp src/sound.cpp src/evtc.cpp
IMGUI    := vendor/imgui/imgui.cpp vendor/imgui/imgui_draw.cpp vendor/imgui/imgui_tables.cpp vendor/imgui/imgui_widgets.cpp
OBJ      := $(patsubst %.cpp,build/obj/%.o,$(SRC) $(IMGUI))

all: $(OUT)

$(OUT): $(OBJ)
	$(CXX) $(OBJ) -o $@ $(LDFLAGS)
	@echo "Built $@"

ROTATIONS := $(sort $(wildcard rotations/*.json))

# Every file in rotations/ is built into the DLL and written to the addon folder on first load.
build/rotations.inc: $(ROTATIONS)
	@mkdir -p build
	@: > $@; i=0; for f in $(ROTATIONS); do \
		echo "static const unsigned char kRot_$$i[] = {" >> $@; xxd -i < $$f >> $@; echo "};" >> $@; i=$$((i+1)); done; \
	echo "static const struct { const char* File; const unsigned char* Data; size_t Size; } kBuiltIn[] = {" >> $@; i=0; \
	for f in $(ROTATIONS); do echo "	{ \"$$(basename $$f)\", kRot_$$i, sizeof(kRot_$$i) }," >> $@; i=$$((i+1)); done; \
	echo "};" >> $@

build/obj/src/entry.o: build/rotations.inc src/rotation.h src/gamebinds.h src/sound.h VERSION
build/obj/src/gamebinds.o: src/gamebinds.h
build/obj/src/sound.o: src/sound.h
build/obj/src/rotation.o: src/rotation.h

build/obj/vendor/imgui/%.o: vendor/imgui/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -w -c $< -o $@

build/obj/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

test: build/engine_test build/evtc_test
	./build/engine_test rotations/power_luminary.json rotations/power_luminary_spear.json
	./build/evtc_test tests/data
	@for f in $(ROTATIONS); do ./build/engine_test $$f --parse || exit 1; done

build/engine_test: tests/engine_test.cpp src/rotation.cpp src/rotation.h src/gamebinds.cpp src/gamebinds.h
	@mkdir -p build
	$(HOSTCXX) -std=c++17 -O1 -Wall -Ivendor -Isrc tests/engine_test.cpp src/rotation.cpp src/gamebinds.cpp -o $@

build/evtc_test: tests/evtc_test.cpp src/evtc.cpp src/evtc.h
	@mkdir -p build
	$(HOSTCXX) -std=c++17 -O1 -Wall -Isrc tests/evtc_test.cpp src/evtc.cpp -o $@

# Clean build + tests, then stages the DLL in ../dist ready to attach to a GitHub release.
release:
	@echo "$(VERSION)" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$$' || { echo "VERSION must look like 0.2.0 (found '$(VERSION)')"; exit 1; }
	$(MAKE) clean
	$(MAKE) test
	$(MAKE) all
	@mkdir -p ../dist
	cp $(OUT) ../dist/RotationCoach.dll
	@echo "Release v$(VERSION) is staged in dist/RotationCoach.dll. Run 'make publish' to put it on GitHub."

# Refuses to publish anything that is not exactly what is on GitHub, or a version that already exists.
# (dist/ is build output, so it is left out of the "uncommitted changes" check.)
publish-check:
	@command -v gh >/dev/null || { echo "GitHub CLI not found. Install it: brew install gh && gh auth login"; exit 1; }
	@if gh release view v$(VERSION) --repo $(REPO) >/dev/null 2>&1; then echo "Release v$(VERSION) already exists. Raise the number in VERSION first."; exit 1; fi
	@test -z "$$(git status --porcelain -- ':/' ':(exclude,top)dist')" || { echo "There are uncommitted changes. Commit them first:"; git status --short -- ':/' ':(exclude,top)dist'; exit 1; }
	@git fetch -q origin
	@test "$$(git rev-parse HEAD)" = "$$(git rev-parse '@{u}')" || { echo "This branch is not in sync with GitHub. Push (or pull) first."; exit 1; }

# Builds and creates the GitHub release v<VERSION> with the DLL attached. Nexus updates from there.
#   make publish                      -> release notes generated from the commits
#   make publish NOTES="What changed" -> your own notes
#   make publish DRY_RUN=1            -> build and run every check, but only print the final command
publish: publish-check release
	$(if $(DRY_RUN),@echo "[dry run] would run:",) gh release create v$(VERSION) ../dist/RotationCoach.dll --repo $(REPO) \
		--target $$(git rev-parse HEAD) --title "Rotation Coach v$(VERSION)" $(if $(NOTES),--notes "$(NOTES)",--generate-notes)
	@$(if $(DRY_RUN),true,echo "Published: https://github.com/$(REPO)/releases/tag/v$(VERSION)")

clean:
	rm -rf build

.PHONY: all test release publish publish-check clean
