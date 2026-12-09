// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/* PC-only stand-in for the HU's libvmostclient.so.1 (tests/test_evo_wlan.cpp, tests/test_knob_fallback.cpp,
 * tests/test_evo_audio.cpp). Records every call into $FAKE_VMOST_LOG and answers like wland: WLANState3 Get ->
 * Status($FAKE_WLAN_STATE); SelectWLANState3 StartResultAck -> ResultAck(handle) then Status(1). $FAKE_WLAN_SILENT=1:
 * no answer at all.
 *
 * Like the car's library (libvmostclient.so.1.6.0, platform/vmost_client.hpp):
 *   - it exports 'connected', 1 from vmostConnect to vmostDisconnect;
 *   - a read or a write that fails runs its own vmostDisconnect, and the call returns an error;
 *   - vmostMostMsgSend and vmostProcessMessages return 26 without a connection, and do nothing else;
 *   - vmostFblockShadowRegister and Deregister do not check: once disconnected they fail on the closed socket and
 *     disconnect again;
 *   - vmostDisconnect does not check either: a second one after a connection frees the message queue twice, which
 *     glibc aborts on the car (free(): invalid pointer). Here: a line in the log and on stderr, then abort();
 *   - vmostFileDescriptorGet still gives the closed socket's number after the disconnection.
 * vmostd leaves after it took $FAKE_VMOST_GONE_AFTER messages (vmostMostMsgSend; 0: at once), as $FAKE_VMOST_GONE_HOW
 * says, and every later write or read fails:
 *   hangup  (the default) it closes its end: the descriptor hangs up;
 *   broken  the connection breaks while a message comes: the descriptor is readable, the read fails;
 *   deaf    its socket takes nothing more: the next write fails before the descriptor says anything.
 * Built with FAKE_VMOST_NO_CONNECTED: a library without the 'connected' symbol, otherwise the same. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef FAKE_VMOST_NO_CONNECTED
static int connected;
#else
int connected; /* as the car's library exports it */
#endif

typedef void (*cb_t)(void*, void*);
static cb_t g_cb;
static void* g_user;
static int g_fd = -1;     /* the library's end; its number stays after the disconnection, as on the car */
static int g_daemon = -1; /* vmostd's end */
static int g_queue;       /* the library's message queue: 0 none, 1 allocated by vmostConnect, 2 freed */
static int g_taken;       /* messages vmostd took on this connection */
static int g_goneAfter;   /* -1: vmostd stays */
static int g_gone;        /* vmostd left: every write and read fails */
static int g_brokenRead;  /* the next read fails */
struct out_msg {
    uint16_t addr;
    uint8_t fblock, inst;
    uint16_t fkt, r0;
    uint32_t op;
    uint16_t len, r1;
    const uint8_t* data;
    uint32_t channel;
};
struct queued {
    uint8_t fblock, inst;
    uint16_t fkt;
    uint32_t op;
    uint16_t len;
    uint8_t data[8];
};
static struct queued g_q[16];
static int g_nq;

static void logLine(const char* text) {
    const char* p = getenv("FAKE_VMOST_LOG");
    FILE* f = p ? fopen(p, "a") : 0;
    if (f) {
        fprintf(f, "%s\n", text);
        fclose(f);
    }
}

static void enqueue(uint8_t fb, uint8_t in, uint16_t fkt, uint32_t op, const uint8_t* d, uint16_t len) {
    if (g_nq >= 16 || g_gone || g_daemon < 0) {
        return;
    }
    struct queued* q = &g_q[g_nq++];
    q->fblock = fb;
    q->inst = in;
    q->fkt = fkt;
    q->op = op;
    q->len = len;
    memcpy(q->data, d, len);
    if (write(g_daemon, "x", 1) != 1) {
    }
}

static void leave(void) {
    const char* how = getenv("FAKE_VMOST_GONE_HOW");
    char line[64];
    how = how ? how : "hangup";
    snprintf(line, sizeof(line), "vmostd leaves (%s)", how);
    logLine(line);
    g_gone = 1;
    g_nq = 0;
    if (strcmp(how, "broken") == 0) {
        g_brokenRead = 1;
        if (write(g_daemon, "x", 1) != 1) {
        }
    } else if (strcmp(how, "deaf") != 0) {
        close(g_daemon);
        g_daemon = -1;
    }
}

int vmostDisconnect(void) {
    logLine("disconnect");
    if (g_queue == 2) {
        logLine("abort: vmostDisconnect again, the message queue freed twice");
        fprintf(stderr, "[fake libvmostclient] vmostDisconnect again: free(): invalid pointer, as on the car\n");
        abort();
    }
    if (g_queue == 1) {
        close(g_fd);
        if (g_daemon >= 0) {
            close(g_daemon);
        }
        g_daemon = -1;
        g_queue = 2;
    }
    connected = 0;
    return 0;
}

/* The library's own vmostDisconnect after a failed read or write. */
static void dropConnection(const char* what) {
    char line[96];
    snprintf(line, sizeof(line), "the library disconnects itself (%s failed)", what);
    logLine(line);
    vmostDisconnect();
}

int vmostConnect(cb_t cb, void* user, int flags) {
    int p[2];
    const char* after = getenv("FAKE_VMOST_GONE_AFTER");
    (void)flags;
    if (pipe(p) != 0) {
        return -1;
    }
    logLine("connect");
    g_cb = cb;
    g_user = user;
    g_nq = 0;
    g_fd = p[0];
    g_daemon = p[1];
    g_queue = 1;
    g_taken = 0;
    g_gone = 0;
    g_brokenRead = 0;
    g_goneAfter = after ? atoi(after) : -1;
    connected = 1;
    if (g_goneAfter == 0) {
        leave();
    }
    return 0;
}

