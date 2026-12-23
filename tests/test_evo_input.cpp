// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Inputs: IPv4/UDP tap parsing, touch state machine, vMOST messages to the controller decoder, keys and volume.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "evo_knob.hpp"
#include "evo_log.hpp"
#include "evo_touch.hpp"
#define CHECK(x)                                                 \
    do {                                                         \
        if (!(x)) {                                              \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); \
            exit(1);                                             \
        }                                                        \
    } while (0)

static size_t ipUdp(uint8_t* p, const uint8_t* payload, size_t n, uint16_t sport, uint16_t dport) {
    memset(p, 0, 28);
    const size_t total = 28 + n;
    p[0] = 0x45;
    p[2] = (uint8_t)(total >> 8);
    p[3] = (uint8_t)total;
    p[6] = 0x40;
    p[8] = 64;
    p[9] = 17;
    p[12] = 160;
    p[13] = 48;
    p[14] = 199;
    p[15] = 115;  // source = touch controller
    p[16] = 160;
    p[17] = 48;
    p[18] = 199;
    p[19] = 119;
    p[20] = (uint8_t)(sport >> 8);
    p[21] = (uint8_t)sport;
    p[22] = (uint8_t)(dport >> 8);
    p[23] = (uint8_t)dport;
    p[24] = (uint8_t)((n + 8) >> 8);
    p[25] = (uint8_t)(n + 8);
    memcpy(p + 28, payload, n);
    return total;
}

static int frame(evo::TouchTracker& t, int x, int y, int state, unsigned char seq, aa::TouchEventOut* ev) {
    unsigned char f[112];
    aa::TouchContact c;
    c.id = 0;
    c.state = state;
    c.x = x;
    c.y = y;
    c.size = 10;
    aa::buildTouchFrame(f, &c, 1, 0, seq);
    return t.feed(f, sizeof(f), ev, 16);
}

