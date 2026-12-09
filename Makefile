# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# AA-EntryNav: wireless Android Auto for EntryNav2 (EntryEVO, Linux ARMv7 hard-float, glibc 2.15).
#
# ARM targets build in the docker image entrynav2-tc:4.7 (GCC 4.7.2 armhf) through toolchain/tc.sh, which mounts the
# project on /work and a copy of the car's system on /sysroot (read-only). From the repository root:
#   bash toolchain/tc.sh make <target>
#
#   all            what the car runs: aa-entrynav, evo-trial and hmiapp/libAAEntryNav.so (ARM)
#   dev-tools      evo-check, evo-capture and evo-ric, read-only diagnostics run by hand on the car, evo-sound, which plays a
#                  test tone on one of the car's sound outputs, and evo-usb, Android Auto's cable link by hand (ARM,
#                  not installed)
#   test-arm-all   every ARM program tests/run_qemu.py runs (ARM)
#   test-host      the tests that run on the PC itself (host compiler, libdbus-1-dev, dbus, protoc, python3-protobuf),
#                  one target each, so give it -j (make check does); as root, also tools/setup.sh in a chroot, with BUSYBOX=$(sh tests/build_busybox.sh)
#   check          what CI runs without a copy of the car's system: style, verify_core, verify_repo, verify_tests,
#                  test-host. What needs the copy runs in tools/verify_arm.py (pre-push hook, publish_release.py)
#   clean          every build output

CXX       = arm-linux-gnueabihf-g++
SYSROOT  ?= /sysroot
ARCH      = -march=armv7-a -mfpu=neon -mfloat-abi=hard
CXXFLAGS ?= -std=gnu++0x -O2 -Wall -Wextra $(ARCH)
CPPFLAGS += -Iplatform -Icore -Icore/include
HDR_ROOT ?= /opt/hdr-armhf/usr
CPPFLAGS += -I$(HDR_ROOT)/include -I$(HDR_ROOT)/include/arm-linux-gnueabihf
CPPFLAGS += -I$(HDR_ROOT)/include/dbus-1.0 -I$(HDR_ROOT)/lib/arm-linux-gnueabihf/dbus-1.0/include

# HU libraries: sysroot paths, plus resolution of transitive dependencies at link time.
LIBDIRS   = -L$(SYSROOT)/usr/lib -L$(SYSROOT)/lib -L$(SYSROOT)/usr/local/lib
RPATHLINK = -Wl,-rpath-link,$(SYSROOT)/usr/lib:$(SYSROOT)/lib:$(SYSROOT)/usr/local/lib
LDSHLIB   = -Wl,--allow-shlib-undefined $(LIBDIRS) $(RPATHLINK)

PLATFORM_SRC = platform/omap_dmabuf.cpp platform/evo_ilm.cpp platform/evo_video.cpp platform/evo_process.cpp
PLATFORM_OBJ = $(PLATFORM_SRC:.cpp=.o)
CORE_SRC = core/aa_session.cpp core/aa_channels.cpp core/aa_messages.cpp core/car_inbox.cpp core/aa_frame.cpp \
           core/aa_tls.cpp core/tcp_server.cpp core/sdr_builder.cpp core/wireless_setup.cpp core/crash_handler.cpp
CORE_OBJ = $(CORE_SRC:.cpp=.o)
# The cluster guidance (platform/kombi_*), in the service and in its tests.
KOMBI_SRC = platform/kombi_phone.cpp platform/kombi_display.cpp platform/kombi_someip.cpp platform/kombi_graph.cpp \
            platform/kombi_client.cpp platform/kombi_guide.cpp platform/kombi_nav.cpp
KOMBI_OBJ = $(KOMBI_SRC:.cpp=.o)
DAEMON_SRC = platform/alps_spp.cpp platform/alps_spp_codec.cpp platform/evo_ap.cpp \
             platform/evo_ap_config.cpp platform/evo_spp_snapshot.cpp platform/evo_touch.cpp platform/evo_knob.cpp \
             platform/vmost_client.cpp platform/evo_control.cpp platform/evo_sdr_sensors.cpp platform/evo_mic.cpp \
             platform/evo_alsa_out.cpp platform/evo_audio.cpp platform/audio_route.cpp \
             $(KOMBI_SRC) platform/evo_bmw_guidance.cpp platform/evo_pill.cpp \
             platform/peek_timing.cpp platform/wireless_loop.cpp platform/service_app.cpp platform/main.cpp \
             $(USB_SRC)
