// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// aa-entrynav service: wireless Android Auto on the EntryNav2 head unit, from Bluetooth setup to the picture.

// This file reads the command line, wires the components and runs the main loop. The service's state and callbacks
// are in service_app, the picture's peeks in peek_timing, the Bluetooth half of a wireless start in wireless_loop.
// clang-format off
#include "alps_spp.hpp"
#include "audio_route.hpp"
#include "evo_ap.hpp"
#include "evo_video.hpp"
#include "evo_touch.hpp"
#include "evo_knob.hpp"
#include "evo_control.hpp"
#include "evo_spp_snapshot.hpp"
#include "evo_trial_state.hpp"
#include "evo_trial_wireless.hpp"
#include "evo_log.hpp"
#include "evo_pill.hpp"
#include "evo_bmw_guidance.hpp"
#include "kombi_nav.hpp"
#include "evo_gps.hpp"
#include "service_app.hpp"
#include "service_contract.hpp"
#include "aa_session.hpp"
#include "tcp_server.hpp"
#include "crash_handler.hpp"
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <cerrno>
// clang-format on

namespace {
volatile sig_atomic_t quit = 0;
void onSignal(int) {
    quit = 1;
}
// This car's fixed values, observed working on the car. There are no runtime settings.
const uint16_t kAaPort = 50000;  // TCP port told to the phone during the Bluetooth handshake
const unsigned kTrialMaxSeconds = 180;
// How long a phone on the cable is given to end its session as the service stops: the iDrive app sends SIGTERM
// 3 s after "quit" (hmiapp/service_link.cpp).
const uint32_t kCableGoodbyeMs = 500;

// Unsigned number from a command-line argument (decimal or 0x hex), at most max.
bool parseNumber(const char* s, unsigned long max, unsigned long& out) {
    if (!s || !*s || *s == '-') {
        return false;
    }
    char* end;
    errno = 0;
    const unsigned long v = strtoul(s, &end, 0);
    if (errno || *end || v > max) {
        return false;
    }
    out = v;
    return true;
}
// What evo-trial hands over on the command line: the Alps state it saved, checked again before each step.
struct TrialBaseline {
    const char* alpsPid;
    const char* alpsStart;
    const char* uuidPair;
};
bool trialReady(evo::SppSnapshotReader& reader, unsigned instance, const TrialBaseline& baseline) {
    const char* pid = baseline.alpsPid;
    const char* identity = baseline.alpsStart;
    const char* pair = baseline.uuidPair;
    char expected[32];
    snprintf(expected, sizeof(expected), "%d", reader.pid());
    evo::SppSlotSnapshot slot;
    bool ok = pid && identity && pair && evo::aaSlotAllowed(instance) && !strcmp(expected, pid) &&
              reader.identity() == identity && reader.read(instance, slot) &&
              evo::trialSnapshotMatchesBaseline(slot, pair);
    if (!ok) {
        ELOG("Main", "Alps state changed since evo-trial saved it: start refused");
    }
    return ok;
}
// The playback thread and the session thread say how much of the phone's music has been played.
void onMediaPlayed(size_t bytes, void* session) {
    static_cast<aa::AASession*>(session)->postMediaPlayed(bytes);
}

void usage(const char* argv0) {
    printf(
        "Usage: %s --monitor | --introspect | --run [options]\n"
        "  --monitor     watch SPP/DM; no UUID, DataReq or configuration change\n"
        "  --introspect  read the Alps API and the SPP configuration 0x6203\n"
        "  --run         register the Android Auto UUID and open the TCP server (50000)\n"
        "Options of --run, given by evo-trial:\n"
        "  --configure-spp        allow setting 0x6203 to 1 when needed\n"
        "  --spp-instance N       the Alps SPP slot evo-trial chose: 5, or 0 (default) where 5 is not started\n"
        "  --cable-only           Android Auto over the cable only (needs the usb file): no hotspot, no Bluetooth "
        "change\n"
        "  --no-video             no picture\n"
        "  --input forward|observe|off   controller and touchscreen to AA, only logged, or ignored\n"
        "  --service | --trial-seconds N (180 at most)\n"
        "  --alps-pid P --alps-start S --uuid-pair HEX   Alps state saved by evo-trial, checked before each step\n",
        argv0);
}
}  // namespace