int main() {
    evo::InputMode mode;
    CHECK(evo::parseInputMode(nullptr, mode) && mode == evo::INPUT_OFF);
    CHECK(evo::parseInputMode("off", mode) && mode == evo::INPUT_OFF);
    CHECK(evo::parseInputMode("forward", mode) && mode == evo::INPUT_FORWARD);
    CHECK(evo::parseInputMode("observe", mode) && mode == evo::INPUT_OBSERVE);
    CHECK(!evo::parseInputMode("Forward", mode));

    // IPv4/UDP view as delivered by AF_PACKET SOCK_DGRAM (network header first).
    uint8_t pdu[112];
    aa::TouchContact c0;
    c0.id = 0;
    c0.state = 1;
    c0.x = 640;
    c0.y = 240;
    c0.size = 9;
    aa::buildTouchFrame(pdu, &c0, 1, 0, 0);
    uint8_t pkt[256];
    evo::UdpView u;
    size_t n = ipUdp(pkt, pdu, sizeof(pdu), 30501, 30567);
    CHECK(evo::parseIpv4Udp(pkt, n, u) && u.dport == 30567 && u.sport == 30501 && u.len == 112);
    CHECK(u.src == ((160u << 24) | (48u << 16) | (199u << 8) | 115u) && evo::isTouchPdu(u.data, u.len));
    CHECK(!evo::parseIpv4Udp(pkt, n - 1, u));  // truncated
    pkt[6] = 0x20;                             // more fragments
    CHECK(!evo::parseIpv4Udp(pkt, n, u));
    pkt[6] = 0x40;
    pkt[7] = 0x01;  // fragment offset
    CHECK(!evo::parseIpv4Udp(pkt, n, u));
    pkt[7] = 0x00;
    pkt[9] = 6;  // TCP
    CHECK(!evo::parseIpv4Udp(pkt, n, u));
    pkt[9] = 17;
    pkt[0] = 0x65;  // not IPv4
    CHECK(!evo::parseIpv4Udp(pkt, n, u));
    pkt[0] = 0x45;
    CHECK(evo::parseIpv4Udp(pkt, n, u));

    // Touch state machine: one tap = PRESS, DRAG, RELEASE; a duplicate is never a second tap.
    evo::TouchTracker t;
    aa::TouchEventOut ev[16];
    CHECK(frame(t, 100, 200, 1, 0, ev) == 1 && ev[0].action == 0 && ev[0].n == 1 && ev[0].p[0].x == 100 &&
          ev[0].p[0].y == 200);
    CHECK(frame(t, 100, 200, 1, 0, ev) == 0);  // same message again
    CHECK(frame(t, 110, 210, 2, 12, ev) == 1 && ev[0].action == 2 && ev[0].p[0].x == 110 && ev[0].p[0].y == 210);
    CHECK(frame(t, 112, 212, 1, 24, ev) == 1 && ev[0].action == 2);  // repeated down, nothing lost: a move
    CHECK(frame(t, 112, 212, 3, 36, ev) == 1 && ev[0].action == 1 && t.activeCount() == 0);
    CHECK(frame(t, 1279, 479, 1, 48, ev) == 1 && ev[0].action == 0 && ev[0].p[0].x == 1279 && ev[0].p[0].y == 479);
    CHECK(t.releaseAll(ev, 16) == 1 && ev[0].action == 1 && t.activeCount() == 0);  // lost "up"
    CHECK(t.feed(pkt, 20, ev, 16) == -1);                                           // not a touch PDU
    // Before the picture: a finger that touches down is ignored until it lifts, even once the picture is up.
    evo::TouchTracker early;
    early.setPictureStarted(false);
    CHECK(frame(early, 100, 300, 1, 0, ev) == 0);  // no press without a picture
    CHECK(frame(early, 110, 300, 2, 12, ev) == 0);
    early.setPictureStarted(true);
    CHECK(frame(early, 120, 300, 2, 24, ev) == 0);  // the picture starting cannot turn this finger into a tap
    CHECK(frame(early, 120, 300, 3, 36, ev) == 0);
    CHECK(frame(early, 100, 400, 1, 48, ev) == 1 && ev[0].action == 0);  // the next touch goes through
    early.setPictureStarted(false);  // picture gone mid-gesture: released where it was
    CHECK(frame(early, 100, 410, 2, 60, ev) == 1 && ev[0].action == 1 && ev[0].p[0].y == 400 &&
          early.activeCount() == 0);
    // The same message split over three datagrams.
    evo::TouchTracker s;
    unsigned char whole[112], parts[3 * 112];
    int sizes[3];
    const int per[3] = {2, 5, 5};
    aa::TouchContact c1;
    c1.id = 1;
    c1.state = 1;
    c1.x = 300;
    c1.y = 100;
    c1.size = 5;
    aa::buildTouchFrame(whole, &c1, 1, 0, 0);
    CHECK(aa::splitTouchFrame(whole, per, 3, parts, sizes) == 3);
    CHECK(s.feed(parts, sizes[0], ev, 16) == 0 && s.feed(parts + 112, sizes[1], ev, 16) == 0);
    CHECK(s.feed(parts + 224, sizes[2], ev, 16) == 1 && ev[0].action == 0 && ev[0].p[0].id == 1 && ev[0].p[0].x == 300);
    aa::TouchContact last[5];
    CHECK(s.lastContacts(last, 5) == 1 && last[0].y == 100 && s.messages() == 1);

    // vMOST message as handed to the client callback, then the CCS35up decoder (instance 03).
    uint8_t d1[8] = {1, 0x00, 100, 0, 0, 0, 0, 0xff}, d2[8] = {2, 0x00, 102, 1, 0, 0, 0, 0xff};
    unsigned char msg[64];
    memset(msg, 0, sizeof(msg));
    uint16_t addr = 0x0123, fkt = 0x0C46, len = 8;
    uint32_t op = 0xC;
    const uint8_t* dp = d1;
    memcpy(msg, &addr, 2);
    msg[2] = 0xE5;
    msg[3] = 0x03;
    memcpy(msg + 4, &fkt, 2);
    memcpy(msg + 8, &op, 4);
    memcpy(msg + 12, &len, 2);
    memcpy(msg + 16, &dp, sizeof(dp));
    evo::VmostMsgView v;
    CHECK(evo::parseVmostMsg(msg, v) && v.addr == 0x0123 && v.fblock == 0xE5 && v.inst == 3 && v.fkt == 0xC46 &&
          v.op == 0xC && v.len == 8 && v.data == d1);
    aa::CcsDecoder dec;
    aa::CcsEvent ce[8];
    CHECK(dec.feed(v.fblock, v.inst, v.fkt, (uint8_t)v.op, v.data, v.len, ce, 8) == 0);  // first position: baseline
    dp = d2;
    memcpy(msg + 16, &dp, sizeof(dp));
    CHECK(evo::parseVmostMsg(msg, v));
    int k = dec.feed(v.fblock, v.inst, v.fkt, (uint8_t)v.op, v.data, v.len, ce, 8);
    CHECK(k == 2 && ce[0].kind == 2 && ce[0].keycode == aa::AAK_ROTARY_CONTROLLER && ce[0].delta == 2);
    CHECK(ce[1].kind == 1 && ce[1].keycode == aa::AAK_DPAD_CENTER && ce[1].down == 1);
    CHECK(!evo::parseVmostMsg(0, v));
    op = 0x10;
    memcpy(msg + 8, &op, 4);
    CHECK(!evo::parseVmostMsg(msg, v));
    op = 0xC;
    memcpy(msg + 8, &op, 4);
    len = 5000;
    memcpy(msg + 12, &len, 2);
    CHECK(!evo::parseVmostMsg(msg, v));
    len = 8;
    memcpy(msg + 12, &len, 2);
    dp = 0;
    memcpy(msg + 16, &dp, sizeof(dp));
    CHECK(!evo::parseVmostMsg(msg, v));
    evo::VmostMsgOut g;
    evo::buildVmostGet(g, 0xE5, 0x03, 0xC4F, d1);
    CHECK(g.addr == 0xFFFF && g.fblock == 0xE5 && g.inst == 3 && g.fkt == 0xC4F && g.op == 1 && g.len == 0 &&
          g.data == d1 && g.channel == 0 && g.reserved == 0);
    CHECK(evo::parseVmostMsg(&g, v) && v.op == 1 && v.fkt == 0xC4F);
    // Controller keys as with CarPlay. PushButtonsState 0xC47, one byte per slot: MENU BACK OPTIONS COM MEDIA NAV MAP.
    {
        aa::CcsDecoder hk;
        evo::configureHardKeys(hk);
        CHECK(hk.slotKey(aa::CcsDecoder::slotByName("MENU")) == 0 &&
              hk.slotKey(aa::CcsDecoder::slotByName("OPTIONS")) == 0 &&
              hk.slotKey(aa::CcsDecoder::slotByName("MAP")) == 0);            // iDrive's
        CHECK(hk.slotKey(aa::CcsDecoder::slotByName("COM")) == aa::AAK_TEL);  // not KEYCODE_CALL (phone redialled)
        CHECK(hk.slotKey(aa::CcsDecoder::slotByName("NAV")) == aa::AAK_NAVIGATION);
        CHECK(hk.slotKey(aa::CcsDecoder::slotByName("MEDIA")) == aa::AAK_MEDIA);
        CHECK(hk.slotKey(aa::CcsDecoder::slotByName("BACK")) == aa::AAK_BACK);
        CHECK(evo::isAppKey(aa::AAK_TEL) && evo::isAppKey(aa::AAK_NAVIGATION) && evo::isAppKey(aa::AAK_MEDIA) &&
              !evo::isAppKey(aa::AAK_BACK) && !evo::isAppKey(0) && !evo::isAppKey(aa::AAK_CALL));
        CHECK(evo::isBackKey(aa::AAK_BACK) && evo::isBackKey(aa::AAK_DPAD_LEFT) && !evo::isBackKey(aa::AAK_DPAD_UP) &&
              !evo::isBackKey(aa::AAK_DPAD_RIGHT) && !evo::isBackKey(aa::AAK_MEDIA) && !evo::isBackKey(0));
        setenv("EVO_KEY_COM", "0", 1);  // the environment is never read
        aa::CcsDecoder ov;
        evo::configureHardKeys(ov);
        CHECK(ov.slotKey(aa::CcsDecoder::slotByName("COM")) == aa::AAK_TEL);
        unsetenv("EVO_KEY_COM");
        // Touch-sensitive keys (observed on the car: merely touching OPTION left Android Auto): 4 = finger resting =
        // not pressed, 7 = no information (state kept), 1/2/3 = pressed.
        uint8_t prev[8] = {0}, out[8];
        const uint8_t touch[7] = {0, 0, 4, 0, 0, 0, 0}, press[7] = {0, 0, 1, 0, 0, 0, 0},
                      noinf[7] = {7, 7, 7, 7, 7, 7, 7};
        const uint8_t hold[7] = {0, 0, 2, 0, 0, 0, 0}, rel[7] = {0, 0, 4, 0, 0, 0, 0};
        evo::normalizePushButtons(touch, 7, prev, out);
        CHECK(out[2] == 0);
        evo::normalizePushButtons(press, 7, prev, out);
        CHECK(out[2] == 1);
        evo::normalizePushButtons(noinf, 7, prev, out);
        CHECK(out[2] == 1 && out[0] == 0);
        evo::normalizePushButtons(hold, 7, prev, out);
        CHECK(out[2] == 1);
        evo::normalizePushButtons(rel, 7, prev, out);
        CHECK(out[2] == 0);  // finger still on it after the press
        // Through EvoKnob (Android Auto on screen): touches never act, presses do; app keys reach Android Auto.
        struct Rec {
            static void ev(const aa::CcsEvent& e, void* u) {
                Rec* r = static_cast<Rec*>(u);
                if (r->n < 16) {
                    r->e[r->n++] = e;
                }
            }
            static void local(const char* name, void* u) {
                Rec* r = static_cast<Rec*>(u);
                snprintf(r->localKey, sizeof(r->localKey), "%s", name);
                ++r->locals;
            }
            static void app(const char* name, void* u) {
                Rec* r = static_cast<Rec*>(u);
                snprintf(r->appKey, sizeof(r->appKey), "%s", name);
                ++r->apps;
            }
            aa::CcsEvent e[16];
            int n, locals, apps;
            char localKey[16], appKey[24];
        } rec;
        memset(&rec, 0, sizeof(rec));
        evo::EvoKnob kk;
        kk.attachForTest(evo::INPUT_FORWARD, &Rec::ev, &rec);
        kk.setOwned(true);
        kk.setHardKeyCallback(&Rec::local, &rec);
        kk.setAppKeyCallback(&Rec::app, &rec);
        evo::VmostMsgView pv;
        pv.addr = 0x0100;
        pv.fblock = 0xE5;
        pv.inst = 0x03;
        pv.fkt = 0xC47;
        pv.op = 0xC;
        pv.len = 7;
        uint8_t k0[7] = {0}, kOptTouch[7] = {0, 0, 4, 0, 0, 0, 0}, kOpt[7] = {0, 0, 1, 0, 0, 0, 0};
        uint8_t kNavTouch[7] = {0, 0, 0, 0, 0, 4, 0}, kNav[7] = {0, 0, 0, 0, 0, 1, 0}, kCom[7] = {0, 0, 0, 1, 0, 0, 0};
        pv.data = k0;
        kk.onMessage(pv);
        pv.data = kOptTouch;
        kk.onMessage(pv);
        CHECK(rec.locals == 0 && rec.n == 0);  // touch: nothing
        pv.data = kOpt;
        kk.onMessage(pv);
        CHECK(rec.locals == 1 && !strcmp(rec.localKey, "OPTIONS"));
        pv.data = kOptTouch;
        kk.onMessage(pv);
        pv.data = k0;
        kk.onMessage(pv);
        pv.data = kNavTouch;
        kk.onMessage(pv);
        CHECK(rec.n == 0 && rec.apps == 0);
        pv.data = kNav;
        kk.onMessage(pv);
        CHECK(rec.n == 1 && rec.e[0].keycode == aa::AAK_NAVIGATION && rec.e[0].down == 1 && rec.apps == 1 &&
              !strcmp(rec.appKey, "NAV"));
        pv.data = k0;
        kk.onMessage(pv);
        CHECK(rec.n == 2 && rec.e[1].down == 0);
        kk.setPhoneToIdrive(true);  // call: COM is iDrive's call screen
        pv.data = kCom;
        kk.onMessage(pv);
        CHECK(rec.n == 2 && rec.locals == 2 && !strcmp(rec.localKey, "COM"));
        pv.data = k0;
        kk.onMessage(pv);
        kk.setPhoneToIdrive(false);
        pv.data = kCom;
        kk.onMessage(pv);
        CHECK(rec.n == 3 && rec.e[2].keycode == aa::AAK_TEL && rec.apps == 2);
        kk.setPhoneToIdrive(true);  // a call begins while COM is held: its release still goes where its press went
        pv.data = k0;
        kk.onMessage(pv);
        CHECK(rec.n == 4 && rec.e[3].keycode == aa::AAK_TEL && rec.e[3].down == 0);
        kk.setPhoneToIdrive(false);
        rec.n = 3;  // the recorder keeps 16 events
        {  // BACK and a left tilt are iDrive's BACK too: they go to Android Auto, and the app key callback runs
            Rec rb;
            memset(&rb, 0, sizeof(rb));
            evo::EvoKnob kb;
            kb.attachForTest(evo::INPUT_FORWARD, &Rec::ev, &rb);
            kb.setOwned(true);
            kb.setAppKeyCallback(&Rec::app, &rb);
            evo::VmostMsgView m = pv;  // PushButtonsState, instance 3
            uint8_t none[7] = {0}, kBack[7] = {0, 1, 0, 0, 0, 0, 0};
            m.data = none;
            kb.onMessage(m);
            m.data = kBack;
            kb.onMessage(m);
            CHECK(rb.n == 1 && rb.e[0].keycode == aa::AAK_BACK && rb.e[0].down == 1 && rb.apps == 1 &&
                  !strcmp(rb.appKey, "BACK"));
            m.data = none;
            kb.onMessage(m);
            CHECK(rb.n == 2 && rb.apps == 1);  // its release: no callback
            m.fkt = 0xC46;                     // RotaryEncoderState: [4] the tilt on a 12-step clock
            m.len = 8;
            uint8_t centred[8] = {1, 0, 0, 0, 0, 0, 0, 0xff}, left[8] = {2, 0, 0, 0, 10, 0, 0, 0xff},
                    up[8] = {3, 0, 0, 0, 1, 0, 0, 0xff}, right[8] = {4, 0, 0, 0, 4, 0, 0, 0xff};
            m.data = centred;
            kb.onMessage(m);
            m.data = left;
            kb.onMessage(m);
            CHECK(rb.n == 3 && rb.e[2].keycode == aa::AAK_DPAD_LEFT && rb.apps == 2 && !strcmp(rb.appKey, "TILT_LEFT"));
            m.data = centred;
            kb.onMessage(m);
            m.data = up;
            kb.onMessage(m);
            m.data = right;
            kb.onMessage(m);
            CHECK(rb.n == 7 && rb.apps == 2);  // up and right go to Android Auto alone
        }
        // A press that reached Android Auto gets its release, once, even if the picture left meanwhile.
        {
            const int beforeHold = rec.n, appsBefore = rec.apps;
            pv.data = kNav;
            kk.onMessage(pv);
            CHECK(rec.n == beforeHold + 1 && rec.e[beforeHold].down == 1);
            kk.setOwned(false);  // camera, popup or menu takes the screen while NAV is held
            kk.pollTurnForTest();
            CHECK(rec.n == beforeHold + 2 && rec.e[beforeHold + 1].down == 0 &&
                  rec.e[beforeHold + 1].keycode == aa::AAK_NAVIGATION);
            kk.pollTurnForTest();
            pv.data = k0;
            kk.onMessage(pv);  // the real release: already sent
            CHECK(rec.n == beforeHold + 2);
            pv.data = kNav;
            kk.onMessage(pv);  // a press while iDrive owns the screen: its release does not go to AA either
            pv.data = k0;
            kk.onMessage(pv);
            CHECK(rec.n == beforeHold + 2);
            kk.setOwned(true);
            rec.n = beforeHold;  // the recorder keeps 16 events
            rec.apps = appsBefore;
        }
        // An ignored controller instance must not change the state retained for status 7 (no information).
        const int beforeForeign = rec.n;
        pv.inst = 5;
        pv.data = kNav;
        kk.onMessage(pv);
        pv.inst = 3;
        pv.data = noinf;
        kk.onMessage(pv);
        CHECK(rec.n == beforeForeign);
        pv.data = k0;
        kk.onMessage(pv);
        // Steering wheel phone button 15.02.400: 1 pressed / 0 released / 3 no information -> AA phone app.
        evo::VmostMsgView tv;
        tv.addr = 0x0100;
        tv.fblock = 0x15;
        tv.inst = 0x02;
        tv.fkt = 0x400;
        tv.op = 0xC;
        tv.len = 1;
        uint8_t t1[1] = {1}, t0[1] = {0}, t3[1] = {3};
        tv.data = t1;
        CHECK(evo::decodeTelephoneButton(tv) == 1);
        tv.data = t0;
        CHECK(evo::decodeTelephoneButton(tv) == 0);
        tv.data = t3;
        CHECK(evo::decodeTelephoneButton(tv) == -1);
        tv.fkt = 0x401;
        tv.data = t1;
        CHECK(evo::decodeTelephoneButton(tv) == -1);
        tv.fkt = 0x400;
        const int before = rec.n;
        tv.data = t1;
        kk.onMessage(tv);
        tv.data = t3;
        kk.onMessage(tv);
        tv.data = t1;
        kk.onMessage(tv);  // one press
        CHECK(rec.n == before + 2 && rec.e[before].keycode == aa::AAK_TEL && rec.e[before].down == 1 &&
              rec.e[before + 1].down == 0 && rec.apps == 3 && !strcmp(rec.appKey, "WHEEL_PHONE"));
        tv.data = t0;
        kk.onMessage(tv);
        // Voice button 15.02.512, same status byte (seen on the car: 01 pressed, 00 released, also for a 3 s hold).
        // A tap stays with iDrive; a hold of kVoiceHoldMs sends Android Auto's voice key once, while still held, on
        // the same conditions as the phone button.
        evo::VmostMsgView pt = tv;
        pt.fkt = 0x512;
        {
            uint8_t p1[1] = {1}, p0[1] = {0}, p3[1] = {3};
            pt.data = p1;
            CHECK(evo::decodeVoiceButton(pt) == 1);
            CHECK(evo::decodeTelephoneButton(pt) == -1);
            pt.data = p3;
            CHECK(evo::decodeVoiceButton(pt) == -1);
            CHECK(evo::kVoiceHoldMs > 750);  // above BMW's own limit, so a press never goes to both
            const int b0 = rec.n;
            // A tap: pressed and released at once. Nothing to Android Auto, then or later.
            pt.data = p1;
            kk.onMessage(pt);
            pt.data = p0;
            kk.onMessage(pt);
            kk.onTick(evo::monoMs() + evo::kVoiceHoldMs + 100);
            CHECK(rec.n == b0);
            // A hold: nothing before kVoiceHoldMs, the voice key once it is reached, nothing more on release.
            pt.data = p1;
            kk.onMessage(pt);
            kk.onMessage(pt);  // a repeated status while held: still one press
            const uint32_t down = evo::monoMs();
            kk.onTick(down + evo::kVoiceHoldMs / 2);
            CHECK(rec.n == b0);
            kk.onTick(down + evo::kVoiceHoldMs + 50);
            kk.onTick(down + evo::kVoiceHoldMs + 150);
            CHECK(rec.n == b0 + 2 && rec.e[b0].keycode == aa::AAK_SEARCH && rec.e[b0].down == 1 &&
                  rec.e[b0 + 1].keycode == aa::AAK_SEARCH && rec.e[b0 + 1].down == 0);
            pt.data = p0;
            kk.onMessage(pt);
            CHECK(rec.n == b0 + 2);
            // During a call the voice button is iDrive's, as the phone button is.
            kk.setPhoneToIdrive(true);
            pt.data = p1;
            kk.onMessage(pt);
            kk.onTick(evo::monoMs() + evo::kVoiceHoldMs + 50);
            pt.data = p0;
            kk.onMessage(pt);
            CHECK(rec.n == b0 + 2);
            kk.setPhoneToIdrive(false);
            // SearchSwitch1 0x511 and SpecialFunction 0x513 do nothing.
            pt.fkt = 0x511;
            pt.data = p1;
            kk.onMessage(pt);
            pt.fkt = 0x513;
            kk.onMessage(pt);
            kk.onTick(evo::monoMs() + evo::kVoiceHoldMs + 50);
            CHECK(rec.n == b0 + 2);
            pt.fkt = 0x512;
        }
        // The roller, RotarySteps 15.02.C30 (below 0x7F down iDrive's lists, above up) and RotaryPress 15.02.C31 (1
        // pressed, 0 released): a roll then a push is one skip, down the next track, up the previous. It goes to the
        // wheel callback, not to the key callback; a roll alone does nothing, and nothing goes out during a call.
        {
            struct Turns {
                static void got(int direction, void* u) {
                    Turns* t = static_cast<Turns*>(u);
                    t->last = direction;
                    ++t->n;
                }
                int n, last;
            } turns = {0, 0};
            kk.setWheelSkipCallback(&Turns::got, &turns);
            evo::VmostMsgView rv = tv;
            rv.fkt = 0xC30;
            uint8_t down2[1] = {0x7D}, up1[1] = {0x80}, still[1] = {0x7F}, none[1] = {0xFF};
            rv.data = down2;
            CHECK(evo::decodeRotarySteps(rv) == 2);
            rv.data = up1;
            CHECK(evo::decodeRotarySteps(rv) == -1);
            rv.data = still;
            CHECK(evo::decodeRotarySteps(rv) == 0);
            rv.data = none;
            CHECK(evo::decodeRotarySteps(rv) == 0);
            rv.op = 0x1;  // our own Get
            rv.data = down2;
            CHECK(evo::decodeRotarySteps(rv) == 0);
            rv.op = 0xC;
            rv.fkt = 0x401;
            CHECK(evo::decodeRotarySteps(rv) == 0);
            rv.fkt = 0xC30;
            evo::VmostMsgView pv2 = tv;
            pv2.fkt = 0xC31;
            uint8_t in[1] = {1}, out[1] = {0}, noinfo[1] = {3};
            pv2.data = in;
            CHECK(evo::decodeRotaryPress(pv2) == 1);
            CHECK(evo::decodeRotarySteps(pv2) == 0);
            pv2.data = out;
            CHECK(evo::decodeRotaryPress(pv2) == 0);
            pv2.data = noinfo;
            CHECK(evo::decodeRotaryPress(pv2) == -1);
            const int keysBefore = rec.n;
            kk.onMessage(rv);     // rolled down
            CHECK(turns.n == 0);  // a roll alone
            pv2.data = in;
            kk.onMessage(pv2);
            kk.onMessage(pv2);  // still held: one push
            pv2.data = out;
            kk.onMessage(pv2);
            CHECK(turns.n == 1 && turns.last == 1 && rec.n == keysBefore);
            pv2.data = in;
            kk.onMessage(pv2);  // pushed again with no roll before it
            pv2.data = out;
            kk.onMessage(pv2);
            CHECK(turns.n == 1);
            rv.data = up1;
            kk.onMessage(rv);  // rolled up
            pv2.data = in;
            kk.onMessage(pv2);
            pv2.data = out;
            kk.onMessage(pv2);
            CHECK(turns.n == 2 && turns.last == -1 && rec.n == keysBefore);
            evo::EvoKnob kc;  // during a call: iDrive's
            Turns callTurns = {0, 0};
            kc.attachForTest(evo::INPUT_FORWARD, &Rec::ev, &rec);
            kc.setWheelSkipCallback(&Turns::got, &callTurns);
            kc.setPhoneToIdrive(true);
            kc.onMessage(rv);
            pv2.data = in;
            kc.onMessage(pv2);
            CHECK(callTurns.n == 0);
            evo::EvoKnob ko;  // the observing mode only logs
            Turns observed = {0, 0};
            ko.attachForTest(evo::INPUT_OBSERVE, &Rec::ev, &rec);
            ko.setWheelSkipCallback(&Turns::got, &observed);
            ko.onMessage(rv);
            ko.onMessage(pv2);
            CHECK(observed.n == 0);
            kk.setWheelSkipCallback(nullptr, nullptr);
        }
        const int beforeHidden = rec.n;
        kk.setOwned(false);
        tv.data = t1;
        kk.onMessage(tv);
        CHECK(rec.n == beforeHidden);  // AA not on screen: iDrive's
    }
    // Volume level, AudioMaster 20.00.C08 Status [PosX, PosY, value, min, max], and the Get that opens the filter.
    {
        evo::VmostMsgView lv;
        evo::VolumeLevel level = {0, 0, 0};
        uint8_t ok[5] = {0x01, 0x00, 17, 0, 40}, top[5] = {1, 0, 40, 0, 40}, over[5] = {1, 0, 41, 0, 40},
                flat[5] = {1, 0, 0, 0, 0};
        lv.addr = 0x0100;
        lv.fblock = 0x20;
        lv.inst = 0x00;
        lv.fkt = 0xC08;
        lv.op = 0xC;
        lv.len = 5;
        lv.data = ok;
        CHECK(evo::decodeVolumeLevel(lv, level) && level.value == 17 && level.min == 0 && level.max == 40);
        lv.data = top;
        CHECK(evo::decodeVolumeLevel(lv, level) && level.value == 40);
        lv.data = over;
        CHECK(!evo::decodeVolumeLevel(lv, level));  // above max
        lv.data = flat;
        CHECK(!evo::decodeVolumeLevel(lv, level));  // no range
        uint8_t prompt[5] = {0x02, 0x00, 10, 0, 40}, phone[5] = {0x03, 0x00, 20, 0, 40},
                gong[5] = {0x06, 0x00, 5, 0, 40};
        lv.data = prompt;
        CHECK(!evo::decodeVolumeLevel(lv, level));  // a navigation prompt's volume, not the music's
        lv.data = phone;
        CHECK(!evo::decodeVolumeLevel(lv, level));
        lv.data = gong;
        CHECK(!evo::decodeVolumeLevel(lv, level));
        // PosX 0: the whole array, the music's record first, then the prompt's and the call's.
        uint8_t all[11] = {0x00, 0x00, 23, 0, 40, 12, 5, 40, 18, 5, 40};
        lv.data = all;
        lv.len = 11;
        CHECK(evo::decodeVolumeLevel(lv, level) && level.value == 23 && level.min == 0 && level.max == 40);
        lv.len = 5;
        CHECK(evo::decodeVolumeLevel(lv, level) && level.value == 23);  // the music's record alone
        lv.data = ok;
        lv.len = 4;
        CHECK(!evo::decodeVolumeLevel(lv, level));  // cut short
        lv.len = 5;
        lv.op = 0xF;
        CHECK(!evo::decodeVolumeLevel(lv, level));  // error answer, e.g. to our Get
        lv.op = 0xC;
        lv.fkt = 0xC09;
        CHECK(!evo::decodeVolumeLevel(lv, level));
        lv.fkt = 0xC08;
        static const uint8_t record[2] = {0x01, 0x00};
        evo::VmostMsgOut lg;
        evo::buildVmostGet(lg, 0x20, 0x00, 0xC08, record, 2);
        CHECK(lg.op == 1 && lg.len == 2 && lg.data == record && lg.fblock == 0x20 && lg.fkt == 0xC08);
        // Through the knob: the callback gets the level, whoever owns the screen.
        struct LevelSink {
            unsigned n, last;
            static void cb(const evo::VolumeLevel& l, void* u) {
                LevelSink* s = static_cast<LevelSink*>(u);
                ++s->n;
                s->last = l.value;
            }
        } sink = {0, 0};
        evo::EvoKnob lk;
        lk.setVolumeLevelCallback(LevelSink::cb, &sink);
        lk.onMessage(lv);
        CHECK(sink.n == 1 && sink.last == 17);
        lv.op = 0xF;
        lk.onMessage(lv);
        CHECK(sink.n == 1);
        lv.op = 0xC;
        lv.data = prompt;
        lk.onMessage(lv);
        CHECK(sink.n == 1);  // a navigation prompt's volume shows no pill
        lv.data = all;
        lv.len = 11;
        lk.onMessage(lv);
        CHECK(sink.n == 2 && sink.last == 23);  // the whole array shows the music's level
    }
    // Volume buttons (HmiMain3D CDevVolumeControl): CECenterStack 15.0C.C01 [AudioVolume, Steps],
    // ControlElementsMFL 15.02.401 [UWord, AudioVolume, Steps]; AudioVolume 1/2 = a step, 0/3 = nothing.
    {
        evo::VmostMsgView vv;
        unsigned st = 99;
        uint8_t cs1[2] = {1, 2}, cs2[2] = {2, 1}, cs0[2] = {0, 0}, cs3[2] = {3, 1}, mfl[4] = {0x00, 0x10, 2, 1};
        vv.addr = 0x0100;
        vv.fblock = 0x15;
        vv.inst = 0x0C;
        vv.fkt = 0xC01;
        vv.op = 0xC;
        vv.len = 2;
        vv.data = cs1;
        CHECK(evo::decodeVolumeButton(vv, &st) == 1 && st == 2);
        vv.data = cs2;
        CHECK(evo::decodeVolumeButton(vv, &st) == 1 && st == 1);
        vv.data = cs0;
        CHECK(evo::decodeVolumeButton(vv, &st) == 0);
        vv.data = cs3;
        CHECK(evo::decodeVolumeButton(vv, &st) == 0);
        vv.data = cs1;
        vv.op = 0xF;  // error, not status
        CHECK(evo::decodeVolumeButton(vv, &st) == 0);
        vv.op = 0xC;
        vv.fblock = 0xE5;
        CHECK(evo::decodeVolumeButton(vv, &st) == 0);
        vv.fblock = 0x15;
        vv.inst = 0x02;
        vv.fkt = 0x401;
        vv.len = 4;
        vv.data = mfl;
        CHECK(evo::decodeVolumeButton(vv, &st) == 1 && st == 1);
        vv.len = 2;
        CHECK(evo::decodeVolumeButton(vv, &st) == 0);  // short MFL frame
        struct Count {
            static void cb(unsigned s, void* u) { *static_cast<unsigned*>(u) += s; }
        };
        unsigned total = 0;
        evo::EvoKnob kv;
        kv.setVolumeCallback(&Count::cb, &total);
        vv.len = 4;
        kv.onMessage(vv);
        vv.inst = 0x0C;
        vv.fkt = 0xC01;
        vv.len = 2;
        vv.data = cs1;
        kv.onMessage(vv);
        vv.data = cs0;
        kv.onMessage(vv);
        CHECK(total == 3);  // 1 (wheel) + 2 (knob), the idle frame ignored
    }
    {  // Older controller protocol (instance 0x01, other BMW models): knob, centre push, tilt, hard key.
        aa::CcsDecoder d;
        aa::CcsEvent ev[8];
        const uint8_t base[7] = {0x01, 0x1D, 0x21, 0x00, 0x10, 0x1E, 0x00};
        assert(d.feed(0xE5, 0x01, 0xC10, 0xC, base, 7, ev, 8) == 0);  // the first position only sets the base
        const uint8_t detent[7] = {0x01, 0x1D, 0x22, 0x00, 0x11, 0x1E, 0x00};
        assert(d.feed(0xE5, 0x01, 0xC10, 0xC, detent, 7, ev, 8) == 1 && ev[0].kind == 2 && ev[0].delta == 1);
        const uint8_t notConfigured[7] = {0x01, 0x1D, 0xFF, 0x00, 0x12, 0x1E, 0x00};
        assert(d.feed(0xE5, 0x01, 0xC10, 0xC, notConfigured, 7, ev, 8) == 0);
        const uint8_t push[7] = {0x01, 0x1D, 0x23, 0x01, 0x00, 0x1E, 0x01};
        assert(d.feed(0xE5, 0x01, 0xC20, 0xC, push, 7, ev, 8) == 1 && ev[0].keycode == aa::AAK_DPAD_CENTER &&
               ev[0].down);
        const uint8_t tilt[7] = {0x01, 0x1D, 0x24, 0x01, 0x01, 0x1D, 0x00};
        assert(d.feed(0xE5, 0x01, 0xC20, 0xC, tilt, 7, ev, 8) == 1 && ev[0].keycode == aa::AAK_DPAD_UP && ev[0].down);
        const uint8_t menu[7] = {0x01, 0x1D, 0x25, 0x01, 0x00, 0x00, 0x01};
        assert(d.feed(0xE5, 0x01, 0xC20, 0xC, menu, 7, ev, 8) == 1 && ev[0].keycode == aa::AAK_HOME && ev[0].down);
        assert(d.feed(0xE5, 0x03, 0xC10, 0xC, detent, 7, ev, 8) == 0);  // not on the CCS35up instance
    }
    {  // One controller protocol per car, the first one heard. When the older one is read: test_knob_fallback.cpp.
        using aa::CcsProtocol;
        CcsProtocol g20;  // answers on CCS35up: the older protocol's status is dropped from then on
        CHECK(g20.accept(0x03, 0xC46) && g20.kind() == CcsProtocol::kCcs35up);
        CHECK(!g20.accept(0x01, 0xC10) && !g20.accept(0x01, 0xC20) && g20.accept(0x03, 0xC4F));
        CHECK(g20.accept(0x01, 0xC30));  // a function of neither protocol is not judged
        CcsProtocol i3;                  // the older protocol first: CCS35up is dropped
        CHECK(i3.accept(0x01, 0xC30) && i3.kind() == CcsProtocol::kUnknown);
        CHECK(i3.accept(0x01, 0xC10) && i3.kind() == CcsProtocol::kOlder && !i3.accept(0x03, 0xC46));
        CHECK(CcsProtocol::of(0x03, 0xC10) == CcsProtocol::kUnknown &&
              CcsProtocol::of(0x01, 0xC46) == CcsProtocol::kUnknown);

        // Through EvoKnob: the older controller's knob and BACK reach Android Auto, a later CCS35up message does not.
        struct Got {
            static void ev(const aa::CcsEvent& e, void* u) {
                Got* g = static_cast<Got*>(u);
                if (g->n < 8) {
                    g->e[g->n++] = e;
                }
            }
            aa::CcsEvent e[8];
            int n;
        } got;
        memset(&got, 0, sizeof(got));
        evo::EvoKnob old;
        old.attachForTest(evo::INPUT_FORWARD, &Got::ev, &got);
        old.setOwned(true);
        evo::VmostMsgView ov;
        memset(&ov, 0, sizeof(ov));
        ov.addr = 0x0100;
        ov.fblock = 0xE5;
        ov.inst = 0x01;
        ov.op = 0xC;
        const uint8_t other[4] = {0x01, 0x1D, 0x06, 0x00};  // the i3's only E5 message before its older reads
        ov.fkt = 0xC30;
        ov.len = 4;
        ov.data = other;
        old.onMessage(ov);
        CHECK(got.n == 0 && old.protocol() == CcsProtocol::kUnknown);
        const uint8_t base[7] = {0x01, 0x1D, 0x21, 0x00, 0x10, 0x1E, 0x00};
        const uint8_t detent[7] = {0x01, 0x1D, 0x22, 0x00, 0x11, 0x1E, 0x00};
        ov.fkt = 0xC10;
        ov.len = 7;
        ov.data = base;
        old.onMessage(ov);
        ov.data = detent;
        old.onMessage(ov);
        CHECK(old.protocol() == CcsProtocol::kOlder && got.n == 1 && got.e[0].kind == 2 && got.e[0].delta == 1);
        const uint8_t back[7] = {0x01, 0x1D, 0x23, 0x01, 0x00, 0x00, 0x02};
        ov.fkt = 0xC20;
        ov.data = back;
        old.onMessage(ov);
        CHECK(got.n == 2 && got.e[1].keycode == aa::AAK_BACK && got.e[1].down == 1);
        const uint8_t turned[8] = {0x0C, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF};
        const uint8_t turnedOn[8] = {0x0D, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0xFF};
        ov.inst = 0x03;
        ov.fkt = 0xC46;
        ov.len = 8;
        ov.data = turned;
        old.onMessage(ov);
        ov.data = turnedOn;
        old.onMessage(ov);
        CHECK(got.n == 2);  // the other protocol is dropped: one action, one event
    }
    {  // Panel pixels on the phone's canvas: as they are at 720p, times 1.5 at 1080p, corners included.
        aa::TouchEventOut panel;
        memset(&panel, 0, sizeof(panel));
        panel.n = 2;
        panel.p[0].x = 1279;
        panel.p[0].y = 479;
        panel.p[1].x = 640;
        panel.p[1].y = 0;
        panel.action = 5;
        panel.index = 1;
        const aa::TouchEventOut same = evo::toCanvas(panel, 1280, 480, 1280, 480);
        CHECK(same.n == 2 && same.p[0].x == 1279 && same.p[0].y == 479 && same.p[1].x == 640 && same.p[1].y == 0);
        const aa::TouchEventOut hd = evo::toCanvas(panel, 1280, 480, 1920, 720);
        CHECK(hd.n == 2 && hd.p[0].x == 1918 && hd.p[0].y == 718 && hd.p[1].x == 960 && hd.p[1].y == 0);
        CHECK(hd.action == 5 && hd.index == 1 && hd.p[1].id == panel.p[1].id);
    }
    {  // An 800x400 panel: as they are on the 800x480 canvas, times 1.6 on the 1280x720 one.
        aa::TouchEventOut panel;
        memset(&panel, 0, sizeof(panel));
        panel.n = 1;
        panel.p[0].x = 799;
        panel.p[0].y = 399;
        const aa::TouchEventOut same = evo::toCanvas(panel, 800, 400, 800, 400);
        CHECK(same.p[0].x == 799 && same.p[0].y == 399);
        const aa::TouchEventOut hd = evo::toCanvas(panel, 800, 400, 1280, 640);
        CHECK(hd.p[0].x == 1278 && hd.p[0].y == 638);
    }
    {  // A 1440x540 panel on Wi-Fi, the top 1280x480 of 1280x720 stretched to it: divided by 1.125, the panel's last
       // pixel on the picture's last one.
        aa::TouchEventOut panel;
        memset(&panel, 0, sizeof(panel));
        panel.n = 2;
        panel.p[0].x = 1439;
        panel.p[0].y = 539;
        panel.p[1].x = 720;
        panel.p[1].y = 270;
        const aa::TouchEventOut wifi = evo::toCanvas(panel, 1440, 540, 1280, 480);
        CHECK(wifi.p[0].x == 1279 && wifi.p[0].y == 479 && wifi.p[1].x == 640 && wifi.p[1].y == 240);
        // The tracker keeps the panel's whole width once told its size (EvoTouch::setPanel); its 1280x720 default
        // would clamp the last 160 columns to x 1279.
        evo::TouchTracker wide;
        aa::TouchEventOut ev[16];
        CHECK(frame(wide, 1439, 539, 1, 0, ev) == 1 && ev[0].p[0].x == 1279);
        CHECK(wide.releaseAll(ev, 16) == 1);
        wide.setBounds(1439, 539);
        CHECK(frame(wide, 1439, 539, 1, 12, ev) == 1 && ev[0].p[0].x == 1439 && ev[0].p[0].y == 539);
        const aa::TouchEventOut edge = evo::toCanvas(ev[0], 1440, 540, 1920, 720);
        CHECK(edge.p[0].x == 1918 && edge.p[0].y == 718);
    }
    {  // A MINI's round surround: the phone's display is the canvas less 40 columns each side at 1280 (25 at 800).
       // A touch on a hidden column reaches the nearest edge of the phone's display; the middle maps across it.
        aa::TouchEventOut panel;
        memset(&panel, 0, sizeof(panel));
        panel.n = 4;
        panel.p[0].x = 0;
        panel.p[0].y = 240;
        panel.p[1].x = 40;
        panel.p[1].y = 100;
        panel.p[2].x = 639;
        panel.p[2].y = 479;
        panel.p[3].x = 1279;
        panel.p[3].y = 0;
        const aa::TouchEventOut mini = evo::toCanvas(panel, 1280, 480, 1280, 480, 40);
        CHECK(mini.n == 4 && mini.p[0].x == 0 && mini.p[1].x == 0 && mini.p[2].x == 599 && mini.p[3].x == 1199);
        CHECK(mini.p[2].y == 479 && mini.p[3].y == 0);
        panel.n = 3;
        panel.p[0].x = 25;
        panel.p[1].x = 400;
        panel.p[2].x = 799;
        const aa::TouchEventOut small = evo::toCanvas(panel, 800, 480, 800, 480, 25);
        CHECK(small.n == 3 && small.p[0].x == 0 && small.p[1].x == 375 && small.p[2].x == 749);
        panel.n = 4;  // the 1080p cable canvas: 60 columns each side of 1920
        panel.p[0].x = 40;
        panel.p[1].x = 700;
        panel.p[2].x = 1279;
        const aa::TouchEventOut hdMini = evo::toCanvas(panel, 1280, 480, 1920, 720, 60);
        CHECK(hdMini.n == 4 && hdMini.p[0].x == 0 && hdMini.p[1].x == 990 && hdMini.p[2].x == 1799);
    }
    {  // An F45 (software 202402191339), frames from its log: 1 ms after a press, a message without touch data as
       // iDrive reads it (byte 2 of record 1's data, byte 0 of record 2's), which leaves iDrive's fingers as they
       // were. Read as a touch frame it had no finger: the finger was lifted at once, and every swipe reached the
       // phone as a tap.
        static const unsigned char press[112] = {
            0xb0, 0x04, 0x80, 0x02, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x02, 0x00,
            0x00, 0xc5, 0x40, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xe1, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xc1, 0x40, 0xe2, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xe3, 0x00, 0x00, 0x40, 0x0d,
            0x00, 0xc1, 0x40, 0xe4, 0x80, 0x01, 0x02, 0x6b, 0x00, 0xc1, 0x40, 0xe5, 0x00, 0x60, 0x26, 0x10,
            0x00, 0xc1, 0x40, 0xe6, 0x00, 0xfa, 0x00, 0x04, 0x00, 0xc1, 0x40, 0xe7, 0xfe, 0xfe, 0x03, 0xfd,
            0x00, 0xc1, 0x40, 0xe8, 0x00, 0xfe, 0x04, 0x00, 0x00, 0xc1, 0x40, 0xe9, 0xfa, 0xf8, 0xf6, 0xfa,
            0x00, 0xc1, 0x40, 0xea, 0xf6, 0xf8, 0xfa, 0x00, 0x00, 0xc3, 0x40, 0xeb, 0xfb, 0xfb, 0xf9, 0x01,
        };
        static const unsigned char other[112] = {
            0xb0, 0x04, 0x80, 0x02, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x02, 0x00,
            0x00, 0xc5, 0x40, 0xec, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xed, 0x00, 0x00, 0x2a, 0x00,
            0x00, 0xc1, 0x40, 0xee, 0x4f, 0xc0, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xef, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xc1, 0x40, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xf1, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xc1, 0x40, 0xf2, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xf3, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xc1, 0x40, 0xf4, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0xf5, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xc1, 0x40, 0xf6, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc3, 0x40, 0xf7, 0x00, 0x00, 0x00, 0x00,
        };
        aa::TouchEventOut ev[16];
        evo::TouchTracker swipe;
        CHECK(swipe.feed(press, sizeof(press), ev, 16) == 1 && ev[0].action == 0 && ev[0].p[0].x == 619 &&
              ev[0].p[0].y == 96);
        CHECK(swipe.feed(other, sizeof(other), ev, 16) == 0 && swipe.activeCount() == 1 && swipe.skipped() == 1);
        CHECK(frame(swipe, 640, 90, 2, 0xf8, ev) == 1 && ev[0].action == 2 && ev[0].p[0].x == 640);
        CHECK(frame(swipe, 700, 80, 2, 0x04, ev) == 1 && ev[0].action == 2 && ev[0].p[0].x == 700);
        CHECK(frame(swipe, 700, 80, 3, 0x10, ev) == 1 && ev[0].action == 1 && swipe.activeCount() == 0);
        // Two fingers, the second down after an empty message in between: a pinch, where the second finger used to
        // start a gesture of its own.
        static const unsigned char twoFingers[112] = {
            0xb0, 0x04, 0x80, 0x02, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x02, 0x00,
            0x00, 0xc5, 0x40, 0x68, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0x69, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xc1, 0x40, 0x6a, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc1, 0x40, 0x6b, 0x00, 0x00, 0x40, 0x17,
            0x00, 0xc1, 0x40, 0x6c, 0x40, 0x02, 0x02, 0x3d, 0x00, 0xc1, 0x40, 0x6d, 0x00, 0xfb, 0x25, 0x20,
            0x00, 0xc1, 0x40, 0x6e, 0x01, 0xf1, 0x01, 0x43, 0x00, 0xc1, 0x40, 0x6f, 0x2a, 0x11, 0x01, 0xfc,
            0x00, 0xc1, 0x40, 0x70, 0xff, 0xfd, 0x03, 0xff, 0x00, 0xc1, 0x40, 0x71, 0xfb, 0xf9, 0xf7, 0xfb,
            0x00, 0xc1, 0x40, 0x72, 0xf7, 0xf8, 0xf9, 0xff, 0x00, 0xc3, 0x40, 0x73, 0xfa, 0xfb, 0xf8, 0xff,
        };
        evo::TouchTracker pinch;
        CHECK(frame(pinch, 574, 251, 1, 0xe0, ev) == 1 && ev[0].action == 0);
        CHECK(pinch.feed(other, sizeof(other), ev, 16) == 0 && pinch.activeCount() == 1 && pinch.skipped() == 1);
        CHECK(pinch.feed(twoFingers, sizeof(twoFingers), ev, 16) == 2 && ev[0].action == 5 && ev[0].n == 2 &&
              ev[0].p[ev[0].index].x == 497 && ev[1].action == 2 && pinch.activeCount() == 2);
    }
    puts(
        "PASS older BMW controller (C10/C20), one controller protocol per car; input: IPv4/UDP of the copy, touch "
        "machine (press, drag, release, duplicate, fragmented frame, forced release, nothing before the picture, "
        "messages without touch data skipped), "
        "vMOST message -> controller decoder; keys as CarPlay has them (tap ignored, NAV/MEDIA/COM and steering wheel "
        "phone button -> AA apps, COM to iDrive during a call, BACK and a left tilt keep Android Auto up); console and "
        "steering wheel volume buttons decoded; steering wheel roller: roll then push -> one track skip; volume level "
        "(20.00.C08); touches on the 720p and 1080p canvases, from an 800x400 panel, and a 1440x540 panel's right "
        "edge");
    return 0;
}