DAEMON_OBJ = $(CORE_OBJ) $(DAEMON_SRC:.cpp=.o)
TRIAL_OBJ = tools/evo_trial.o platform/evo_spp_snapshot.o platform/alps_spp.o platform/alps_spp_codec.o \
            platform/evo_ilm.o platform/evo_process.o platform/evo_ap.o platform/evo_ap_config.o platform/evo_wlan.o \
            platform/vmost_client.o
CHECK_OBJ = tools/evo_check.o platform/alps_spp.o platform/alps_spp_codec.o platform/evo_process.o
CAPTURE_OBJ = tools/evo_capture.o
RIC_OBJ = tools/evo_ric.o
MFL_OBJ = tools/evo_mfl.o platform/vmost_client.o
SOUND_OBJ = tools/evo_sound.o platform/evo_alsa_out.o platform/evo_audio.o platform/audio_route.o \
            platform/vmost_client.o platform/evo_process.o
# Android Auto over a cable: the USB device, the accessory requests and the bridge to the session.
USB_SRC = platform/usb_io.cpp platform/usb_aoa.cpp platform/usb_bridge.cpp platform/usb_link.cpp
USB_TOOL_OBJ = tools/evo_usb.o $(USB_SRC:.cpp=.o) platform/bluez_adapter.o
ARM_OBJ = $(sort $(DAEMON_OBJ) $(PLATFORM_OBJ) $(TRIAL_OBJ) $(CHECK_OBJ) $(CAPTURE_OBJ) $(RIC_OBJ) $(MFL_OBJ) $(SOUND_OBJ) $(USB_TOOL_OBJ))
# The service's modules tests/test_wireless_lifecycle.cpp links around its fake Alps link and handshake.
LIFECYCLE_OBJ = $(PLATFORM_OBJ) platform/evo_touch.o platform/evo_knob.o platform/vmost_client.o platform/evo_control.o \
                platform/evo_mic.o platform/evo_alsa_out.o platform/evo_audio.o platform/audio_route.o platform/evo_pill.o \
                $(KOMBI_OBJ) \
                platform/evo_bmw_guidance.o platform/peek_timing.o $(USB_SRC:.cpp=.o)

VIDEO_LIBS = -l:libxsvideo.so.4 -l:libdrm_omap.so.1 -l:libdrm.so.2 -lpthread -lrt

.PHONY: all daemon hmiapp dev-tools check style clean verify_core verify_binary verify_wireless verify_repo verify_tests \
        verify_hmi_affinity test-host test-touch-live \
        tests/evo-check-host test-arm-all test-pb-arm-build test-sdr-arm-build test-kombi-arm-build \
        test-session-silence-arm-build test-presentation-arm-build test-wireless-lifecycle-arm-build \
        test-gps-arm-build test-trial-arm-build test-hmiapp-arm-build test-spawn-arm-build test-lm-cli-arm-build \
        test-phone-arm-build test-rate-converter-arm-build
all: daemon evo-trial hmiapp

%.o: %.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@

daemon: aa-entrynav
aa-entrynav: $(DAEMON_OBJ) $(PLATFORM_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) $(VIDEO_LIBS) \
	    -l:libssl.so.1.0.0 -l:libcrypto.so.1.0.0 -l:libdbus-1.so.3 -ldl

evo-trial: $(TRIAL_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) -l:libdbus-1.so.3 -lpthread -lrt -ldl

# iDrive PluginApp (installed in /opt/hmi/data/ro/Plugins/AAEntryNav, loaded by HmiMain3D at boot). Its objects are
# position independent and hidden: HmiMain3D only looks up pluginAppInfo, the one symbol the library exports.
HMI_SRC = hmiapp/entry_aa_app.cpp hmiapp/bmw_framework.cpp hmiapp/app_log.cpp hmiapp/app_guards.cpp \
          hmiapp/service_link.cpp hmiapp/car_signals.cpp hmiapp/hold_machine.cpp hmiapp/bt_audio.cpp \
          hmiapp/car_coding.cpp hmiapp/flare_page.cpp hmiapp/qr_code.cpp hmiapp/qr_png.cpp hmiapp/cluster_player.cpp \
          hmiapp/hmi_thread.cpp hmiapp/cluster_title.cpp hmiapp/cover_art.cpp hmiapp/app_step.cpp \
          hmiapp/hmi_affinity.cpp