/* The exchange a (de)registration waits on: written whether connected or not, as the car's library does. */
static int exchange(const char* what, uint8_t fb, uint8_t in) {
    char line[48];
    snprintf(line, sizeof(line), "%s %02x.%02x", what, fb, in);
    logLine(line);
    if (g_queue == 2 || g_gone) {
        dropConnection(strcmp(what, "register") == 0 ? "a registration" : "a deregistration");
        return -1;
    }
    return 0;
}
int vmostFblockShadowRegister(uint8_t fb, uint8_t in) {
    return exchange("register", fb, in);
}
int vmostFblockShadowDeregister(uint8_t fb, uint8_t in) {
    return exchange("deregister", fb, in);
}
int vmostFileDescriptorGet(int* fd) {
    *fd = g_fd;
    return 0;
}
int vmostMostMsgSend(void* msg) {
    const struct out_msg* m = (const struct out_msg*)msg;
    char line[160];
    int o = snprintf(line, sizeof(line), "send addr=%04x %02x.%02x.%03x op=%u len=%u :", m->addr, m->fblock, m->inst,
                     m->fkt, m->op, m->len);
    for (unsigned i = 0; i < m->len && o > 0 && o < (int)sizeof(line) - 4; ++i) {
        o += snprintf(line + o, sizeof(line) - o, " %02x", m->data[i]);
    }
    logLine(line);
    if (!connected) {
        return 26;
    }
    if (g_gone) {
        dropConnection("a write");
        return 5;
    }
    ++g_taken;
    if (g_goneAfter >= 0 && g_taken >= g_goneAfter) {
        leave();
        return 0;
    }
    if (getenv("FAKE_WLAN_SILENT")) {
        return 0;
    }
    if (m->fblock == 0xA0 && m->inst == 1 && m->fkt == 0xC10 && m->op == 1) {
        const char* s = getenv("FAKE_WLAN_STATE");
        uint8_t st = (uint8_t)(s ? atoi(s) : 0);
        enqueue(0xA0, 1, 0xC10, 0xC, &st, 1);
    } else if (m->fblock == 0xA0 && m->inst == 1 && m->fkt == 0xC11 && m->op == 6 && m->len == 3) {
        uint8_t one = 1;
        enqueue(0xA0, 1, 0xC11, 0xD, m->data, 2);
        enqueue(0xA0, 1, 0xC10, 0xC, &one, 1);
    } else if (m->fblock == 0x15 && m->inst == 2 && m->fkt == 0x400 && m->op == 1) {
        /* The steering wheel phone button's read. On an i3 it also let E5.01 C30 through: vmostd's filter bit for
         * 15.xx.400 and E5.xx.C30 is the same, 0x15. $FAKE_CCS=i3 sends that message. */
        const char* kind = getenv("FAKE_CCS");
        if (kind && !strcmp(kind, "i3")) {
            static const uint8_t other[4] = {0x01, 0x1D, 0x06, 0x00};
            enqueue(0xE5, 1, 0xC30, 0xC, other, 4);
        }
    } else if (m->fblock == 0xE5 && m->op == 1) {
        /* The iDrive controller (tests/test_knob_fallback.cpp). $FAKE_CCS=35up: a CCS35up controller, which answers
         * the read of its rotary state. $FAKE_CCS=old: the older protocol, which only answers on E5.01: its position,
         * then one detent clockwise. $FAKE_CCS=i3: the same older controller, plus the E5.01 C30 message above.
         * Unset: no controller answers. */
        const char* kind = getenv("FAKE_CCS");
        const int old = kind && (!strcmp(kind, "old") || !strcmp(kind, "i3"));
        if (kind && !strcmp(kind, "35up") && m->inst == 3 && m->fkt == 0xC46) {
            static const uint8_t state[8] = {0};
            enqueue(0xE5, 3, 0xC46, 0xC, state, 8);
        } else if (old && m->inst == 1 && m->fkt == 0xC10) {
            static const uint8_t base[7] = {0x01, 0x1D, 0x21, 0x00, 0x10, 0x1E, 0x00};
            static const uint8_t detent[7] = {0x01, 0x1D, 0x22, 0x00, 0x11, 0x1E, 0x00};
            enqueue(0xE5, 1, 0xC10, 0xC, base, 7);
            enqueue(0xE5, 1, 0xC10, 0xC, detent, 7);
        }
    }
    return 0;
}
int vmostProcessMessages(void) {
    char b[16];
    if (!connected) {
        return 26;
    }
    const ssize_t got = read(g_fd, b, sizeof(b));
    if (got <= 0 || g_brokenRead) {
        dropConnection("a read");
        return 24;
    }
    int n = g_nq;
    g_nq = 0;
    for (int i = 0; i < n; ++i) {
        unsigned char raw[32];
        memset(raw, 0, sizeof(raw));
        uint16_t addr = 0x0100;
        const uint8_t* dp = g_q[i].data;
        memcpy(raw, &addr, 2);
        raw[2] = g_q[i].fblock;
        raw[3] = g_q[i].inst;
        memcpy(raw + 4, &g_q[i].fkt, 2);
        memcpy(raw + 8, &g_q[i].op, 4);
        memcpy(raw + 12, &g_q[i].len, 2);
        memcpy(raw + 16, &dp, sizeof(dp));
        g_cb(raw, g_user);
    }
    return 0;
}
