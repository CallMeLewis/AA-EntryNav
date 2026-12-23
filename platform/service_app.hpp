// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The aa-entrynav service's state and callbacks: phone session, video, inputs, iDrive app commands, picture peeks.

// platform/main.cpp builds one ServiceApp, wires its callbacks to the components and runs the main loop, which calls
// turn() every 100 ms. Threads: the main loop, the TCP accept thread (connected), the session thread (frames, focus,
// microphone, navigation, ended), the vMOST thread (keys, volume), the control thread (command) and the wireless loop.
#ifndef AA_ENTRYNAV_PLATFORM_SERVICE_APP_HPP
#define AA_ENTRYNAV_PLATFORM_SERVICE_APP_HPP

#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <string>

#include "aa_session.hpp"
#include "alps_spp.hpp"
#include "app_heartbeat.hpp"
#include "aside_wait.hpp"
#include "evo_audio.hpp"
#include "evo_control.hpp"
#include "evo_knob.hpp"
#include "evo_mic.hpp"
#include "evo_pill.hpp"
#include "evo_video.hpp"
#include "kombi_nav.hpp"
#include "media_key_jump.hpp"
#include "peek_timing.hpp"
#include "tcp_server.hpp"
#include "usb_loop.hpp"
#include "volume_filter.hpp"
#include "wireless_loop.hpp"
#include "wireless_setup.hpp"

namespace evo {

class SppSnapshotReader;

class ServiceApp : public WirelessHost, public UsbHost {
public:
    // What one turn of the main loop decided, for the inputs, the iDrive app and the loop itself.
    struct Turn {
        bool failed;          // the wireless loop has ended: the service stops
        bool active;          // an Android Auto session runs
        bool onScreen;        // what the iDrive app is told (peeks included)
        bool asks;            // connected, and aside until the iDrive app says "show" (it is told that too)
        bool shown;           // the picture is on screen, not stepped aside
        bool pictureUp;       // the compositor shows our surface
        bool pictureStarted;  // the first picture has arrived
        int focusMsg;         // 1 tell the phone FOCUSED, 2 NATIVE, 0 nothing (after the inputs took their turn)
        bool idleForAdvert;   // nothing connected or being prepared: the advertisement may be refreshed
        bool mediaKey;        // send MEDIA to the phone: MEDIA brought Android Auto forward (media_key_jump.hpp)
    };

    // port: the TCP port told to the phone. quit: the main loop's flag, set by the "quit" command.
    ServiceApp(uint16_t port, bool videoEnabled, volatile sig_atomic_t* quit);
    ~ServiceApp();

    // ---- main loop ----
    void markReady();    // callbacks may now start a projection
    void requestStop();  // the wireless loop and new connections stop
    // Before requestStop(), which takes the cable's link away: a phone whose session runs on the cable is asked to end
    // it, and given up to waitMs. Left alone it stays in accessory mode, streaming into a link nobody reads. A phone
    // on Wi-Fi is not asked: it reconnects by itself, and told to quit it might not.
    void endCableSession(uint32_t waitMs);
    // Session, focus and peeks into what shows: the video layer, its opacity, the pill. Holds videoMu while
    // LayerManagerControl runs. service: started by the iDrive app (evo-trial --service).
    Turn turn(bool service);
    // Registers the Android Auto UUID again on its SPP slot while nothing is connected (refreshTrialAdvertisement).
    // False when that failed and the service must stop.
    bool refreshAdvertisementIfIdle(bool service, SppSnapshotReader& reader, unsigned slot);
    // Car day/night (CDS vehicle.dayNightChangeOver via the iDrive app): 1 day, 2 night, 0 no change, 3 invalid.
    void applyDayNight(int v, const char* src);
    // Main loop, service mode: logs once when the iDrive app's heartbeat stops (with HmiMain3D's threads and the app's
    // step) and once when it comes back.
    void watchApp();
    static void logLines(const char* prefix, const std::string& lines);  // one log line each, after prefix

    // ---- callbacks, user = this ----
    static void frame(uint32_t, const uint8_t* data, size_t len, uint64_t pts, void* user);
    static void codec(const uint8_t* data, size_t len, void* user);
    static void touchEvent(const aa::TouchEventOut& ev, void* user);
    static void volumeEvent(unsigned steps, void* user);
    static void volumeLevel(const VolumeLevel& level, void* user);
    static void hardKey(const char* name, void* user);
    static void knobEvent(const aa::CcsEvent& ev, void* user);
    static void appKey(const char* name, void* user);
    static void asideKey(const char* name, void* user);
    static void wheelSkip(int direction, void* user);
    static void command(const ControlCommand& c, void* user);
    static void videoFocus(bool projected, uint32_t reason, void* user);
    static void micRequest(bool open, void* user);
    static void micData(const uint8_t* pcm, size_t len, void* user);
    static void navStatus(uint16_t msgId, const uint8_t* body, size_t len, void* user);
    // The phone's track: written to contract::kTrackFile for the iDrive app (its cluster player shows the title).
    static void track(const aa::TrackInfo& info, void* user);
    static void ended(void* user);
    static void connected(int fd, void* user);  // a phone on Wi-Fi: startSession(fd, user)
    // A phone on Wi-Fi connected again while its session runs there: that session ends and this one starts.
    static bool replaced(int fd, void* user);
    // Prepares the video and starts the session on this socket, which it owns. cable: the socket comes from the cable,
    // and is refused if a session started meanwhile (a phone on Wi-Fi keeps its session). True when the session runs;
    // false when the socket was closed instead (stopping, not ready, video failed).
    static bool startSession(int fd, void* user, bool cable = false);
    static void* wireless(void* user);  // thread: runWirelessLoop, then the failure the main loop sees
    // thread, only with the settings file kUsb: a phone on a cable is asked for Android Auto while no session runs,
    // and handed to startSession(). Ends when the service stops.
    static void* usb(void* user);