HMI_OBJ = $(HMI_SRC:.cpp=.o)
HMI_LIBDIRS = -L$(SYSROOT)/opt/hmi/lib -Wl,-rpath-link,$(SYSROOT)/opt/hmi/lib
hmiapp: hmiapp/libAAEntryNav.so
$(HMI_OBJ): hmiapp/%.o: hmiapp/%.cpp
	$(CXX) $(CXXFLAGS) -fPIC -fvisibility=hidden -fvisibility-inlines-hidden -MMD -MP -c $< -o $@
hmiapp/libAAEntryNav.so: $(HMI_OBJ)
	$(CXX) $(CXXFLAGS) -fPIC -shared -Wl,-soname,libAAEntryNav.so $^ -o $@ \
	    $(LDSHLIB) $(HMI_LIBDIRS) -l:libAppFramework.A.so -l:libCoreFramework.A.so -lpthread -ldl

# Read-only diagnostics, run by hand on the car; neither is part of a release.
dev-tools: evo-check evo-capture evo-ric evo-sound evo-usb evo-mfl
evo-check: $(CHECK_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) -l:libdbus-1.so.3 -lpthread -lrt
# Passive SOME/IP recorder (tools/evo_capture.cpp: receive only, nothing sent).
evo-capture: $(CAPTURE_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) -lrt
# Passive recorder of the cluster guidance calls on the session bus (tools/evo_ric.cpp: it listens, and sends
# nothing to BMW's programs), with tools/ric_capture.sh to run it from a laptop on the ENET cable.
evo-ric: $(RIC_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) -l:libdbus-1.so.3 -lpthread -lrt
# Steering wheel buttons, by hand (tools/evo_mfl.cpp): a copy of 0x15.02 and read-only Gets, printed.
evo-mfl: $(MFL_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) -ldl -lrt
# Sound outputs of the car, by hand (tools/evo_sound.cpp): lists them, plays a quiet tone on one. It only needs the C
# library to link (the car's libasound is loaded when it runs), so SOUND_LIBS= builds it without a copy of the car.
SOUND_LIBS ?= $(LDSHLIB)
evo-sound: $(SOUND_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(SOUND_LIBS) -lpthread -lrt -ldl -lm
# Android Auto's cable link by hand (tools/evo_usb.cpp): the kernel's usbfs, and D-Bus to read the car's Bluetooth.
evo-usb: $(USB_TOOL_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDSHLIB) -l:libdbus-1.so.3 -lpthread -lrt

# Checks run on the PC. verify_binary and verify_wireless need the ARM programs and the copy of the car's system.
verify_repo:
	python3 tools/verify_repo.py
verify_core:
	python3 tools/verify_core.py
verify_tests:
	python3 tools/verify_tests.py
verify_hmi_affinity:
	python3 tools/verify_hmi_affinity.py
verify_binary:
	python3 tools/verify_binary.py
verify_wireless:
	python3 tools/verify_wireless.py

# Style tools: on the PATH, or in STYLE_TOOLS (a folder holding clang-format and ruff, e.g. a virtual environment's bin).
STYLE_TOOLS ?=
RUFF ?= $(if $(STYLE_TOOLS),$(STYLE_TOOLS)/ruff,ruff)
SHELLCHECK ?= shellcheck
style:
	python3 tools/format_sources.py --check $(if $(STYLE_TOOLS),--tools $(STYLE_TOOLS))
	$(RUFF) check .
	$(SHELLCHECK) -s sh -S style .githooks/pre-push
	$(SHELLCHECK) -S style toolchain/tc.sh
	$(SHELLCHECK) -s sh -S style tools/setup.sh tools/backup_headunit.sh tools/ric_capture.sh
# JOBS: how many PC tests build and run at once. Three per processor: most of a test's time is spent waiting.
JOBS ?= $(shell expr $$(nproc) '*' 3)
check: style verify_core verify_repo verify_tests verify_hmi_affinity
	$(MAKE) -j$(JOBS) --output-sync=target test-host

# ---- tests on the PC ------------------------------------------------------------------------------------------------
HOST_CXX ?= g++
HOST_FLAGS = -std=c++11 -O1 -g -Wall -Wextra -Werror -Iplatform -Icore -pthread
HOST_DBUS = $(shell pkg-config --cflags --libs dbus-1)
# The session as the fake-phone test links it; the car's TLS 1.2 client method is deprecated in the PC's OpenSSL 3.
SESSION_SRC = $(filter-out core/wireless_setup.cpp core/tcp_server.cpp,$(CORE_SRC))
HOST_SSL_FLAGS = -Wno-deprecated-declarations
# A BMW library read by one test: only on a PC holding a copy of the car system, never in git.
SPP_FIXTURE_LIB = $(HOME)/entrynav2/rootfs/opt/app/usr/BTMedia/evolution/stack/lib/libevo_btappl.so

# evo-check built for the PC: two tests drive it. Phony, so built once per make run, always from the current sources.
tests/evo-check-host:
	$(HOST_CXX) $(HOST_FLAGS) tools/evo_check.cpp platform/alps_spp.cpp platform/alps_spp_codec.cpp \
	    platform/evo_process.cpp $(HOST_DBUS) -o $@

# One target per test, each building its program and running it, so that `make -j` runs them side by side:
#   make -j24 --output-sync=target test-host     (make check does this by itself, with JOBS)
HOST_TESTS = \
    host-evo-elf host-spp-snapshot host-trial-recovery host-evo-ilm host-video-presentation host-evo-input \
    host-evo-control host-peek-timing host-aside-wait host-sdr-g20 host-evo-sdr host-evo-wlan host-knob-fallback \
    host-usb host-usb-link host-spawn-attr host-popup-peek host-hold-machine host-bt-audio-plan \
    host-car-identity host-pin-lock host-qr-code host-flare-link host-qr-png host-crash-guard host-setup \
    host-release-version host-log-profile host-pb host-volume-pill host-volume-filter host-audio-mixer \
    host-rate-converter host-prompt-path \
    host-media-metadata host-utf16 host-hmi-affinity host-smoke-check \
    host-media-key-jump host-wheel-roller host-evo-audio host-aa-frame host-played-acks host-aa-messages host-tcp-server \
    host-no-inherit host-session-phone host-wireless-phone host-parsers host-alps-spp host-bluez-adapter host-kombi-phone host-kombi-display \
    host-kombi-graph host-kombi-guide host-kombi-client host-kombi-nav host-bmw-guidance host-kombi-golden \
    host-evo-gps host-gps-wire-oracle host-evo-capture host-evo-ric
.PHONY: $(HOST_TESTS) tests/fake-vmostclient.so tests/fake-vmostclient-nosym.so tests/fake-asound.so
test-host: $(HOST_TESTS)

host-evo-elf:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_elf.cpp -o tests/test-evo-elf
	if [ -f "$(SPP_FIXTURE_LIB)" ]; then AA_ENTRYNAV_FIXTURE_LIB="$(SPP_FIXTURE_LIB)" ./tests/test-evo-elf; else ./tests/test-evo-elf; fi
host-spp-snapshot:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_spp_snapshot.cpp platform/evo_spp_snapshot.cpp -o tests/test-spp-snapshot
	if [ -f "$(SPP_FIXTURE_LIB)" ]; then AA_ENTRYNAV_FIXTURE_LIB="$(SPP_FIXTURE_LIB)" ./tests/test-spp-snapshot; else echo "SKIP test-spp-snapshot: no copy of the car system"; fi
host-trial-recovery:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_trial_recovery.cpp platform/alps_spp_codec.cpp -o tests/test-trial-recovery
	./tests/test-trial-recovery
host-evo-ilm: tests/evo-check-host
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_ilm.cpp platform/evo_ilm.cpp platform/evo_process.cpp -o tests/test-evo-ilm
	AA_ENTRYNAV_DIAGNOSTIC=./tests/evo-check-host ./tests/test-evo-ilm
host-video-presentation:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_video_presentation.cpp platform/evo_video.cpp -o tests/test-video-presentation
	./tests/test-video-presentation
host-evo-input:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_input.cpp platform/evo_touch.cpp platform/evo_knob.cpp platform/vmost_client.cpp \
	    -ldl -o tests/test-evo-input
	./tests/test-evo-input
host-evo-control:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_control.cpp platform/evo_control.cpp -o tests/test-evo-control
	./tests/test-evo-control
host-peek-timing:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_peek_timing.cpp platform/peek_timing.cpp -o tests/test-peek-timing
	./tests/test-peek-timing
host-aside-wait:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_aside_wait.cpp -o tests/test-aside-wait
	./tests/test-aside-wait
host-sdr-g20:
	$(HOST_CXX) $(HOST_FLAGS) -Icore/include tests/test_sdr_g20.cpp core/sdr_builder.cpp platform/evo_sdr_sensors.cpp -o tests/test-sdr-g20
	./tests/test-sdr-g20
host-evo-sdr:
	$(HOST_CXX) $(HOST_FLAGS) -Icore/include tests/test_evo_sdr.cpp core/sdr_builder.cpp platform/evo_sdr_sensors.cpp -o tests/test-evo-sdr
	./tests/test-evo-sdr
tests/fake-vmostclient.so:
	gcc -std=c99 -Wall -Wextra -Werror -shared -fPIC tests/fake_vmostclient.c -o tests/fake-vmostclient.so
# The same library without its 'connected' symbol.
tests/fake-vmostclient-nosym.so:
	gcc -std=c99 -Wall -Wextra -Werror -shared -fPIC -DFAKE_VMOST_NO_CONNECTED tests/fake_vmostclient.c \
	    -o tests/fake-vmostclient-nosym.so
host-evo-wlan: tests/fake-vmostclient.so tests/fake-vmostclient-nosym.so
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_wlan.cpp platform/evo_wlan.cpp platform/vmost_client.cpp -ldl -o tests/test-evo-wlan
	./tests/test-evo-wlan $(CURDIR)/tests/fake-vmostclient.so $(CURDIR)/tests/fake-vmostclient-nosym.so
host-knob-fallback: tests/fake-vmostclient.so
	$(HOST_CXX) $(HOST_FLAGS) tests/test_knob_fallback.cpp platform/evo_knob.cpp platform/vmost_client.cpp \
	    -ldl -o tests/test-knob-fallback
	./tests/test-knob-fallback $(CURDIR)/tests/fake-vmostclient.so
host-usb:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_usb.cpp $(USB_SRC) -o tests/test-usb
	./tests/test-usb
host-usb-link:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_usb_link.cpp $(USB_SRC) -o tests/test-usb-link
	./tests/test-usb-link
host-spawn-attr:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_spawn_attr.cpp -o tests/test-spawn-attr
	./tests/test-spawn-attr
host-popup-peek:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_popup_peek.cpp -o tests/test-popup-peek
	./tests/test-popup-peek
host-hmi-affinity:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_hmi_affinity.cpp hmiapp/hmi_affinity.cpp -o tests/test-hmi-affinity
	./tests/test-hmi-affinity
host-hold-machine:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_hold_machine.cpp hmiapp/hold_machine.cpp -o tests/test-hold-machine
	./tests/test-hold-machine
host-bt-audio-plan:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_bt_audio_plan.cpp -o tests/test-bt-audio-plan
	./tests/test-bt-audio-plan
host-car-identity:
	$(HOST_CXX) $(HOST_FLAGS) -Icore/include tests/test_car_identity.cpp core/sdr_builder.cpp -o tests/test-car-identity
	./tests/test-car-identity
host-pin-lock:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_pin_lock.cpp -o tests/test-pin-lock
	./tests/test-pin-lock
host-qr-code:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_qr_code.cpp hmiapp/qr_code.cpp -o tests/test-qr-code
	./tests/test-qr-code
host-flare-link:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_flare_link.cpp hmiapp/qr_code.cpp -o tests/test-flare-link
	./tests/test-flare-link
host-qr-png:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_qr_png.cpp hmiapp/qr_png.cpp hmiapp/qr_code.cpp -o tests/test-qr-png
	./tests/test-qr-png
host-crash-guard:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_crash_guard.cpp -o tests/test-crash-guard
	./tests/test-crash-guard
host-setup:
	python3 tests/test_setup.py $(if $(BUSYBOX),--busybox $(BUSYBOX))
host-smoke-check:
	python3 -I tests/test_smoke_check.py
host-release-version:
	python3 -I tests/test_release_version.py
host-log-profile:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_log_profile.cpp -o tests/test-log-profile
	./tests/test-log-profile
host-pb:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_pb.cpp -o tests/test-pb
	./tests/test-pb
host-volume-pill:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_volume_pill.cpp -o tests/test-volume-pill
	./tests/test-volume-pill
host-volume-filter:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_volume_filter.cpp -o tests/test-volume-filter
	./tests/test-volume-filter
host-media-metadata:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_media_metadata.cpp -o tests/test-media-metadata
	./tests/test-media-metadata
host-utf16:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_utf16.cpp -o tests/test-utf16
	./tests/test-utf16
host-audio-mixer:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_audio_mixer.cpp -o tests/test-audio-mixer
	./tests/test-audio-mixer
host-rate-converter:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_rate_converter.cpp -o tests/test-rate-converter
	./tests/test-rate-converter
host-prompt-path:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_prompt_path.cpp -o tests/test-prompt-path
	./tests/test-prompt-path
host-media-key-jump:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_media_key_jump.cpp -o tests/test-media-key-jump
	./tests/test-media-key-jump
host-wheel-roller:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_wheel_roller.cpp -o tests/test-wheel-roller
	./tests/test-wheel-roller
tests/fake-asound.so:
	gcc -std=c99 -Wall -Wextra -Werror -shared -fPIC tests/fake_asound.c -o tests/fake-asound.so
host-evo-audio: tests/fake-asound.so tests/fake-vmostclient.so
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_audio.cpp platform/evo_audio.cpp platform/evo_alsa_out.cpp \
	    platform/audio_route.cpp platform/vmost_client.cpp platform/evo_process.cpp -ldl -o tests/test-evo-audio
	./tests/test-evo-audio $(CURDIR)/tests/fake-asound.so $(CURDIR)/tests/fake-vmostclient.so
host-aa-frame:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_aa_frame.cpp core/aa_frame.cpp -o tests/test-aa-frame
	./tests/test-aa-frame
host-played-acks:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_played_acks.cpp -o tests/test-played-acks
	./tests/test-played-acks
host-aa-messages:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_aa_messages.cpp core/aa_messages.cpp -o tests/test-aa-messages
	./tests/test-aa-messages
host-tcp-server:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_tcp_server.cpp core/tcp_server.cpp -o tests/test-tcp-server
	./tests/test-tcp-server
host-no-inherit:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_no_inherit.cpp core/tcp_server.cpp core/car_inbox.cpp platform/evo_process.cpp \
	    $(KOMBI_SRC) -o tests/test-no-inherit
	./tests/test-no-inherit
host-session-phone:
	$(HOST_CXX) $(HOST_FLAGS) $(HOST_SSL_FLAGS) -Icore/include tests/test_session_phone.cpp $(SESSION_SRC) -lssl -lcrypto \
	    -o tests/test-session-phone
	./tests/test-session-phone tests/fixtures/session_phone.golden
host-wireless-phone:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_wireless_phone.cpp core/wireless_setup.cpp -o tests/test-wireless-phone
	./tests/test-wireless-phone tests/fixtures/wireless_phone.golden
host-parsers:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_parsers.cpp platform/alps_spp_codec.cpp platform/evo_ap_config.cpp -o tests/test-parsers
	./tests/test-parsers
host-alps-spp: tests/evo-check-host
	$(HOST_CXX) $(HOST_FLAGS) tests/test_alps_spp.cpp platform/alps_spp.cpp platform/alps_spp_codec.cpp platform/evo_process.cpp $(HOST_DBUS) -o tests/test-alps-spp
	env -u XDG_RUNTIME_DIR dbus-run-session -- sh -c 'DBUS_SYSTEM_BUS_ADDRESS="$$DBUS_SESSION_BUS_ADDRESS" AA_ENTRYNAV_TEST_BUS=1 AA_ENTRYNAV_DIAGNOSTIC=./tests/evo-check-host ./tests/test-alps-spp'
host-bluez-adapter:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_bluez_adapter.cpp platform/bluez_adapter.cpp $(HOST_DBUS) -o tests/test-bluez-adapter
	env -u XDG_RUNTIME_DIR dbus-run-session -- sh -c 'DBUS_SYSTEM_BUS_ADDRESS="$$DBUS_SESSION_BUS_ADDRESS" ./tests/test-bluez-adapter'
host-kombi-phone:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_phone.cpp platform/kombi_phone.cpp -o tests/test-kombi-phone
	./tests/test-kombi-phone
host-kombi-display:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_display.cpp platform/kombi_display.cpp platform/kombi_phone.cpp \
	    -o tests/test-kombi-display
	./tests/test-kombi-display
host-kombi-graph:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_graph.cpp platform/kombi_graph.cpp platform/kombi_someip.cpp \
	    -o tests/test-kombi-graph
	./tests/test-kombi-graph
host-kombi-guide:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_guide.cpp $(KOMBI_SRC) -o tests/test-kombi-guide
	./tests/test-kombi-guide
host-kombi-client:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_client.cpp $(KOMBI_SRC) -o tests/test-kombi-client
	./tests/test-kombi-client
host-kombi-nav:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_nav.cpp $(KOMBI_SRC) -o tests/test-kombi-nav
	./tests/test-kombi-nav
host-bmw-guidance:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_bmw_guidance.cpp platform/evo_bmw_guidance.cpp $(HOST_DBUS) -o tests/test-bmw-guidance
	env -u XDG_RUNTIME_DIR dbus-run-session -- ./tests/test-bmw-guidance
host-kombi-golden:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_kombi_golden.cpp $(KOMBI_SRC) -o tests/test-kombi-golden
	./tests/test-kombi-golden
host-evo-gps:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_gps.cpp -o tests/test-evo-gps
	./tests/test-evo-gps
host-gps-wire-oracle: host-evo-gps
	python3 tests/test_gps_wire_oracle.py
host-evo-capture:
	$(HOST_CXX) $(HOST_FLAGS) tools/evo_capture.cpp -o tests/test-evo-capture
	./tests/test-evo-capture --selftest
host-evo-ric:
	$(HOST_CXX) $(HOST_FLAGS) tools/evo_ric.cpp $(HOST_DBUS) -o tests/test-evo-ric
	env -u XDG_RUNTIME_DIR dbus-run-session -- ./tests/test-evo-ric --selftest

# Root only (AF_PACKET): sudo make test-touch-live. Loopback traffic, no other interface touched.
test-touch-live:
	$(HOST_CXX) $(HOST_FLAGS) tests/test_evo_touch_live.cpp platform/evo_touch.cpp -o tests/test-evo-touch-live
	./tests/test-evo-touch-live

# ---- ARM tests, run on the PC under QEMU with the car's libraries (tests/run_qemu.py) --------------------------------
# test-spawn-attr-arm checks how the app starts the service from HmiMain3D with the HU's own glibc 2.15.
test-arm-all: dev-tools test-pb-arm-build test-sdr-arm-build test-kombi-arm-build test-session-silence-arm-build \
              test-presentation-arm-build test-wireless-lifecycle-arm-build test-gps-arm-build test-trial-arm-build \
              test-hmiapp-arm-build test-spawn-arm-build test-lm-cli-arm-build test-phone-arm-build \
              test-control-arm-build test-rate-converter-arm-build

test-rate-converter-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_rate_converter.cpp -o tests/test-rate-converter-arm $(LDSHLIB)

test-pb-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_pb.cpp -o tests/test-pb-arm $(LDSHLIB) -lrt

# The control channel with the car's glibc: abstract name, sender credentials, never waiting (tests/test_evo_control.cpp).
test-control-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_evo_control.cpp platform/evo_control.cpp -o tests/test-evo-control-arm \
	    $(LDSHLIB) -lpthread -lrt

test-spawn-arm-build:
	$(CXX) $(CXXFLAGS) tests/test_spawn_attr.cpp -o tests/test-spawn-attr-arm $(LDSHLIB)

test-hmiapp-arm-build: hmiapp/libAAEntryNav.so
	$(CXX) $(CXXFLAGS) tests/test_hmiapp_load.cpp -o tests/test-hmiapp-load-arm $(LDSHLIB) $(HMI_LIBDIRS) -ldl
	$(CXX) $(CXXFLAGS) tests/test_hold_machine.cpp hmiapp/hold_machine.cpp -o tests/test-hold-machine-arm $(LDSHLIB) -lrt

# LD_PRELOAD stub for the car's own LayerManagerControl (tests/test_real_lm_cli.py).
test-lm-cli-arm-build:
	arm-linux-gnueabihf-gcc $(ARCH) -std=c99 -Wall -Wextra -shared -fPIC tests/lm_cli_stub.c -o tests/lm-cli-stub.so

test-gps-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_evo_gps.cpp -o tests/test-evo-gps-arm $(LDSHLIB) -lrt

test-trial-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_spp_snapshot.cpp platform/evo_spp_snapshot.cpp -o tests/test-spp-snapshot-arm $(LDSHLIB)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_evo_elf.cpp -o tests/test-evo-elf-arm $(LDSHLIB)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_trial_recovery.cpp platform/alps_spp_codec.cpp -o tests/test-trial-recovery-arm $(LDSHLIB) -lrt

test-kombi-arm-build: $(KOMBI_OBJ)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_phone.cpp platform/kombi_phone.o -o tests/test-kombi-phone-arm $(LDSHLIB)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_display.cpp platform/kombi_display.o platform/kombi_phone.o \
	    -o tests/test-kombi-display-arm $(LDSHLIB)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_graph.cpp platform/kombi_graph.o platform/kombi_someip.o \
	    -o tests/test-kombi-graph-arm $(LDSHLIB)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_guide.cpp $(KOMBI_OBJ) -o tests/test-kombi-guide-arm $(LDSHLIB) -lpthread -lrt
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_client.cpp $(KOMBI_OBJ) -o tests/test-kombi-client-arm $(LDSHLIB) -lpthread -lrt
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_nav.cpp $(KOMBI_OBJ) -o tests/test-kombi-nav-arm $(LDSHLIB) -lpthread -lrt
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_kombi_golden.cpp $(KOMBI_OBJ) -o tests/test-kombi-golden-arm $(LDSHLIB) -lpthread -lrt

test-sdr-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_sdr_g20.cpp core/sdr_builder.cpp platform/evo_sdr_sensors.cpp -o tests/test-sdr-g20-arm $(LDSHLIB)

# A fake phone against the session (the car's libssl on both sides) and against the Bluetooth handshake.
test-phone-arm-build: $(CORE_OBJ)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_session_phone.cpp $(filter-out core/wireless_setup.o core/tcp_server.o,$(CORE_OBJ)) \
	    -o tests/test-session-phone-arm $(LDSHLIB) -lpthread -lrt -l:libssl.so.1.0.0 -l:libcrypto.so.1.0.0 -ldl
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_wireless_phone.cpp core/wireless_setup.o -o tests/test-wireless-phone-arm \
	    $(LDSHLIB) -lpthread -lrt

test-session-silence-arm-build: $(CORE_OBJ)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -ffunction-sections -fdata-sections tests/test_session_silence.cpp \
	    $(filter-out core/wireless_setup.o,$(CORE_OBJ)) \
	    -Wl,--gc-sections -o tests/test-session-silence-arm $(LDSHLIB) -lpthread -lrt -l:libssl.so.1.0.0 -l:libcrypto.so.1.0.0 -ldl

test-presentation-arm-build:
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_video_presentation.cpp platform/evo_video.cpp -o tests/test-video-presentation-arm $(LDSHLIB) -lpthread -lrt
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) tests/test_evo_input.cpp platform/evo_touch.cpp platform/evo_knob.cpp platform/vmost_client.cpp \
	    -o tests/test-evo-input-arm $(LDSHLIB) -lpthread -ldl -lrt

