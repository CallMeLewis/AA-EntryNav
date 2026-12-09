// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The iDrive controller on a car that speaks the older CCS protocol: the reads that open vmostd's filter for it go out
// only when the CCS35up reads brought no CCS35up status, and once. Also the picture path's statistics.

// Uses tests/fake_vmostclient.c in place of the HU's libvmostclient.so.1 (no car).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <string>

#include "evo_knob.hpp"
#include "evo_video.hpp"
#include "vmost_client.hpp"

#define CHECK(c)                                                 \
    do {                                                         \
        if (!(c)) {                                              \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); \
            return 1;                                            \
        }                                                        \
    } while (0)

static std::string readAll(const char* p) {
    std::string s;
    FILE* f = fopen(p, "r");
    if (!f) {
        return s;
    }
    char b[512];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0) {
        s.append(b, n);
    }
    fclose(f);
    return s;
}

static size_t count(const std::string& text, const char* what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
        ++n;
    }
    return n;
}

static int g_turns;
static void onEvent(const aa::CcsEvent& e, void*) {
    if (e.kind == 2) {
        g_turns += e.delta;
    }
}

// One run of the controller reader against the fake library; returns what it sent.
static std::string run(const char* controller, const char* log, unsigned ms) {
    unlink(log);
    if (controller) {
        setenv("FAKE_CCS", controller, 1);
    } else {
        unsetenv("FAKE_CCS");
    }
    g_turns = 0;
    evo::EvoKnob knob;
    if (!knob.start(evo::INPUT_FORWARD, onEvent, nullptr)) {
        return "start failed";
    }
    knob.setOwned(true);  // the Android Auto picture shows: keys are forwarded
    usleep(ms * 1000);
    knob.stop();
    return "\n" + readAll(log);  // every line then starts after a line break, the first one too
}

