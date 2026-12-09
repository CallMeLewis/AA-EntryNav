// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The service's wireless loop (wireless_loop) and app commands (service_app), with a fake Alps link and handshake.
// The AA session runs on a socketpair. The peeks' timing on its own: tests/test_peek_timing.cpp.
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>

#include "alps_spp.hpp"
#include "evo_ap.hpp"
#include "evo_log.hpp"
#include "service_app.hpp"
#include "service_contract.hpp"
#include "wireless_setup.hpp"

static std::atomic<int> starts(0), waits(0), serves(0), dropped(0);
// Access point preparations (no U-APSD), and the handshakes that came right after one.
static std::atomic<int> prepared(0), preparedHandshakes(0);
static std::atomic<bool> preparedPending(false);
static std::atomic<bool> fixtureLink(true), borrowed(false);
static std::atomic<bool> phoneKeepsLink(false);  // the phone keeps its Bluetooth link after accepting the Wi-Fi
static evo::ServiceApp* instance = 0;
static volatile sig_atomic_t quitFlag = 0;
namespace evo {
AlpsSppLink::AlpsSppLink() : p_(0) {}
AlpsSppLink::~AlpsSppLink() {}
void AlpsSppLink::stop() {}
bool AlpsSppLink::running() {
    return true;
}
bool AlpsSppLink::linkUp() {
    return fixtureLink;
}
int AlpsSppLink::waitLink(int) {
    ++waits;
    bool expected = false;
    if (fixtureLink && borrowed.compare_exchange_strong(expected, true)) {
        return 42;
    }
    usleep(10000);
    return -1;
}
void AlpsSppLink::closeLink() {
    fixtureLink = false;
    borrowed = false;
}
bool AlpsSppLink::requestSppDisconnect() {  // the stack drops the link: the phone sees it go
    ++dropped;
    fixtureLink = false;
    return true;
}
UapsdOffer withdrawAccessPointUapsd() {
    assert(!preparedPending);  // each preparation is followed by its handshake
    ++prepared;
    preparedPending = true;
    return UapsdOffer::kWithdrawn;
}
}  // namespace evo
namespace aa {
WirelessSetup::WirelessSetup(int fd, const ApInfo& ap, uint16_t port, int peekMs)
    : fd_(fd), ap_(ap), port_(port), peekMs_(peekMs), foreign_(false), spoke_(true) {}
bool WirelessSetup::handshake(int) {
    assert(fd_ == 42 && peekMs_ == 300 && port_ == 50000);
    if (preparedPending.exchange(false)) {
        ++preparedHandshakes;
    }
    pthread_mutex_lock(&instance->mu);
    instance->tcpPreparing = true;
    pthread_mutex_unlock(&instance->mu);
    if (!phoneKeepsLink) {
        fixtureLink = false;
    }
    ++starts;
    return true;
}
bool WirelessSetup::serve(int) {
    if (!phoneKeepsLink) {
        return false;
    }
    ++serves;
    usleep(10000);
    return fixtureLink;
}
}  // namespace aa
static void preparing(bool value) {
    pthread_mutex_lock(&instance->mu);
    instance->tcpPreparing = value;
    pthread_mutex_unlock(&instance->mu);
}
static void awaitStarts(int count) {
    for (unsigned i = 0; i < 200 && starts < count; ++i) {
        usleep(10000);
    }
    assert(starts == count);
}
// The loop serves a link it handed the Wi-Fi to: a few more rounds of serve() have run.
static void awaitServes() {
    const int before = serves;
    for (unsigned i = 0; i < 200 && serves < before + 3; ++i) {
        usleep(10000);
    }
    assert(serves >= before + 3);
}
static bool linkDroppedWithin(unsigned ms) {
    for (unsigned i = 0; i < ms / 10 && fixtureLink; ++i) {
        usleep(10000);
    }
    return !fixtureLink;
}
// A session over the Wi-Fi on a socketpair. The fake handshake leaves a connection being prepared: cleared, so that
// the session alone keeps the projection busy, as once startSession() returns.
static int runSession(evo::ServiceApp& app) {
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(app.session.start(pair[0]) && app.session.isActive());
    pthread_mutex_lock(&app.mu);
    app.tcpPreparing = false;
    pthread_mutex_unlock(&app.mu);
    return pair[1];
}
// The phone's side of the connection closes: the session ends by itself, without ByeByeRequest.
static void loseSession(evo::ServiceApp& app, int phone) {
    usleep(50000);
    assert(fixtureLink);  // a running session leaves the link alone
    close(phone);
    for (unsigned i = 0; i < 200 && app.session.isActive(); ++i) {
        usleep(10000);
    }
    assert(!app.session.isActive());
}
// The phone opens its Bluetooth link again. The loop closes the link it had after each handshake, on its own thread,
// and that close would take this new link with it: wait for it first.
static void offerLink() {
    for (unsigned i = 0; i < 200 && borrowed; ++i) {
        usleep(10000);
    }
    assert(!borrowed);
    fixtureLink = true;
}
// One main-loop turn of the peeks, Android Auto on screen or not (no video in this test).
static void onScreen(evo::ServiceApp& app, bool on, uint32_t later = 0) {
    app.peek.turn(evo::monoMs() + later, on);
}
int main() {
    signal(SIGPIPE, SIG_IGN);  // as the service does (crash_handler.cpp): a session can write to a phone just gone
    evo::ServiceApp app(50000, false, &quitFlag);
    instance = &app;
    {  // iDrive popup: picture aside with a time limit, back as soon as it closes, nothing when not on screen
        evo::ControlCommand on, off;
        on.verb = off.verb = "popup";
        on.hasArg = off.hasArg = true;
        on.arg = 1;
        off.arg = 0;
        onScreen(app, false);
        evo::ServiceApp::command(on, &app);
        assert(!app.peek.hideUntil() && !app.peek.popupOpen());
        onScreen(app, true);
        evo::ServiceApp::command(on, &app);
        assert(app.peek.hideUntil() && app.peek.popupOpen());
        assert(static_cast<int32_t>(app.peek.hideUntil() - evo::monoMs()) <= 120000);  // until popup 0, 2 min at most
        evo::ServiceApp::command(off, &app);
        assert(!app.peek.hideFrom() && !app.peek.hideUntil() && !app.peek.popupOpen());
        evo::ServiceApp::command(off, &app);
        assert(!app.peek.hideUntil());
        onScreen(app, false);
    }
    {  // Volume: dimmed until the car reports a level; the pill only once it is ready, never over iDrive
        evo::ServiceApp::volumeEvent(1, &app);
        assert(!app.peek.dimUntil() && !app.peek.hideUntil());  // Android Auto not on screen: nothing
        onScreen(app, true);
        evo::ServiceApp::volumeEvent(1, &app);
        assert(app.peek.dimUntil() && static_cast<int32_t>(app.peek.dimUntil() - evo::monoMs()) <= 2500);
        onScreen(app, true, 3000);  // the dim ran out
        assert(!app.peek.dimUntil());
        evo::VolumeLevel level = {12, 0, 40};
        evo::ServiceApp::volumeLevel(level, &app);
        assert(app.peek.levelSeen());
        evo::ServiceApp::volumeEvent(1, &app);
        assert(app.peek.dimUntil());  // the pill never started here: still dimmed
        onScreen(app, true, 3000);
        app.peek.refuseOpacity(evo::monoMs(), evo::monoMs());  // compositor refused the opacity: stepped aside instead
        onScreen(app, true, 3000);                             // that step aside ran out
        assert(app.peek.dimRefused() && !app.peek.hideUntil());
        evo::ServiceApp::volumeEvent(1, &app);
        assert(!app.peek.dimUntil() && app.peek.hideUntil());
        onScreen(app, false);
    }
    {  // Hard keys iDrive acts on: the picture steps aside, the phone is told NATIVE
        onScreen(app, true);
        evo::ServiceApp::appKey("BACK", &app);  // BACK just before: the iDrive app would keep Android Auto up
        assert(access(evo::contract::kAppKeyFile, F_OK) == 0);
        evo::ServiceApp::hardKey("NAV", &app);  // an Android Auto app: not this callback's business
        assert(app.focus && !app.pendingFocus && access(evo::contract::kAppKeyFile, F_OK) == 0);
        evo::ServiceApp::hardKey("MENU", &app);
        assert(!app.focus && app.pendingFocus == 2);
        assert(access(evo::contract::kAppKeyFile, F_OK) != 0);  // MENU leaves: the file BACK wrote is gone
        app.focus = true;
        app.pendingFocus = 0;
        onScreen(app, false);
    }
    {  // MEDIA with iDrive on screen: the iDrive app is asked only while our route plays; its "show" sends MEDIA
        unlink(evo::contract::kMediaJumpFile);
        evo::ServiceApp::asideKey("NAV", &app);
        evo::ServiceApp::asideKey("MEDIA", &app);  // no session, no route: iDrive's
        assert(access(evo::contract::kMediaJumpFile, F_OK) != 0);
        evo::ControlCommand show, hide;
        show.verb = "show";
        hide.verb = "hide";
        show.hasArg = hide.hasArg = false;
        show.arg = hide.arg = 0;
        evo::ServiceApp::command(show, &app);
        assert(!app.pendingMediaKey);  // the Open row's "show": no key
        app.mediaJump.pressed(true, true, false, evo::monoMs());
        evo::ServiceApp::command(hide, &app);
        evo::ServiceApp::command(show, &app);
        assert(!app.pendingMediaKey);  // "hide" in between: not the press's
        app.mediaJump.pressed(true, true, false, evo::monoMs());
        evo::ServiceApp::command(show, &app);
        assert(app.pendingMediaKey);
        app.pendingMediaKey = false;
        app.pendingFocus = 0;
        app.focus = true;
        onScreen(app, false);
    }
    {  // "await": the next session starts aside, until "show"; "hide" and the phone's own focus request end the wait
        evo::ControlCommand await, show, hide;
        await.verb = "await";
        show.verb = "show";
        hide.verb = "hide";
        await.hasArg = show.hasArg = hide.hasArg = false;
        await.arg = show.arg = hide.arg = 0;
        assert(!app.awaitShow && !app.asking);
        evo::ServiceApp::command(await, &app);
        assert(app.awaitShow && !app.asking && app.focus);  // nothing changes for a session already there
        app.focus = false;                                  // as startSession leaves it for a phone that connects now
        app.asking = true;
        evo::ServiceApp::command(show, &app);
        assert(app.focus && !app.asking && app.pendingFocus == 1 && app.awaitShow);
        app.focus = false;
        app.asking = true;
        evo::ServiceApp::command(hide, &app);
        assert(!app.focus && !app.asking && app.pendingFocus == 2);
        app.asking = true;
        evo::ServiceApp::videoFocus(false, 0, &app);  // the phone's exit icon: the session no longer waits
        assert(!app.focus && !app.asking);
        // The phone asks for the screen as soon as its video starts, while waiting aside: it goes on waiting. Only the
        // app's "show" ends the wait, so a hard key afterwards leaves Android Auto aside, not waiting.
        app.focus = false;
        app.asking = true;
        evo::ServiceApp::videoFocus(true, 0, &app);
        assert(!app.focus && app.asking);
        evo::ServiceApp::command(show, &app);
        assert(app.focus && !app.asking);
        app.pendingFocus = 0;
        onScreen(app, true);
        evo::ServiceApp::hardKey("MENU", &app);
        assert(!app.focus && !app.asking && app.pendingFocus == 2);
        evo::ServiceApp::videoFocus(true, 0, &app);  // no wait any more: the phone's request shows it, as before
        assert(app.focus && !app.asking);
        evo::ServiceApp::videoFocus(false, 0, &app);
        assert(!app.focus);
        onScreen(app, false);
        app.focus = true;
        app.pendingFocus = 0;
        app.awaitShow = false;  // the rest of this test: a service that shows by itself
    }
    {  // quit from the iDrive app reaches the main loop's flag
        evo::ControlCommand quit;
        quit.verb = "quit";
        quit.hasArg = false;
        quit.arg = 0;
        evo::ServiceApp::command(quit, &app);
        assert(quitFlag == 1);
    }
    preparing(true);
    pthread_t thread;
    assert(pthread_create(&thread, 0, evo::ServiceApp::wireless, &app) == 0);
    usleep(250000);
    assert(starts == 0 && waits == 0);
    preparing(false);
    awaitStarts(1);
    int peers[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, peers) == 0);
    assert(app.session.start(peers[0]) && app.session.isActive());
    preparing(false);
    offerLink();  // the phone reopens SPP while its session runs on the Wi-Fi: offered the same Wi-Fi again
    awaitStarts(2);
    assert(app.session.isActive());
    pthread_mutex_lock(&app.mu);
    assert(app.sppLinks == 1);  // not a new start
    pthread_mutex_unlock(&app.mu);
    assert(prepared == 1);  // nor a new preparation of the access point: the phone is on the Wi-Fi already
    // A phone connection being prepared (the fake handshake leaves one): a returning link is held, not answered.
    offerLink();
    usleep(350000);
    assert(starts == 2 && app.session.isActive());
    app.session.stop();
    close(peers[1]);
    preparing(false);
    awaitStarts(3);  // a new start once nothing runs
    // The cable connecting a phone or carrying its session: the phone is not sent onto the Wi-Fi meanwhile. The fake
    // handshake left a TCP connection being prepared: cleared first, so that only the cable holds the loop back.
    preparing(false);
    app.usbBusy = true;
    offerLink();
    usleep(350000);
    assert(starts == 3);
    app.usbBusy = false;
    awaitStarts(4);
    {  // A phone that keeps its Bluetooth link after accepting the Wi-Fi (upstream #88: MINI F56, Galaxy Z Fold)
        app.session.setDisconnectCallback(evo::ServiceApp::ended, &app);
        phoneKeepsLink = true;
        preparing(false);
        offerLink();
        awaitStarts(5);
        awaitServes();
        // Its session is lost: the stack drops the link, the phone opens it again and gets a new handshake.
        int phone = runSession(app);
        loseSession(app, phone);
        assert(app.lostSessions() == 1 && linkDroppedWithin(2000) && dropped == 1);
        offerLink();
        awaitStarts(6);
        awaitServes();
        // A session on the cable is not the wireless loop's business.
        pthread_mutex_lock(&app.mu);
        app.sessionOnCable = true;
        pthread_mutex_unlock(&app.mu);
        phone = runSession(app);
        loseSession(app, phone);
        assert(app.lostSessions() == 1 && !linkDroppedWithin(300) && dropped == 1 && starts == 6);
        pthread_mutex_lock(&app.mu);
        app.sessionOnCable = false;
        pthread_mutex_unlock(&app.mu);
        // A session replaced() ends for the phone's new connection is no loss: the phone is back already.
        phone = runSession(app);
        int next[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, next) == 0);
        assert(evo::ServiceApp::replaced(next[0], &app));  // not ready: the new connection is closed after the end
        close(next[1]);
        close(phone);
        pthread_mutex_lock(&app.mu);
        assert(!app.replacing);
        pthread_mutex_unlock(&app.mu);
        assert(app.lostSessions() == 1 && !linkDroppedWithin(300) && dropped == 1);
        // A loss seen once a new phone connection is being prepared: left alone, even after that start.
        phone = runSession(app);
        preparing(true);
        loseSession(app, phone);
        assert(app.lostSessions() == 2 && !linkDroppedWithin(300));
        preparing(false);
        assert(!linkDroppedWithin(300) && dropped == 1);
        // The link comes back while a session runs over the Wi-Fi, which is then lost: dropped as well.
        fixtureLink = false;  // the phone closes this link, and the loop its end
        for (unsigned i = 0; i < 200 && borrowed; ++i) {
            usleep(10000);
        }
        assert(!borrowed);
        phone = runSession(app);
        offerLink();
        awaitStarts(7);
        preparing(false);
        awaitServes();
        loseSession(app, phone);
        assert(app.lostSessions() == 3 && linkDroppedWithin(2000) && dropped == 2);
        pthread_mutex_lock(&app.mu);
        assert(app.sppLinks == 5);  // that last handshake was not a new start
        pthread_mutex_unlock(&app.mu);
        phoneKeepsLink = false;
    }
    app.requestStop();
    pthread_join(thread, 0);
    pthread_mutex_lock(&app.mu);
    assert(app.wirelessDone && app.sppLinks == 5 && app.wppReply && app.wppAccepted);
    pthread_mutex_unlock(&app.mu);
    // The access point was prepared right before each new start's handshake, and before no other.
    assert(prepared == 5 && preparedHandshakes == 5 && starts == 7);
    puts(
        "PASS actual wireless loop: no handshake during TCP preparation or the cable's turn, rearmed after each; a "
        "link "
        "back during a Wi-Fi session offered the same Wi-Fi again; a lost Wi-Fi session drops a Bluetooth link the "
        "phone kept, a cable session or a replaced one does not; the access point prepared (no U-APSD) right before "
        "each new start's handshake only; app commands, waiting aside for \"show\", "
        "and volume through the peeks; a key leaving Android Auto removes the app key file; PC socketpair only");
}