# service_app and wireless_loop are compiled here in sections: what the test never calls (the SPP refresh) drops out.
test-wireless-lifecycle-arm-build: $(CORE_OBJ) $(LIFECYCLE_OBJ)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -ffunction-sections -fdata-sections tests/test_wireless_lifecycle.cpp \
	    platform/service_app.cpp platform/wireless_loop.cpp $(filter-out core/wireless_setup.o,$(CORE_OBJ)) $(LIFECYCLE_OBJ) \
	    -Wl,--gc-sections -o tests/test-wireless-lifecycle-arm $(LDSHLIB) $(VIDEO_LIBS) -l:libssl.so.1.0.0 -l:libcrypto.so.1.0.0 -l:libdbus-1.so.3 -ldl

clean:
	rm -f $(ARM_OBJ) $(ARM_OBJ:.o=.d) $(HMI_OBJ) $(HMI_OBJ:.o=.d) aa-entrynav evo-trial evo-check evo-capture evo-ric evo-sound evo-usb \
	    hmiapp/libAAEntryNav.so hmiapp/AAEntryNav_ALL_Texts.zip hmiapp/AAEntryNav_ALL_Images.zip \
	    tests/test-* tests/evo-check-host tests/*.so

-include $(ARM_OBJ:.o=.d) $(HMI_OBJ:.o=.d)