// The controller reader when vmostd leaves, on the stand-in library, which aborts on a second disconnection as glibc
// does on the car. vmostd leaves after `after` messages, `how`; the reader is stopped once `until` is logged, and the
// log must show `shows`, one disconnection, and no deregistration after vmostd left. Empty when it passes.
static std::string linkLost(const char* log, const char* after, const char* how, const char* until, const char* shows) {
    unlink(log);
    unsetenv("FAKE_CCS");  // no controller answers: the older protocol's reads go out kSilenceMs after the start
    setenv("FAKE_VMOST_GONE_AFTER", after, 1);
    setenv("FAKE_VMOST_GONE_HOW", how, 1);
    std::string result;
    {
        evo::EvoKnob knob;
        if (!knob.start(evo::INPUT_FORWARD, onEvent, nullptr)) {
            result = "start failed";
        } else {
            for (int i = 0; i < 500 && readAll(log).find(until) == std::string::npos; ++i) {
                usleep(10000);
            }
            knob.stop();  // joins the reader's thread: whatever it did after `until` is done
        }
    }
    unsetenv("FAKE_VMOST_GONE_AFTER");
    unsetenv("FAKE_VMOST_GONE_HOW");
    const std::string l = readAll(log);
    const size_t left = l.find("vmostd leaves");
    if (result.empty() && (left == std::string::npos || l.find(shows) == std::string::npos ||
                           count(l, "disconnect\n") != 1 || count(l.substr(left), "deregister") != 0)) {
        result = "wrong calls";
    }
    return result.empty() ? result : result + " (vmostd gone after " + after + ", " + how + "):\n" + l;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: test-knob-fallback <fake-libvmostclient.so>\n");
        return 2;
    }
    // When the older protocol's reads are due.
    using aa::CcsProtocol;
    const uint32_t silence = CcsProtocol::kSilenceMs;
    {
        CcsProtocol p;
        CHECK(!p.olderDue(60000));  // the CCS35up reads have not gone out
        p.ccs35upAsked(1000);
        CHECK(!p.olderDue(1000 + silence - 1));  // still waiting for an answer
        CHECK(p.olderDue(1000 + silence));
        CHECK(!p.olderDue(60000));  // once only
    }
    {
        CcsProtocol p;  // the controller answered on CCS35up: never
        p.ccs35upAsked(1000);
        CHECK(p.accept(0x03, 0xC47) && !p.olderDue(60000));
    }
    {
        CcsProtocol p;  // any other E5 message is no answer: the i3 sent E5.01 C30 all along
        p.ccs35upAsked(1000);
        CHECK(p.accept(0x01, 0xC30) && p.accept(0x05, 0xC47) && p.kind() == CcsProtocol::kUnknown);
        CHECK(p.olderDue(1000 + silence));
    }
    {
        CcsProtocol p;  // the clock wrapped in between
        p.ccs35upAsked(0xFFFFFF00u);
        CHECK(!p.olderDue(0xFFFFFF00u + silence - 1) && p.olderDue(silence));
    }

    char dir[] = "/tmp/entry-knob-test-XXXXXX";
    CHECK(mkdtemp(dir));
    const std::string sock = std::string(dir) + "/vmost_sockstream", log = std::string(dir) + "/sent.log";
    setenv("FAKE_VMOST_LOG", log.c_str(), 1);  // read by the fake library
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(s >= 0);
    sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, sock.c_str(), sizeof(a.sun_path) - 1);
    CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    evo::setVmostForTest(sock.c_str(), argv[1]);

    const char* const kNew[] = {"send addr=ffff e5.03.c46 op=1 len=0", "send addr=ffff e5.03.c47 op=1 len=0",
                                "send addr=ffff e5.03.c4f op=1 len=0"};
    const char* const kOld[] = {"send addr=ffff e5.01.c10 op=1 len=0", "send addr=ffff e5.01.c20 op=1 len=0"};
    const unsigned wait = silence + 700;

    // A CCS35up controller answers: nothing more than before is sent, however long the service runs.
    std::string sent = run("35up", log.c_str(), wait);
    for (size_t i = 0; i < 3; ++i) {
        CHECK(count(sent, kNew[i]) == 1);
    }
    // + volume (2), phone button, voice button, roller and its push, volume level
    CHECK(count(sent, "e5.01.") == 0 && count(sent, "op=1") == 3 + 7);
    CHECK(count(sent, "send addr=ffff 15.02.512 op=1 len=0") == 1);
    CHECK(count(sent, "send addr=ffff 15.02.c30 op=1 len=0") == 1);
    CHECK(count(sent, "send addr=ffff 15.02.c31 op=1 len=0") == 1);
    CHECK(count(sent, "\nregister e5.") == 3);  // instances 01, 03 and 05, as before

    // No answer and it has not been long enough: nothing yet.
    sent = run(nullptr, log.c_str(), silence / 3);
    CHECK(count(sent, "e5.03.") == 3 && count(sent, "e5.01.") == 0);

    // No answer at all: the older protocol's two reads, once each, and only reads.
    sent = run(nullptr, log.c_str(), wait);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(count(sent, kOld[i]) == 1);
    }
    CHECK(count(sent, "e5.03.") == 3 && count(sent, "e5.01.") == 2 && count(sent, "op=1") == 5 + 7);
    CHECK(count(sent, "send ") == count(sent, "op=1"));  // nothing but reads was ever sent
    // From then on the other known controller instances are copied too, and given back at the end.
    const char* const kMore[] = {"register e5.02\n", "register e5.10\n", "register e5.12\n", "register e5.14\n"};
    for (size_t i = 0; i < 4; ++i) {
        CHECK(count(sent, (std::string("\n") + kMore[i]).c_str()) == 1);
        CHECK(count(sent, (std::string("\nde") + kMore[i]).c_str()) == 1);
    }
    CHECK(count(sent, "\nregister e5.") == 7);

    // The older controller: its messages now arrive and its detent reaches Android Auto.
    sent = run("old", log.c_str(), wait);
    CHECK(count(sent, kOld[0]) == 1 && count(sent, kOld[1]) == 1 && g_turns == 1);
    // Everything registered was deregistered.
    CHECK(count(sent, "\nregister ") == count(sent, "\nderegister "));

    // The i3: its controller speaks the older protocol, and E5.01 C30 comes as soon as the steering wheel phone button
    // is read. That message is no CCS35up answer: the older reads still go out, and its detent reaches Android Auto.
    sent = run("i3", log.c_str(), wait);
    CHECK(count(sent, kOld[0]) == 1 && count(sent, kOld[1]) == 1 && g_turns == 1);

    // vmostd leaves: the reader lets the connection go once, and deregisters nothing once vmostd has left. Ten reads
    // go out at the start (E5.03 C46/C47/C4F, both volumes, the wheel's phone and voice buttons, its roller and push,
    // the volume level).
    const struct {
        const char *after, *how, *until, *shows;
    } lost[] = {
        // Hung up: the library still holds its side, the reader lets it go.
        {"10", "hangup", "disconnect\n", "vmostd leaves (hangup)\ndisconnect\n"},
        // A broken read: the library disconnects itself ("vMOST reading interrupted"), the reader must not again.
        {"10", "broken", "disconnects itself", "the library disconnects itself (a read failed)\ndisconnect\n"},
        // A write that fails before the descriptor says anything: the older controller's read, after kSilenceMs.
        {"10", "deaf", "disconnects itself",
         "send addr=ffff e5.01.c10 op=1 len=0 :\nthe library disconnects itself (a write failed)\ndisconnect\n"},
        // Gone among the reads at the start: the next one fails, and the volume level is not registered.
        {"5", "hangup", "disconnects itself", "the library disconnects itself (a write failed)\ndisconnect\n"},
    };
    for (size_t i = 0; i < sizeof(lost) / sizeof(lost[0]); ++i) {
        const std::string why = linkLost(log.c_str(), lost[i].after, lost[i].how, lost[i].until, lost[i].shows);
        if (!why.empty()) {
            fprintf(stderr, "FAIL controller reader, %s", why.c_str());
            return 1;
        }
    }

    // The picture path's statistics: counts, the longest gap (also across two stretches), and when a line is due.
    evo::VideoStats v;
    CHECK(!v.due(60000));  // no frame: no line
    v.reset(1000);
    v.frame(1000);
    v.frame(1040);
    v.frame(1400);
    CHECK(v.fromPhone == 3 && v.maxGapMs == 360 && !v.due(1000 + evo::kVideoStatsMs - 1));
    CHECK(v.due(1000 + evo::kVideoStatsMs));
    v.reset(11000);
    CHECK(v.fromPhone == 0 && v.maxGapMs == 0 && !v.due(30000));
    v.frame(13400);
    CHECK(v.fromPhone == 1 && v.maxGapMs == 12000);  // since the last frame of the stretch before

    unlink(log.c_str());
    close(s);
    unlink(sock.c_str());
    rmdir(dir);
    puts(
        "PASS controller: older CCS reads (E5.01 C10/C20) only without any CCS35up status after its reads, other E5 "
        "messages (the i3's C30) left aside, once, reads only; older controller's detent reaches Android Auto; the "
        "vMOST connection let go once when vmostd leaves; "
        "picture statistics");
    return 0;
}
