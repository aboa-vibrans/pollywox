# Pollywox - Aboa Vibrans
#
#   make             everything: rendered UI, MPC/Force plugin folder, native Linux VST + host
#   make art         render the photoreal UI assets with Blender (incremental; QUICK=1 for fast drafts)
#   make mpc         MPC / Force plugin folder: build/Aboa Vibrans - VST - Pollywox/
#   make native      Linux VST2 with editor (build/linux/vst/Pollywox/) + pollywox-host
#   make run         build native and start the host
#   make test        SDK host simulator checks on the plugin
#   make check-ui    offscreen editor snapshots -> build/snapshots/
#   make demo        render every built-in program to build/demo/*.wav (offline, prints CPU cost)
#   make install-vst copy the Linux VST to ~/.vst/Pollywox
#   make package     zip of the MPC folder for sharing (SDK package.py)
#
# Variables: SDK (path to mpc-plugin-builder-sdk), BLENDER, QUICK=1, FORCE=1,
#            TEXT_SCALE=1.4 (all text sizes; default from "textScale" in ui/layout.json)

SDK      ?= ../mpc-plugin-builder-sdk
PY       ?= python3
BLENDER  ?= blender
NAME     := Pollywox
FOLDER   := Aboa Vibrans - VST - Pollywox
NATIVE   := build/linux
VSTDIR   := $(NATIVE)/vst/Pollywox
UIDIR    := $(VSTDIR)/pollywox-ui
ART_FLAGS := $(if $(QUICK),--quick) $(if $(FORCE),--force) $(if $(TEXT_SCALE),--text-scale $(TEXT_SCALE))

.PHONY: all art params skin mpc native native-bin ui-assets run test check-ui demo install-vst package clean distclean

all: mpc native

# Parameter list from a native SDK build (needed by the skin generator and the editor).
params: build/params.json
build/params.json: src/Pollywox.cpp plugin.json
	$(PY) $(SDK)/tools/build.py . --target native

art: build/params.json
	BLENDER=$(BLENDER) $(PY) tools/render_art.py $(ART_FLAGS)

skin: art
	$(PY) tools/gen_skin.py

mpc: skin
	$(PY) $(SDK)/tools/build.py .

native: native-bin ui-assets

native-bin: build/params.json
	cmake -S . -B build/cmake -G Ninja -DSDK_DIR=$(abspath $(SDK)) -DCMAKE_BUILD_TYPE=Release >/dev/null
	cmake --build build/cmake

ui-assets: art
	rm -rf "$(UIDIR)" && mkdir -p "$(UIDIR)"
	cp build/params.json build/art/ui.json "$(UIDIR)/"
	$(PY) -c "import json,shutil;u=json.load(open('build/art/ui.json'));fs={p['background'] for p in u['pages']};[fs.update([w[k] for k in ('image','cap','on','off','glass') if w.get(k)]) for p in u['pages'] for w in p['widgets']];[shutil.copy('build/art/'+f,'$(UIDIR)/'+f) for f in fs];print('ui-assets: %d images -> $(UIDIR)' % len(fs))"

run: native
	$(NATIVE)/pollywox-host $(if $(TEXT_SCALE),--text-scale $(TEXT_SCALE))

test: build/params.json
	$(SDK)/.sdk-tools/host_sim build/native/pollywox.so test --wav build/test.wav

check-ui: native
	mkdir -p build/snapshots
	$(NATIVE)/pollywox-snapshot $(VSTDIR)/pollywox.so $(UIDIR) build/snapshots/default
	$(NATIVE)/pollywox-snapshot $(VSTDIR)/pollywox.so $(UIDIR) build/snapshots/program2 --program 2

demo: native-bin
	mkdir -p build/demo
	for p in 0 1 2 3 4 5 6 7; do $(NATIVE)/pollywox-render build/native/pollywox.so build/demo/program$$p.wav --program $$p --seconds 4 --seq 48:0.1:1.2,55:0.8:1.0,60:1.9:1.4; done

install-vst: native
	mkdir -p ~/.vst && rm -rf ~/.vst/Pollywox && cp -r $(VSTDIR) ~/.vst/Pollywox
	@echo "installed ~/.vst/Pollywox"

package: mpc
	$(PY) $(SDK)/tools/package.py .

clean:
	rm -rf build/cmake build/linux build/native "build/$(FOLDER)" build/snapshots skins

distclean:
	rm -rf build skins
