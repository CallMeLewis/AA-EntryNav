// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Exercise the actual supervisor recovery decisions with simulated Alps/ILM boundaries.
// The real /proc reader and D-Bus encodings have separate process/integration tests.
//
// The supervisor's waits are usleep() loops against evo::monoMs(). Both are replaced below by a clock of the test's
// own, which only a sleep moves, so 15 seconds of waiting pass at once and no check depends on the machine's speed.
#include <unistd.h>

#include "../platform/evo_log.hpp"

namespace evo {
static uint32_t g_testNowMs = 1000;
inline uint32_t testMonoMs() {
    return g_testNowMs;
}
}  // namespace evo
static int testSleep(useconds_t us) {
    evo::g_testNowMs += us / 1000;
    return 0;
}
#define monoMs testMonoMs
#define usleep testSleep
#define main trial_entry_unused
#include "../tools/evo_trial.cpp"
#undef main
#include <assert.h>

#include "../platform/evo_trial_wireless.hpp"

namespace {
// simulated: the slot under test (testSlot), the one Android Auto takes; spare: the other allowed slot (0 or 5).
evo::SppSlotSnapshot simulated, spare;
unsigned testSlot = 0, started = 0, spareConfiguration = 0;
bool spareReadable = false;
unsigned configuration = 0, uuidWrites = 0, configWrites = 0, disconnects = 0;
unsigned transientReads = 0, readerOpens = 0, readerCloses = 0;
bool failUuid = false, failConfig = false, videoGone = true, liveLink = false, failRead = false;
bool refuseDisconnect = false;  // the disconnection request cannot be sent
bool flipKnown = true;
unsigned reconnects = 0;  // the phone connects to the slot again this many times, before the slot is seen free
}  // namespace
namespace evo {
unsigned hotspotRequests = 0;
bool requestWlanAccessPoint(unsigned, WlanRequestResult*) {
    ++hotspotRequests;
    return true;
}
SppSnapshotReader::SppSnapshotReader() : fd_(-1), pid_(123), base_(0), identity_("456") {}
SppSnapshotReader::~SppSnapshotReader() {}
bool SppSnapshotReader::open() {
    ++readerOpens;
    return true;
}
void SppSnapshotReader::close() {
    ++readerCloses;
}
bool SppSnapshotReader::read(unsigned instance, SppSlotSnapshot& out, bool allowSplit) {
    assert(instance == 0 || instance == 5);
    if (instance != testSlot) {
        out = spare;
        return spareReadable;
    }
    if (reconnects && !simulated.connected && simulated.uuidPayload == aaPayload()) {
        --reconnects;
        simulated.connected = true;
        simulated.state = 2;
        simulated.transportState = 1;
    }
    out = simulated;
    if (transientReads) {
        --transientReads;
        return false;
    }
    return !failRead && (allowSplit || out.uuidPayload == out.transportUuidPayload);
}
AlpsSppLink::AlpsSppLink() : p_(0) {}
AlpsSppLink::~AlpsSppLink() {}
bool AlpsSppLink::start(uint8_t instance) {
    assert(instance == 0 || instance == 5);
    started = instance;
    return true;
}
void AlpsSppLink::setMonitorOnly(bool) {}
void AlpsSppLink::closeLink() {}
bool AlpsSppLink::linkUp() {
    return liveLink;
}
int AlpsSppLink::registerUuid(const char* uuid, int timeout) {
    uint8_t parsed[16];
    assert(parseUuid128(uuid, parsed));
    return registerUuidPayload(buildSetUuidPayload(parsed, parsed), timeout);
}
// As the car's stack does: a read of slots 2 to 5 answers slot 0's value (slotConfigurationReadable).
bool AlpsSppLink::readConfiguration(uint8_t instance, uint16_t id, std::vector<uint8_t>& out, int) {
    assert((instance == 0 || instance == 5) && id == 0x6203);
    const unsigned answered = slotConfigurationReadable(instance) ? instance : 0;
    out.assign(1, answered == testSlot ? configuration : spareConfiguration);
    return true;
}
// Every write goes to the slot Android Auto took, never to the other one.
bool AlpsSppLink::setDataInterface(uint8_t value, int) {
    assert(started == testSlot);
    ++configWrites;
    if (failConfig) {
        return false;
    }
    configuration = value;
    return true;
}
int AlpsSppLink::registerUuidPayload(const std::vector<uint8_t>& payload, int) {
    assert(started == testSlot);
    ++uuidWrites;
    if (failUuid) {
        return -1;
    }
    simulated.uuidPayload = simulated.transportUuidPayload = payload;
    return 0;
}
bool AlpsSppLink::requestSppDisconnect() {
    assert(started == testSlot);
    if (refuseDisconnect) {
        return false;
    }
    ++disconnects;
    simulated.state = 1;
    simulated.transportState = 0;
    simulated.connected = false;
    return true;
}
EvoIlm::EvoIlm() {}
bool EvoIlm::screenSize(uint32_t& w, uint32_t& h) {
    w = 1280;
    h = 480;
    return true;
}
bool EvoIlm::validateTarget(uint32_t, uint32_t, uint32_t, uint32_t, bool) {
    return true;
}
bool EvoIlm::renderOrderTopFirst(bool& topFirst) {
    topFirst = true;
    return flipKnown;
}
bool EvoIlm::surfaceAbsent(uint32_t id) {
    assert(id == 0x7eaa0001);
    return videoGone;
}
bool EvoIlm::detachSurface(uint32_t id, uint32_t target) {
    assert(id == 0x7eaa0001 && target == 0x80000000);
    return true;
}
bool apAvailable = true;
bool loadAccessPoint(aa::ApInfo&, std::string&) {
    return apAvailable;
}
void closeInheritedDescriptors() {}  // the test's own descriptors stay
}  // namespace evo
// The whole save / restore cycle on slot 0, on a car where slot 5 is unreadable (not there).
static void recoveryCases(const std::vector<uint8_t>& original) {
    uuidWrites = configWrites = disconnects = configuration = 0;
    const unsigned slot = 0;
    testSlot = slot;
    spare = evo::SppSlotSnapshot();
    spareReadable = false;
    char cwd[4096];
    assert(getcwd(cwd, sizeof(cwd)));
    char dir[] = "/tmp/entry-aa-recovery-test-XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    Baseline b;
    b.pid = 123;
    b.identity = "456";
    b.instance = slot;
    b.interface = 0;
    b.uuid = original;
    evo::SppSnapshotReader reader;
    simulated = evo::SppSlotSnapshot();
    simulated.state = 1;
    simulated.uuidPayload = simulated.transportUuidPayload = b.uuid;
    Baseline checked;
    assert(preflight(reader, checked) && checked.uuid == b.uuid && checked.interface == 0 && checked.instance == slot);
    // Every preflight attempt rescans Alps (close then open), so a retried preflight can pass.
    {
        unsigned o = readerOpens, c = readerCloses;
        assert(preflight(reader, checked));
        assert(readerOpens == o + 1 && readerCloses == c + 1);
    }
    assert(uuidWrites == 0 && configWrites == 0 && disconnects == 0);
    // Hotspot off -> one request to wland (only with --service / g_wlanAuto), not repeated within 60 s.
    evo::apAvailable = false;
    const unsigned h0 = evo::hotspotRequests;                           // recoveryCases runs once per baseline
    assert(!preflight(reader, checked) && evo::hotspotRequests == h0);  // without --service: never
    g_wlanAuto = true;
    assert(!preflight(reader, checked) && evo::hotspotRequests <= h0 + 1);  // at most once per 60 s ...
    assert(!preflight(reader, checked) && evo::hotspotRequests <= h0 + 1);
    assert(evo::hotspotRequests >= 1 && evo::hotspotRequests <= 2);    // ... and twice per run in total
    assert(uuidWrites == 0 && configWrites == 0 && disconnects == 0);  // nothing touched meanwhile
    g_wlanAuto = false;
    evo::apAvailable = true;
    flipKnown = false;
    assert(!preflight(reader, checked));
    flipKnown = true;  // unknown stacking: refuse first
    simulated.connected = true;
    assert(!preflight(reader, checked));
    simulated.connected = false;
    simulated.uuidPayload[1] = 0x22;
    simulated.transportUuidPayload = simulated.uuidPayload;
    assert(!preflight(reader, checked));
    simulated.uuidPayload = simulated.transportUuidPayload = b.uuid;
    assert(save(b));
    Baseline loaded;
    assert(load(loaded) && loaded.uuid == b.uuid && loaded.instance == slot);
    transientReads = 2;  // disconnect can leave the two snapshots in transition briefly
    assert(recover(b, reader));
    assert(uuidWrites == 0 && configWrites == 0 && disconnects == 0);

    // A persistent read failure must time out with no mutation and keep the original journal.
    assert(save(b));
    failRead = true;
    uint32_t begin = evo::monoMs();
    assert(!recover(b, reader) && evo::monoMs() - begin >= 3000 && evo::monoMs() - begin < 5000);
    assert(uuidWrites == 0 && configWrites == 0 && disconnects == 0 && access(journal, F_OK) == 0);
    failRead = false;
    assert(recover(b, reader));

    // Successful AA must disconnect only its selected SPP, restore both originals, then remove journal.
    assert(save(b));
    simulated.uuidPayload = simulated.transportUuidPayload = aaPayload();
    simulated.connected = true;
    simulated.state = 2;
    simulated.transportState = 1;
    configuration = 1;
    assert(recover(b, reader));
    assert(uuidWrites == 1 && configWrites == 1 && disconnects == 1);
    assert(access(journal, F_OK) != 0);

    // Partial SetUuid writes the transport copy before the app copy: recover exact originals while idle.
    assert(save(b));
    simulated.transportUuidPayload = aaPayload();
    configuration = 1;
    assert(recover(b, reader));
    assert(uuidWrites == 2 && disconnects == 1 && configuration == 0);

    // Never disconnect an unconfirmed, still-live registration (could be BMW).
    assert(save(b));
    simulated.transportUuidPayload = aaPayload();
    simulated.connected = true;
    assert(!recover(b, reader));
    assert(uuidWrites == 2 && disconnects == 1 && access(journal, F_OK) == 0);
    simulated.connected = false;
    assert(recover(b, reader));

    // Third-party UUID and process replacement must preserve the journal and cause zero writes.
    assert(save(b));
    simulated.uuidPayload[1] = 0x22;
    unsigned before = uuidWrites;
    assert(!recover(b, reader) && uuidWrites == before);
    simulated.uuidPayload = simulated.transportUuidPayload = b.uuid;
    b.identity = "457";
    assert(!recover(b, reader) && uuidWrites == before);
    b.identity = "456";
    assert(recover(b, reader));

    // A missing acknowledgement, failed config restoration or remaining surface is never declared success.
    assert(save(b));
    simulated.uuidPayload = simulated.transportUuidPayload = aaPayload();
    failUuid = true;
    assert(!recover(b, reader) && access(journal, F_OK) == 0);
    failUuid = false;
    configuration = 1;
    failConfig = true;
    assert(!recover(b, reader) && access(journal, F_OK) == 0);
    failConfig = false;
    videoGone = false;
    assert(!recover(b, reader) && access(journal, F_OK) == 0);
    videoGone = true;
    assert(recover(b, reader));
    // A BMW connection appearing on the original UUID must never have its interface changed live.
    assert(save(b));
    simulated.connected = true;
    configuration = 1;
    unsigned configsBefore = configWrites, disconnectsBefore = disconnects;
    assert(!recover(b, reader) && configWrites == configsBefore && disconnects == disconnectsBefore);
    assert(access(journal, F_OK) == 0);
    simulated.connected = false;
    assert(recover(b, reader));
    assert(simulated.uuidPayload == original && simulated.transportUuidPayload == original);

    // A phone that connects again right after each disconnection, while Android Auto is still registered: the slot is
    // disconnected again until it is caught free, then the original UUID goes back.
    assert(save(b));
    simulated.uuidPayload = simulated.transportUuidPayload = aaPayload();
    simulated.connected = true;
    simulated.state = 2;
    simulated.transportState = 1;
    reconnects = 2;
    const unsigned disconnectsBeforeRace = disconnects;
    assert(recover(b, reader) && reconnects == 0 && disconnects == disconnectsBeforeRace + 3);
    assert(simulated.uuidPayload == original && access(journal, F_OK) != 0);
    assert(chdir(cwd) == 0 && rmdir(dir) == 0);
}
// The whole cycle on slot 5, with slot 0 holding BMW Apps and My BMW connected to it. A read of slot 5's interface
// would answer slot 0's: it is saved as its start value 0 and written back at every restore, never read.
static void slot5Cases(const std::vector<uint8_t>& bmw, const std::vector<uint8_t>& generic) {
    uuidWrites = configWrites = disconnects = 0;
    testSlot = 5;
    spare = evo::SppSlotSnapshot();
    spare.state = 2;
    spare.transportState = 1;
    spare.connected = true;
    spare.uuidPayload = spare.transportUuidPayload = bmw;
    spareReadable = true;
    spareConfiguration = 0;  // slot 0's interface: what a read of slot 5 answers
    configuration = 1;       // slot 5's own, left at 1 by an earlier run
    simulated = evo::SppSlotSnapshot();
    simulated.state = 1;
    simulated.uuidPayload = simulated.transportUuidPayload = generic;
    char cwd[4096];
    assert(getcwd(cwd, sizeof(cwd)));
    char dir[] = "/tmp/entry-aa-slot5-test-XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    evo::SppSnapshotReader reader;
    Baseline b;
    assert(preflight(reader, b) && b.instance == 5 && b.interface == 0 && b.uuid == generic);
    assert(uuidWrites + configWrites + disconnects == 0);
    // Android Auto registered and connected on slot 5: our link closed, the generic pair and the interface back.
    assert(save(b));
    simulated.uuidPayload = simulated.transportUuidPayload = aaPayload();
    simulated.state = 2;
    simulated.transportState = 1;
    simulated.connected = true;
    assert(recover(b, reader));
    assert(disconnects == 1 && uuidWrites == 1 && configWrites == 1 && configuration == 0);
    assert(simulated.uuidPayload == generic && access(journal, F_OK) != 0);
    // A start that stopped before registering: the interface is written back all the same.
    assert(save(b));
    configuration = 1;
    assert(recover(b, reader) && configWrites == 2 && configuration == 0 && uuidWrites == 1);
    // An unconfirmed write keeps the journal.
    assert(save(b));
    failConfig = true;
    assert(!recover(b, reader) && access(journal, F_OK) == 0);
    failConfig = false;
    // Someone else connected on the generic pair: postponed, nothing written.
    simulated.state = 2;
    simulated.connected = true;
    const unsigned before = configWrites;
    assert(!recover(b, reader) && configWrites == before && access(journal, F_OK) == 0);
    simulated.state = 1;
    simulated.transportState = 0;
    simulated.connected = false;
    assert(recover(b, reader) && access(journal, F_OK) != 0);
    assert(spare.uuidPayload == bmw && spare.connected && spareConfiguration == 0);  // slot 0 never touched
    spareReadable = false;
    assert(chdir(cwd) == 0 && rmdir(dir) == 0);
}
// Which slot a start takes: 5 while it is free or only held on its generic pair, 0 where 5 is not available, none
// while 5 is in use.
static void slotCases(const std::vector<uint8_t>& bmw, const std::vector<uint8_t>& generic) {
    const std::vector<uint8_t> aa = aaPayload();
    evo::SppSlotSnapshot s;
    assert(evo::spareSlotOffer(false, s, aa) == evo::kSlotAbsent);  // unreadable
    s.uuidPayload = s.transportUuidPayload = generic;
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotAbsent);  // state 0: not started on this car
    s.state = 1;
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotFree);
    s.transportState = 4;
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotAbsent);  // started otherwise than slot 0 is
    s.transportState = 0;
    s.connected = true;  // a device on the generic pair: its link is dropped, then the slot taken
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotHeld);
    s.connected = false;
    s.state = 2;
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotHeld);
    s.uuidPayload = s.transportUuidPayload = bmw;  // connected to someone else's pair: left alone
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotBusy);
    s.uuidPayload = generic;  // copies that disagree
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotBusy);
    s.uuidPayload = s.transportUuidPayload = aa;  // our own link: the restore's business
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotBusy);
    s.uuidPayload = s.transportUuidPayload = generic;
    s.state = 1;
    s.uuidPayload = s.transportUuidPayload = aa;  // ours already: never a second Android Auto record on slot 0
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotBusy);
    s.transportUuidPayload = generic;  // half of a registration
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotBusy);
    s.uuidPayload = s.transportUuidPayload = bmw;  // someone else's UUID
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotAbsent);
    s.uuidPayload = generic;  // copies that disagree
    assert(evo::spareSlotOffer(true, s, aa) == evo::kSlotAbsent);
    assert(evo::aaSlotAllowed(0) && evo::aaSlotAllowed(5) && !evo::aaSlotAllowed(1) && !evo::aaSlotAllowed(3));

    char cwd[4096];
    assert(getcwd(cwd, sizeof(cwd)));
    char dir[] = "/tmp/entry-aa-slot-test-XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    evo::SppSnapshotReader reader;
    Baseline checked;
    const unsigned writes = uuidWrites + configWrites + disconnects;
    // Slot 5 free, slot 0 idle with the BMW Apps pair: 5, and slot 0 is not even needed.
    testSlot = 5;
    simulated = evo::SppSlotSnapshot();
    simulated.state = 1;
    simulated.uuidPayload = simulated.transportUuidPayload = generic;
    configuration = 0;
    spare = evo::SppSlotSnapshot();
    spare.state = 1;
    spare.uuidPayload = spare.transportUuidPayload = bmw;
    spareReadable = true;
    assert(preflight(reader, checked) && checked.instance == 5 && checked.uuid == generic);
    // Slot 5 still holding Android Auto: refused, although slot 0 is idle.
    simulated.uuidPayload = simulated.transportUuidPayload = aa;
    assert(!preflight(reader, checked));
    // Slot 5 not started: slot 0, as before.
    testSlot = 0;
    simulated = spare;
    spare = evo::SppSlotSnapshot();
    spare.uuidPayload = spare.transportUuidPayload = generic;
    assert(preflight(reader, checked) && checked.instance == 0 && checked.uuid == bmw);
    // Slot 5 holding another UUID: left to its owner, slot 0.
    spare.state = 1;
    spare.uuidPayload = spare.transportUuidPayload = bmw;
    assert(preflight(reader, checked) && checked.instance == 0);
    assert(uuidWrites + configWrites + disconnects == writes);  // a preflight only reads
    // Slot 5 held by a device on its generic pair (e.g. phone within seconds of Stop): that link is dropped, and the
    // slot taken once idle. Nothing else is written.
    const unsigned savedSlot = testSlot;
    const evo::SppSlotSnapshot savedSimulated = simulated, savedSpare = spare;
    testSlot = 5;
    simulated = evo::SppSlotSnapshot();
    simulated.state = 2;
    simulated.transportState = 1;
    simulated.connected = true;
    simulated.uuidPayload = simulated.transportUuidPayload = generic;
    spare = savedSimulated;  // slot 0, idle with the BMW Apps pair
    const evo::SppSlotSnapshot held = simulated;
    const unsigned drops = disconnects;
    assert(preflight(reader, checked) && checked.instance == 5 && checked.uuid == generic && simulated.idle());
    assert(disconnects == drops + 1 && uuidWrites + configWrites + disconnects == writes + 1);
    // The stack refuses the drop request: start refused, tried again later.
    simulated = held;
    refuseDisconnect = true;
    assert(!preflight(reader, checked) && disconnects == drops + 1 && !simulated.idle());
    refuseDisconnect = false;
    // Connected to another pair: someone else's link, left alone.
    simulated.uuidPayload = simulated.transportUuidPayload = bmw;
    assert(!preflight(reader, checked) && disconnects == drops + 1);
    testSlot = savedSlot;
    simulated = savedSimulated;
    spare = savedSpare;
    // The journal takes slot 5 and slot 0, nothing else. One written for slot 0 by an earlier version still loads.
    Baseline b;
    b.pid = 123;
    b.identity = "456";
    b.instance = 5;
    b.interface = 0;
    b.uuid = generic;
    Baseline loaded;
    assert(save(b) && load(loaded) && loaded.instance == 5 && loaded.uuid == generic);
    assert(unlink(journal) == 0);
    const char older[] = "ENTRY_AA_TRIAL_V1\n123 456 0 0 011101011101\n";
    int fd = open(journal, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, older, sizeof(older) - 1) == static_cast<ssize_t>(sizeof(older) - 1) && close(fd) == 0);
    assert(load(loaded) && loaded.instance == 0);
    assert(unlink(journal) == 0);
    const char bad[] = "ENTRY_AA_TRIAL_V1\n123 456 3 0 011101011101\n";
    fd = open(journal, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, bad, sizeof(bad) - 1) == static_cast<ssize_t>(sizeof(bad) - 1) && close(fd) == 0);
    assert(!load(loaded));
    assert(unlink(journal) == 0);
    spareReadable = false;
    assert(chdir(cwd) == 0 && rmdir(dir) == 0);
}
static void advertisementCases() {
    evo::TrialAdvertisementSchedule schedule;
    assert(!schedule.due(0) && !schedule.due(14999) && schedule.due(15000));
    assert(!schedule.due(15001) && !schedule.due(44999) && schedule.due(45000));
    assert(!schedule.due(89999) && schedule.due(90000) && !schedule.due(180000));
    evo::SppSnapshotReader reader;
    evo::AlpsSppLink bt;
    testSlot = started = evo::kAaSlot;  // the slot the service's link was started on
    simulated = evo::SppSlotSnapshot();
    simulated.state = 1;
    simulated.uuidPayload = simulated.transportUuidPayload = evo::trialAaPair();
    const unsigned slot = evo::kAaSlot;
    unsigned before = uuidWrites;
    assert(evo::refreshTrialAdvertisement(bt, reader, slot) && uuidWrites == before + 1);
    assert(simulated.uuidPayload == aaPayload() && simulated.transportUuidPayload == aaPayload());
    before = uuidWrites;
    liveLink = true;
    assert(evo::refreshTrialAdvertisement(bt, reader, slot));
    liveLink = false;
    simulated.connected = true;
    assert(evo::refreshTrialAdvertisement(bt, reader, slot));
    simulated.connected = false;
    simulated.transportState = 1;
    assert(evo::refreshTrialAdvertisement(bt, reader, slot));
    simulated.transportState = 0;
    failRead = true;
    assert(evo::refreshTrialAdvertisement(bt, reader, slot));
    failRead = false;
    simulated.uuidPayload[1] ^= 1;
    simulated.transportUuidPayload = simulated.uuidPayload;
    assert(!evo::refreshTrialAdvertisement(bt, reader, slot) && uuidWrites == before);
    simulated.uuidPayload = simulated.transportUuidPayload = aaPayload();
    failUuid = true;
    assert(!evo::refreshTrialAdvertisement(bt, reader, slot));
    failUuid = false;
}
int main() {
    const uint8_t generic[] = {1, 0x11, 1, 1, 0x11, 1};
    const std::vector<uint8_t> genericPair(generic, generic + 6);
    uint8_t init[16], recv[16];
    assert(evo::parseUuid128("00000000-deca-fade-deca-deafdecacaff", init));
    assert(evo::parseUuid128("00000000-deca-fade-deca-deafdecacafe", recv));
    const std::vector<uint8_t> bmw = evo::buildSetUuidPayload(init, recv);
    std::ifstream fixture("tests/fixtures/spp-bmw-uuids.txt");
    std::string observed;
    assert((fixture >> observed) && observed == hex(bmw));
    assert(bmw.size() == 34 && bmw[16] == 0xff && bmw[33] == 0xfe);
    evo::SppSlotSnapshot slot;
    slot.state = 1;
    slot.uuidPayload = slot.transportUuidPayload = bmw;
    assert(evo::trialSnapshotMatchesBaseline(slot, observed));
    assert(!evo::trialSnapshotMatchesBaseline(slot, ""));
    assert(!evo::trialSnapshotMatchesBaseline(slot, hex(genericPair)));
    slot.connected = true;
    assert(!evo::trialSnapshotMatchesBaseline(slot, observed));
    slot.connected = false;
    slot.state = 2;
    assert(!evo::trialSnapshotMatchesBaseline(slot, observed));
    slot.state = 1;
    slot.transportState = 1;
    assert(!evo::trialSnapshotMatchesBaseline(slot, observed));
    slot.transportState = 0;
    slot.transportUuidPayload = genericPair;
    assert(!evo::trialSnapshotMatchesBaseline(slot, observed));
    slot.uuidPayload = genericPair;
    assert(!evo::trialSnapshotMatchesBaseline(slot, observed));
    slot.uuidPayload = slot.transportUuidPayload = aaPayload();
    assert(!evo::trialSnapshotMatchesBaseline(slot, hex(aaPayload())));
    recoveryCases(genericPair);
    recoveryCases(bmw);
    slot5Cases(bmw, genericPair);
    slotCases(bmw, genericPair);
    advertisementCases();
    puts(
        "PASS supervisor: actual BMW and generic preflight, exact child snapshot, saved pairs reloaded/restored, "
        "partial failures and busy/third-party refusals, slot 5 with slot 0 left to BMW Apps");
}