    // ---- WirelessHost ----
    bool stopRequested() override;
    bool projectionBusy() override;
    bool cableBusy() override { return usbBusy; }
    bool wifiSessionRunning() override;
    void sppLinkOpened() override;
    void prepareAccessPoint() override;
    void handshakeEnded(bool spoke, bool accepted) override;
    unsigned lostSessions() override;

    // ---- UsbHost ----
    void cableState(bool present, bool busy) override {
        usbPhone = present;
        usbBusy = busy;
    }
    bool startCableSession(int socket) override;

    // ---- components, wired by main() ----
    EvoKnob* knob;  // phone keys during a call; set by main() before the control thread starts
    AlpsSppLink bt;
    EvoVideo video;
    aa::AASession session;
    EvoMic mic;                // car mic for the Assistant (stopped before the session it posts to)
    EvoAudio audio;            // sound over Wi-Fi, when its settings file exists (stopped after the session)
    evo::kombi::Arrows kombi;  // AA turn-by-turn -> HUD/cluster arrows, SOME/IP 0xB006 to the KOMBI
    aa::TcpServer server;
    aa::ApInfo ap;
    EvoVideoConfig videoConfig;        // set by main(); falls back to 720p if the decoder refuses 1080p (under videoMu)
    uint32_t panelWidth, panelHeight;  // the car's screen, read by main() before any thread starts
    // The part of the phone's canvas on the panel for the current session: touches are scaled to it (toCanvas).
    // hiddenSide: columns of the canvas hidden on each side by the MINI's round surround (canvas.hpp).
    std::atomic<uint32_t> shownWidth, shownHeight, hiddenSide;
    uint16_t port;
    bool videoEnabled;

    // ---- state ----
    // mu: state flags only, held briefly (the vMOST, session and control threads take it). videoMu: the picture's
    // LayerManagerControl runs and video restarts, which can last seconds; only the main loop and connected() take it,
    // always after connectMu and never while holding mu.
    pthread_mutex_t mu, connectMu, videoMu;
    bool stopping, wirelessDone, focus, ready, tcpPreparing;
    bool reverse;      // service: reverse gear from the iDrive app hides the picture (camera)
    bool awaitShow;    // service: the iDrive app asked ("await") that a phone that connects waits aside for its "show"
    bool asking;       // service: such a session, not shown yet
    bool inCall;       // service: a call, from the iDrive app (the app keeps a phone aside through it)
    AsideWait aside;   // service: how long such a session has waited, under mu
    int pendingFocus;  // service: 1 tell the phone FOCUSED, 2 NATIVE (sent from the main loop)
    MediaKeyJump mediaJump;  // service: MEDIA with iDrive on screen, under mu
    bool pendingMediaKey;    // service: MEDIA to the phone, sent from the main loop after the focus
    PeekTiming peek;         // under mu
    EvoPill pill;
    VolumeFilter volume;  // which levels open the pill, under mu
    unsigned sppLinks, tcpLinks;
    std::atomic<unsigned> videoFrames;  // counted on the session thread without mu
    bool wppReply, wppAccepted;
    bool sessionOnCable;    // the session that runs, or ran last, came over the cable (startSession)
    bool replacing;         // replaced() is ending the session for the phone's new connection: not a loss
    unsigned lostWireless;  // sessions over the Wi-Fi lost so far (lostSessions)
    // iDrive's cluster shows CarPlay's previous and next menu (the app's cluster player, "clusterskip 1"): each push
    // of the roller skips again (EvoKnob::setWheelRepeat). Control thread only.
    std::atomic<bool> clusterSkips;
    AppHeartbeat appBeat;        // the iDrive app's "alive": set by the control thread, watched by the main loop
    std::atomic<bool> usbStop;   // set with stopping: read by the cable thread while it waits for the phone
    std::atomic<bool> usbBusy;   // set by the cable thread while it connects a phone or carries its session
    std::atomic<bool> usbPhone;  // set by the cable thread while a phone is on the cable, connected or not

private:
    volatile sig_atomic_t* quit_;
};

}  // namespace evo

#endif