int main(int argc, char** argv) {
    // The sound route helper, run by the service itself (audio_route.hpp): nothing else of the service starts.
    if (argc == 4 && !strcmp(argv[1], "--audio-route")) {
        return evo::audioRouteMain(argv[2], argv[3]);
    }
    bool run = false, monitor = false, introspect = false, configure = false, video = true, service = false;
    bool cableOnly = false;
    const char* inputArg = nullptr;
    unsigned long trialSeconds = 0;
    unsigned long sppInstance = evo::kAaFallbackSlot;
    TrialBaseline baseline = {nullptr, nullptr, nullptr};
    for (int i = 1; i < argc; ++i) {
        const char* value = i + 1 < argc ? argv[i + 1] : nullptr;
        if (!strcmp(argv[i], "--input") && value) {
            inputArg = value;
            ++i;
        } else if (!strcmp(argv[i], "--trial-seconds") && value) {
            if (!parseNumber(value, kTrialMaxSeconds, trialSeconds) || !trialSeconds) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else if (!strcmp(argv[i], "--spp-instance") && value) {
            if (!parseNumber(value, evo::kAaSlot, sppInstance) || !evo::aaSlotAllowed(sppInstance)) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else if (!strcmp(argv[i], "--alps-pid") && value) {
            baseline.alpsPid = value;
            ++i;
        } else if (!strcmp(argv[i], "--alps-start") && value) {
            baseline.alpsStart = value;
            ++i;
        } else if (!strcmp(argv[i], "--uuid-pair") && value) {
            baseline.uuidPair = value;
            ++i;
        } else if (!strcmp(argv[i], "--service")) {
            service = true;  // started by the iDrive app through evo-trial: no time limit, same safety checks
        } else if (!strcmp(argv[i], "--run")) {
            run = true;
        } else if (!strcmp(argv[i], "--monitor")) {
            monitor = true;
        } else if (!strcmp(argv[i], "--introspect")) {
            introspect = true;
        } else if (!strcmp(argv[i], "--configure-spp")) {
            configure = true;
        } else if (!strcmp(argv[i], "--cable-only")) {
            cableOnly = true;  // the wireless-off setting: the car's Bluetooth and hotspot are not touched
        } else if (!strcmp(argv[i], "--no-video")) {
            video = false;
        } else {
            usage(argv[0]);
            return !strcmp(argv[i], "--help") ? 0 : 2;
        }
    }
    if (static_cast<int>(run) + monitor + introspect != 1 || (!run && (configure || !video || cableOnly)) ||
        (cableOnly && configure)) {
        usage(argv[0]);
        return 2;
    }
    aa::installProcessGuards();
    // A crash must not leave an Android Auto arrow on the cluster: cancelled after the crash line is logged.
    aa::setFatalHook(evo::kombi::Arrows::onFatalSignal);
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGHUP, onSignal);
    const unsigned instance = static_cast<unsigned>(sppInstance);
    if (!run) {
        evo::AlpsSppLink bt;
        bt.setMonitorOnly(true);
        if (!bt.start(static_cast<uint8_t>(instance))) {
            return 1;
        }
        if (introspect) {
            std::string xml = bt.introspect("/org/alps/evolution/hli");
            printf("%s\n", xml.c_str());
            std::vector<uint8_t> cfg;
            bool ok = bt.readConfiguration(instance, 0x6203, cfg, 2000);
            if (ok && cfg.size() == 1) {
                ELOG("Main", "instance %u: spp_data_interface=%u", instance, cfg[0]);
            }
            return xml.empty() || !ok ? 1 : 0;
        }
        while (!quit && bt.running()) {
            usleep(100000);
        }
        return quit ? 0 : 1;
    }
    evo::InputMode input = evo::INPUT_OFF;
    if (!evo::parseInputMode(inputArg, input)) {
        ELOG("Main", "invalid --input (forward, observe or off)");
        return 2;
    }
    if (service && trialSeconds) {
        ELOG("Main", "--service and --trial-seconds cannot be combined");
        return 2;
    }
    if (cableOnly && access(evo::contract::kUsb, F_OK) != 0) {
        ELOG("Main", "wireless Android Auto is off and the cable is off too: nothing to run");
        return 2;
    }
    // Alps baseline/child snapshot checks; none on the cable alone, which changes nothing in the car's Bluetooth.
    const bool guarded = (trialSeconds || service) && !cableOnly;
    setenv("XDG_RUNTIME_DIR", "/run/system/0", 0);  // read by the Wayland library (picture, volume pill)
    evo::ServiceApp app(kAaPort, video, &quit);
    app.session.setTouchForwarding(input == evo::INPUT_FORWARD);
    app.session.setVehicleFile(evo::contract::kVehicle);  // the car's model and year, written at installation
    // The car's own details from the iDrive app: its series recognises a MINI's round surround.
    app.session.setCarFile(evo::contract::kCarFile);
    // The picture fits the car's screen (core/canvas.hpp). Unreadable or with no canvas to fit it, the reference
    // car's 1280x480 stays, and the picture's own check refuses a screen of another size (EvoVideo::init).
    if (video) {
        evo::EvoIlm ilm;
        uint32_t w = 0, h = 0;
        aa::Canvas canvas;
        if (!ilm.screenSize(w, h)) {
            ELOG("Main", "screen size unreadable: %ux%u assumed", app.panelWidth, app.panelHeight);
        } else if (!aa::canvasFor(w, h, false, canvas)) {
            ELOG("Main", "no Android Auto picture fits the %ux%u screen: the picture will not start", w, h);
        } else {
            app.panelWidth = w;
            app.panelHeight = h;
        }
    }
    // Over the cable, the hd canvas shrunk onto the panel, unless the video-720 file asks for the standard one, or the
    // screen has none. A phone on Wi-Fi always gets the standard canvas. Should the decoder refuse the hd one, the
    // service falls back to the standard one by itself (ServiceApp::startSession).
    app.videoConfig = evo::EvoVideoConfig(access(evo::contract::kVideo720, F_OK) != 0, app.panelWidth, app.panelHeight);
    if (video) {
        const evo::EvoVideoConfig wifi(false, app.panelWidth, app.panelHeight, aa::kWifiCanvasWidth);
        ELOG("Main", "%ux%u screen; picture: %ux%u from a phone on the cable%s; %ux%u on Wi-Fi%s", app.panelWidth,
             app.panelHeight, app.videoConfig.width, app.videoConfig.height,
             app.videoConfig.hd() ? ", shrunk onto the panel (video-720 for the standard canvas)"
                                  : ", the standard canvas",
             wifi.width, wifi.height, wifi.width < app.panelWidth ? ", stretched to the panel" : "");
    }
    // Declared after app: destroyed (and joined) before the session their callbacks post to.
    evo::EvoTouch touch;
    touch.setPanel(app.panelWidth, app.panelHeight);
    evo::EvoKnob knob;
    evo::EvoControl control;
    std::string source;
    // The cable alone needs no hotspot: the phone's session comes over USB, and nothing listens on the Wi-Fi.
    if (!cableOnly && !evo::loadAccessPoint(app.ap, source)) {
        ELOG("Main", "car hotspot (wlan0) or its credentials unavailable");
        return 1;
    }
    if (!cableOnly) {
        app.server.setHotspotAddress(app.ap.ip);  // listening address and the subnet a phone must come from
    }
    // Sound over Wi-Fi only with its settings file, and only if the car's sound library loads: else the phone is told
    // about no media sink and its sound stays on the car's Bluetooth.
    evo::AudioSettings audioSettings;
    app.audio.setMediaPlayed(onMediaPlayed, &app.session);
    const bool wifiAudio =
        evo::loadAudioSettings(evo::contract::kAudioWifi, audioSettings) && app.audio.start(audioSettings);
    if (wifiAudio) {
        app.session.setAudioCallbacks(evo::EvoAudio::onData, evo::EvoAudio::onStream, &app.audio);
        // The phone's music is acked as the car plays it: about 0.4 s of it then waits here, against a pause on the
        // Wi-Fi, and the phone cannot send faster or slower than the car plays for long.
        app.session.setAckMediaWhenPlayed(true);
        // Track title, artist, album and cover art for the cluster and iDrive's Media tile (hmiapp/cluster_title.hpp).
        app.session.setTrackCallback(evo::ServiceApp::track, &app);
    }
    if (cableOnly) {
        ELOG("Main", "cable only: no hotspot, no listener on the Wi-Fi; media over %s",
             wifiAudio ? "this service" : "the BMW Bluetooth source");
    } else {
        ELOG("Main", "access point read from %s; TCP %s:%u; media over %s", source.c_str(), app.ap.ip.c_str(),
             static_cast<unsigned>(kAaPort), wifiAudio ? "Wi-Fi, played by this service" : "the BMW Bluetooth source");
    }
    app.server.setConnectionCallback(evo::ServiceApp::connected, &app);
    app.server.setReplaceCallback(evo::ServiceApp::replaced);
    app.session.setDisconnectCallback(evo::ServiceApp::ended, &app);
    app.session.setVideoFrameCallback(evo::ServiceApp::frame, &app);
    app.session.setCodecConfigCallback(evo::ServiceApp::codec, &app);
    app.session.setVideoFocusCallback(evo::ServiceApp::videoFocus, &app);
    app.session.setMicRequestCallback(evo::ServiceApp::micRequest, &app);
    app.mic.start(evo::ServiceApp::micData, &app);  // optional: without it the Assistant just hears nothing
    app.session.setNavStatusCallback(evo::ServiceApp::navStatus, &app);
    app.kombi.start(evo::kombi::probeBmwGuidance);  // HUD/cluster arrows; the BMW navigation always wins
    evo::CarGpsReader carGps;
    evo::CarGpsFeed gpsFeed;
    gpsFeed.logSource();
    app.session.postCarLocation(carGps.poll(aa::locationClockMs()));
    if (!cableOnly && !app.server.start()) {
        return 1;
    }
    evo::SppSnapshotReader trialReader;
    if (guarded && (!trialReader.open() || !trialReady(trialReader, instance, baseline))) {
        return 1;
    }
    if (input != evo::INPUT_OFF) {
        app.knob = &knob;  // before the control thread, which reads it ("call" command)
    }
    // The state file is read by the iDrive app (hmiapp/).
    if (service &&
        !control.start(evo::contract::kControlName, evo::contract::kStateFile, evo::ServiceApp::command, &app)) {
        return 1;
    }
    if (quit) {
        return 1;
    }
    if (cableOnly) {
        ELOG("Main", "AA_SERVICE_READY: cable only; the car's Bluetooth and hotspot are left as they are");
    } else if (!app.bt.start(instance) || !app.bt.ensureDataInterface(configure, 2000)) {
        ELOG("Main", "SPP HLI not confirmed: check 0x6203 and the instance; no UUID registered");
        return 1;
    } else {
        ELOG("Main", "SPP interface %u confirmed: 0x6203=1", instance);
    }
    if (quit || (guarded && !trialReady(trialReader, instance, baseline))) {
        return 1;
    }
    int status = cableOnly ? 0 : app.bt.registerUuid(evo::kAaUuid, 3000);
    if (status != 0) {
        ELOG("Main", "UUID registration failed (%d)", status);
        app.server.stop();
        app.session.stop();
        return 1;
    }
    if (guarded) {
        evo::SppSlotSnapshot advertised;
        if (!trialReader.read(instance, advertised) || advertised.uuidPayload != evo::trialAaPair() ||
            advertised.transportUuidPayload != advertised.uuidPayload) {
            ELOG("Main", "Android Auto UUIDs not read back from Alps: stopping so that Bluetooth is restored");
            return 1;
        }
    }
    if (!cableOnly) {
        ELOG("Main", "AA_SERVICE_READY: registration confirmed; waiting for the phone's Bluetooth link");
        ELOG("Main",
             "No Android Auto request? Turn the phone's Bluetooth off and on, then reconnect to the BMW without "
             "removing the pairing.");
    }
    if (input != evo::INPUT_OFF) {
        ELOG("Main",
             "inputs %s: touchscreen UDP 30567 and controller vMOST E5 (nothing sent to iDrive or the controller)",
             evo::inputModeName(input));
        // Optional: a failure leaves the projection running without that input.
        if (!touch.start(input, evo::ServiceApp::touchEvent, &app)) {
            ELOG("Main", "touchscreen unavailable for this run");
        }
        ELOG("Main",
             "volume: pill over AA with each level received (picture dimmed %u ms only without the pill); driving mode "
             "display: picture aside %u ms; NAV/MEDIA/COM = AA apps, MENU/MAP/OPTION = iDrive",
             evo::kVolumePeekMs, evo::kDriveModeShowMs);
        if (video && !app.pill.start(evo::kPillSurfaceId, app.videoConfig.layerId, app.videoConfig.displayWidth,
                                     app.videoConfig.displayHeight)) {
            ELOG("Main", "volume pill not started: the volume dims the picture");
        }
        knob.setVolumeCallback(evo::ServiceApp::volumeEvent, &app);
        knob.setVolumeLevelCallback(evo::ServiceApp::volumeLevel, &app);
        knob.setHardKeyCallback(evo::ServiceApp::hardKey, &app);
        knob.setAppKeyCallback(evo::ServiceApp::appKey, &app);
        knob.setAsideKeyCallback(evo::ServiceApp::asideKey, &app);
        knob.setWheelSkipCallback(evo::ServiceApp::wheelSkip, &app);
        {
            FILE* f = fopen(evo::contract::kDayNightFile, "r");
            int v = 0;  // written by the iDrive app (CDS)
            if (f) {
                if (fscanf(f, "daynight %d", &v) == 1) {
                    app.applyDayNight(v, "last known state");
                }
                fclose(f);
            }
        }
        if (!knob.start(input, evo::ServiceApp::knobEvent, &app)) {
            ELOG("Main", "controller unavailable for this run");
        }
    }
    app.markReady();
    pthread_t wireless;
    if (!cableOnly && pthread_create(&wireless, nullptr, evo::ServiceApp::wireless, &app) != 0) {
        app.server.stop();
        app.session.stop();
        return 1;
    }
    // Android Auto over a cable, with its settings file only: without it nothing here touches the USB bus.
    pthread_t usb;
    const bool usbOn =
        access(evo::contract::kUsb, F_OK) == 0 && pthread_create(&usb, nullptr, evo::ServiceApp::usb, &app) == 0;
    ELOG("Main", "Android Auto over a cable: %s",
         usbOn ? "on (a phone on USB is asked while nothing is connected)" : "off");
    bool failed = false;
    // The phone's longest silence, every 10 s of a session, only while logs are kept: without the maintenance file the
    // service's log goes to /dev/null (hmiapp/log_profile.hpp).
    const bool logsKept = access(evo::contract::kMaintenance, F_OK) == 0;
    bool paceRunning = false;
    uint32_t paceMs = 0;
    const uint32_t trialStart = evo::monoMs();
    evo::TrialAdvertisementSchedule advertisement(service ? 60000 : 0);
    while (!quit) {
        if (trialSeconds && evo::monoMs() - trialStart >= trialSeconds * 1000) {
            break;
        }
        app.session.postCarLocation(gpsFeed.next(carGps));
        const evo::ServiceApp::Turn turn = app.turn(service);
        failed = turn.failed;
        // Inputs reach the phone only while its picture covers the screen; otherwise they stay with iDrive.
        const bool owned = input == evo::INPUT_FORWARD && turn.shown && turn.pictureUp;
        touch.setPictureStarted(turn.pictureStarted);
        touch.setOwned(owned);
        knob.setOwned(owned);
        if (turn.focusMsg && turn.active) {
            app.session.postVideoFocus(turn.focusMsg == 1);
        }
        if (turn.mediaKey) {  // after the focus: the phone opens its media app on the picture it now shows
            app.session.postKeyEvent(aa::AAK_MEDIA, true);
            app.session.postKeyEvent(aa::AAK_MEDIA, false);
        }
        if (logsKept) {
            // Wireless or cable: how long the phone went without sending anything. A silent phone is pinged after 2 s
            // and answers at once, so several seconds here are a link that stalled, whatever the cause.
            const uint32_t nowMs = evo::monoMs();
            if (!turn.active) {
                paceRunning = false;
            } else if (!paceRunning) {
                paceRunning = true;
                paceMs = nowMs;
                app.session.takeLongestSilenceMs();  // the start of the session is not a silence
            } else if (nowMs - paceMs >= 10000) {
                ELOG("Session", "in %u s: the phone's longest silence %u ms", (nowMs - paceMs + 500) / 1000,
                     app.session.takeLongestSilenceMs());
                paceMs = nowMs;
            }
        }
        if (service) {
            // On the cable alone, nothing happens until a phone is plugged in: "waiting", not "connecting".
            const bool waiting = cableOnly && !app.usbPhone && !app.usbBusy;
            const char* state = turn.active ? "connected" : waiting ? "waiting" : "connecting";
            // overlay 1: on screen; 2: connected and aside, waiting for the iDrive app's "show"
            // (hmiapp/service_state.hpp).
            control.writeState(state, turn.onScreen ? 1 : (turn.asks ? 2 : 0));
            app.watchApp();
        }
        if (failed) {
            break;
        }
        if (guarded && turn.idleForAdvert && advertisement.due(evo::monoMs() - trialStart)) {
            failed = !app.refreshAdvertisementIfIdle(service, trialReader, instance);
            if (failed) {
                break;
            }
        }
        usleep(100000);
    }
    if (usbOn) {
        app.endCableSession(kCableGoodbyeMs);
    }
    app.requestStop();
    if (!cableOnly) {
        app.bt.interruptLink();
        pthread_join(wireless, nullptr);
    }
    if (usbOn) {
        pthread_join(usb, nullptr);  // before the session it hands phones to is stopped
    }
    touch.setOwned(false);
    knob.setOwned(false);
    touch.stop();
    knob.stop();        // UDP 30567 back to iDrive, vMOST copies deregistered, before the session goes
    app.pill.stop();    // nothing calls show() any more
    control.stop();     // state file removed: the iDrive app shows "Android Auto" again
    app.server.stop();  // join the accept thread before stopping its last session
    app.session.stop();
    app.video.stop();
    app.bt.stop();
    if (input != evo::INPUT_OFF) {
        touch.summary();
        knob.summary();
    }
    bool firstFrame = app.video.firstFrameSeen();
    ELOG("Main",
         "summary: spp_links=%u wpp_reply=%u wifi_accepted=%u tcp_connections=%u h264_frames=%u "
         "compositor_frame_callback=%u",
         app.sppLinks, app.wppReply ? 1 : 0, app.wppAccepted ? 1 : 0, app.tcpLinks, app.videoFrames.load(),
         firstFrame ? 1 : 0);
    if (!firstFrame && trialSeconds) {
        ELOG("Main", "summary: NO FRAME CALLBACK FROM THE COMPOSITOR; see the steps above");
    }
    return failed ? 1 : (trialSeconds && video && !firstFrame ? 2 : 0);
}
