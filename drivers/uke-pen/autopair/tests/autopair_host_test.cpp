/* SPDX-License-Identifier: MIT */
/*
 * Host test for the portable Focus Pen auto-pair policy core.
 *
 * Build (x64, no WinRT):
 *   cl /nologo /std:c++17 /W4 /WX /O2 /MT autopair_host_test.cpp
 *      ..\portable\autopair_core.cpp /Fe:autopair_host_test.exe
 *
 * Success line (consumed by build.py):
 *   UkePenAutoPair_HOST_TEST=PASS (<n> assertions)
 */
#include "../portable/autopair_core.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

using namespace ukepen::autopair;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(expr)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(expr)) {                                                       \
            ++g_failures;                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);      \
        }                                                                    \
    } while (0)

#define CHECK_EQ_INT(actual, expected)                                       \
    do {                                                                     \
        const long long checkActual = static_cast<long long>(actual);        \
        const long long checkExpected = static_cast<long long>(expected);    \
        ++g_checks;                                                          \
        if (checkActual != checkExpected) {                                  \
            ++g_failures;                                                    \
            std::printf("FAIL %s:%d: %s=%lld expected %lld\n", __FILE__,     \
                        __LINE__, #actual, checkActual, checkExpected);      \
        }                                                                    \
    } while (0)

#define CHECK_EQ_STR(actual, expected)                                       \
    do {                                                                     \
        const std::string checkActual = (actual);                            \
        const std::string checkExpected = (expected);                        \
        ++g_checks;                                                          \
        if (checkActual != checkExpected) {                                  \
            ++g_failures;                                                    \
            std::printf("FAIL %s:%d: %s=\"%s\" expected \"%s\"\n", __FILE__, \
                        __LINE__, #actual, checkActual.c_str(),              \
                        checkExpected.c_str());                              \
        }                                                                    \
    } while (0)

#define CHECK_KIND(actual, expected)                                         \
    do {                                                                     \
        ++g_checks;                                                          \
        if ((actual) != (expected)) {                                        \
            ++g_failures;                                                    \
            std::printf("FAIL %s:%d: match kind %d expected %d\n", __FILE__, \
                        __LINE__, static_cast<int>(actual),                  \
                        static_cast<int>(expected));                         \
        }                                                                    \
    } while (0)

namespace {

constexpr std::uint64_t kPenAddress = 0x7061EEDD5032ULL;
constexpr std::uint64_t kRotatedAddress = 0x7061EEDD5199ULL;
constexpr std::uint64_t kOtherAddress = 0x112233445566ULL;

CoreConfig MakeConfig(std::uint32_t maxAttempts = 5,
                      std::uint32_t initialDelayMs = 1000,
                      std::uint32_t maxDelayMs = 30000,
                      std::uint32_t cooldownMs = 60000) {
    CoreConfig config;
    config.identity.name = kDefaultPenName;
    config.identity.address = kPenAddress;
    config.retry.maxAttempts = maxAttempts;
    config.retry.initialDelayMs = initialDelayMs;
    config.retry.maxDelayMs = maxDelayMs;
    config.retry.cooldownMs = cooldownMs;
    config.dedupeWindowMs = 1500;
    config.probeTimeoutMs = 15000;
    config.pairedRecheckMs = 300000;
    config.verifyTimeoutMs = 15000;
    config.unusableRecheckMs = 60000;
    return config;
}

Advertisement MakeAd(const char* name, std::uint64_t address,
                      std::int64_t timestampMs, bool hidService = true,
                      bool batteryService = false,
                      bool xiaomiManufacturer = false) {
    Advertisement ad;
    ad.localName = name == nullptr ? std::string() : std::string(name);
    ad.address = address;
    ad.rssi = -42;
    ad.timestampMs = timestampMs;
    ad.hasHidService = hidService;
    ad.hasBatteryService = batteryService;
    ad.hasXiaomiManufacturerData = xiaomiManufacturer;
    return ad;
}

Advertisement PenAd(std::int64_t timestampMs) {
    return MakeAd(kDefaultPenName, kPenAddress, timestampMs);
}

MatchResult MatchOf(const PenIdentity& identity, const char* name,
                    const char* addressText, bool hidService = true,
                    bool batteryService = false,
                    bool xiaomiManufacturer = false) {
    Advertisement ad;
    ad.localName = name == nullptr ? std::string() : std::string(name);
    if (!ParseBluetoothAddress(addressText, &ad.address)) {
        ad.address = 0;
    }
    ad.hasHidService = hidService;
    ad.hasBatteryService = batteryService;
    ad.hasXiaomiManufacturerData = xiaomiManufacturer;
    return MatchAdvertisement(identity, ad);
}

PenIdentity DefaultIdentity() {
    PenIdentity identity;
    identity.address = kPenAddress;
    return identity;
}

Presence MakePresence(std::uint64_t address, std::int64_t timestampMs,
                      bool resolved = true, bool trustedAttach = false,
                      bool attachReported = false, bool attached = false) {
    Presence presence;
    presence.address = address;
    presence.timestampMs = timestampMs;
    presence.addressResolved = resolved;
    presence.trustedAttach = trustedAttach;
    presence.attachReported = attachReported;
    presence.attached = attached;
    return presence;
}

/* Drive a first sighting through probe + pair to the Pairing phase. */
Decision BeginFirstPair(AutoPairCore* core, std::int64_t sightingMs,
                        std::int64_t pairResultMs) {
    Decision d = core->OnAdvertisement(PenAd(sightingMs));
    if (d.action != Action::ProbePairingState) return d;
    return core->OnPairingState(false, pairResultMs);
}

/* Pair + HID verification success. */
void CompleteSuccessfulPair(AutoPairCore* core, std::int64_t pairResultMs,
                            std::int64_t verifyMs) {
    Decision d = core->OnPairResult(true, true, pairResultMs);
    (void)d;
    d = core->OnHidVerification(true, verifyMs);
    (void)d;
}

void TestPairedSightingDoesNotStartAnotherPair() {
    CoreConfig config;
    config.identity = DefaultIdentity();
    AutoPairCore core(config);
    CHECK(BeginFirstPair(&core, 100, 110).action == Action::Pair);
    CompleteSuccessfulPair(&core, 120, 130);
    CHECK(core.phase() == Phase::Paired);
    CHECK(core.OnAdvertisement(PenAd(140)).action != Action::Pair);
    CHECK(core.OnAdvertisement(PenAd(150)).action != Action::Pair);
}

void TestAddressParsing() {
    std::uint64_t value = 0;

    CHECK(ParseBluetoothAddress("70:61:EE:DD:50:32", &value));
    CHECK_EQ_INT(value, kPenAddress);
    CHECK(ParseBluetoothAddress("70:61:ee:dd:50:32", &value));
    CHECK_EQ_INT(value, kPenAddress);
    CHECK(ParseBluetoothAddress("70-61-EE-DD-50-32", &value));
    CHECK_EQ_INT(value, kPenAddress);
    CHECK(ParseBluetoothAddress("7061EEDD5032", &value));
    CHECK_EQ_INT(value, kPenAddress);
    CHECK(ParseBluetoothAddress("000000000001", &value));
    CHECK_EQ_INT(value, 1);
    CHECK(ParseBluetoothAddress("FF:FF:FF:FF:FF:FF", &value));
    CHECK_EQ_INT(value, 0xFFFFFFFFFFFFULL);

    CHECK(!ParseBluetoothAddress("", &value));
    CHECK(!ParseBluetoothAddress("70:61:EE:DD:50", &value));
    CHECK(!ParseBluetoothAddress("70:61:EE:DD:50:32:99", &value));
    CHECK(!ParseBluetoothAddress("70:61:EE:DD:50:3G", &value));
    CHECK(!ParseBluetoothAddress("70::61:EE:DD:50:32", &value));
    CHECK(!ParseBluetoothAddress(":70:61:EE:DD:50:32", &value));
    CHECK(!ParseBluetoothAddress("70:61:EE:DD:50:32:", &value));
    CHECK(!ParseBluetoothAddress("70:61:EE:DD:50-32", &value));
    CHECK(!ParseBluetoothAddress("0x7061EEDD5032", &value));
    CHECK(!ParseBluetoothAddress("70 61 EE DD 50 32", &value));
    CHECK(!ParseBluetoothAddress("GG:61:EE:DD:50:32", &value));
    CHECK(!ParseBluetoothAddress("70:61:EE:DD:50", nullptr));

    CHECK_EQ_STR(FormatBluetoothAddress(kPenAddress), "70:61:EE:DD:50:32");
    CHECK_EQ_STR(FormatBluetoothAddress(0), "00:00:00:00:00:00");
    CHECK_EQ_STR(FormatBluetoothAddress(0xFFFFFFFFFFFFULL),
                 "FF:FF:FF:FF:FF:FF");
    CHECK_EQ_STR(FormatBluetoothAddress(1), "00:00:00:00:00:01");

    CHECK(ParseBluetoothAddress(FormatBluetoothAddress(kRotatedAddress),
                                &value));
    CHECK_EQ_INT(value, kRotatedAddress);
}

void TestNameNormalization() {
    CHECK_EQ_STR(NormalizeName("Xiaomi Focus Pen"), "Xiaomi Focus Pen");
    CHECK_EQ_STR(NormalizeName("  Xiaomi   Focus\tPen \r\n"),
                 "Xiaomi Focus Pen");
    CHECK_EQ_STR(NormalizeName("\t Xiaomi Focus Pen \t"), "Xiaomi Focus Pen");
    CHECK_EQ_STR(NormalizeName(std::string_view("Xiaomi\0Focus Pen", 16)),
                 "Xiaomi Focus Pen");
    CHECK_EQ_STR(NormalizeName("   "), "");
    CHECK_EQ_STR(NormalizeName(""), "");

    CHECK(EqualsCaseInsensitiveAscii("XIAOMI FOCUS PEN",
                                     "xiaomi focus pen"));
    CHECK(EqualsCaseInsensitiveAscii("Xiaomi Focus Pen", "Xiaomi Focus Pen"));
    CHECK(EqualsCaseInsensitiveAscii("", ""));
    CHECK(!EqualsCaseInsensitiveAscii("Xiaomi Focus Pen",
                                      "Xiaomi Focus Pen "));
    CHECK(!EqualsCaseInsensitiveAscii("Xiaomi Focus Pen", "Xiaomi Focus"));
}

void TestAdvertisementMatchingEvidence() {
    const PenIdentity id = DefaultIdentity();

    MatchResult match = MatchOf(id, "Xiaomi Focus Pen", "70:61:EE:DD:50:32");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Name);
    CHECK(!match.rotated);

    match = MatchOf(id, "xiaomi focus pen", "70:61:EE:DD:50:32", false, true);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Name);

    match = MatchOf(id, "  Xiaomi   Focus Pen\r\n", "70:61:EE:DD:50:32",
                    false, false, true);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Name);

    /* Name alone is spoofable: rejected unless the harness allows it. */
    match = MatchOf(id, "Xiaomi Focus Pen", "70:61:EE:DD:50:32", false, false,
                    false);
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::NameUnverified);

    PenIdentity nameOnly = id;
    nameOnly.allowNameOnlyMatch = true;
    match = MatchOf(nameOnly, "Xiaomi Focus Pen", "70:61:EE:DD:51:99", false,
                    false, false);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::NameOnly);
    CHECK(!match.rotated);

    match = MatchOf(id, "Xiaomi Focus Pen", "70:61:EE:DD:51:99");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::NameRotatedAddress);
    CHECK(match.rotated);

    PenIdentity noAddress = id;
    noAddress.address = 0;
    match = MatchOf(noAddress, "Xiaomi Focus Pen", "70:61:EE:DD:51:99");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Name);
    CHECK(!match.rotated);

    match = MatchOf(id, "", "70:61:EE:DD:50:32");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Address);
    CHECK(!match.rotated);

    /* Address-only advertisement without services is rejected by default. */
    match = MatchOf(id, "", "70:61:EE:DD:50:32", false, false, false);
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AddressUnverified);

    PenIdentity addressOnly = id;
    addressOnly.allowAddressOnlyMatch = true;
    match = MatchOf(addressOnly, "", "70:61:EE:DD:50:32", false, false, false);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AddressOnly);

    /* A direct Windows device resolve for the configured address is enough. */
    Advertisement resolved;
    resolved.address = kPenAddress;
    resolved.timestampMs = 100;
    resolved.fromDeviceResolve = true;
    match = MatchAdvertisement(id, resolved);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AddressResolved);

    /* Trusted charger attach (hall + PEN_MAC) is the strongest evidence. */
    Advertisement attached = resolved;
    attached.trustedAttach = true;
    match = MatchAdvertisement(id, attached);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AttachAddress);

    Advertisement attachedWrong = attached;
    attachedWrong.address = kOtherAddress;
    match = MatchAdvertisement(id, attachedWrong);
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AddressUnverified);

    match = MatchOf(id, "Xiaomi Sound Speaker", "70:61:EE:DD:50:32");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Address);

    /* Secondary default pen identity ("Xiaomi Focus Pen Pro") matches natively. */
    match = MatchOf(id, "Xiaomi Focus Pen Pro", "70:61:EE:DD:50:32");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Name);

    match = MatchOf(id, "Galaxy Buds", "11:22:33:44:55:66");
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::None);
    CHECK(!match.rotated);

    match = MatchOf(id, "", "11:22:33:44:55:66");
    CHECK(!match.acceptable);

    match = MatchOf(id, "Xiaomi Focus", "11:22:33:44:55:66");
    CHECK(!match.acceptable);

    match = MatchOf(id, "Xiaomi Focus Pen 2", "11:22:33:44:55:66");
    CHECK(!match.acceptable);

    /* Focus Pen Pro (P81c) with 0xFEF5 Xiaomi pen service UUID matches even at another address. */
    Advertisement proFef5{};
    proFef5.localName = "Xiaomi Focus Pen Pro";
    proFef5.address = kOtherAddress;
    proFef5.hasXiaomiPenService = true;
    match = MatchAdvertisement(id, proFef5);
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::NameRotatedAddress);
    CHECK(match.rotated);

    match = MatchOf(id, "Xiaomi Focus Pen", "00:00:00:00:00:00");
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::None);

    match = MatchOf(id, "", "00:00:00:00:00:00");
    CHECK(!match.acceptable);

    PenIdentity noName = id;
    noName.name.clear();
    match = MatchOf(noName, "Xiaomi Focus Pen", "70:61:EE:DD:51:99");
    CHECK(!match.acceptable);
    match = MatchOf(noName, "", "70:61:EE:DD:50:32");
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::Address);

    PenIdentity empty;
    empty.name.clear();
    match = MatchOf(empty, "Xiaomi Focus Pen", "70:61:EE:DD:50:32");
    CHECK(!match.acceptable);
}

void TestPresenceMatching() {
    const PenIdentity id = DefaultIdentity();

    MatchResult match = MatchPresence(id, MakePresence(kPenAddress, 100));
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AddressResolved);

    match = MatchPresence(id, MakePresence(kOtherAddress, 100));
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::None);

    match = MatchPresence(id, MakePresence(kPenAddress, 100, true, true));
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AttachAddress);

    /* Charger reports the pen detached: presence must not trigger pairing. */
    match = MatchPresence(id, MakePresence(kPenAddress, 100, true, false, true,
                                           false));
    CHECK(!match.acceptable);
    CHECK_KIND(match.kind, MatchKind::None);

    /* Charger reports attached but without a usable PEN_MAC: resolve only. */
    match = MatchPresence(id, MakePresence(kPenAddress, 100, true, false, true,
                                           true));
    CHECK(match.acceptable);
    CHECK_KIND(match.kind, MatchKind::AddressResolved);

    match = MatchPresence(id, MakePresence(kPenAddress, 100, false, false,
                                           false, false));
    CHECK(!match.acceptable);

    PenIdentity noAddress = id;
    noAddress.address = 0;
    match = MatchPresence(noAddress, MakePresence(kPenAddress, 100));
    CHECK(!match.acceptable);

    match = MatchPresence(id, MakePresence(0, 100));
    CHECK(!match.acceptable);
}

void TestInitialSightingAndPairFlow() {
    AutoPairCore core(MakeConfig());
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.attempts(), 0);
    CHECK_EQ_INT(core.counters().advertisements, 0);

    Decision d = core.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);
    CHECK_KIND(d.match, MatchKind::Name);
    CHECK(d.accepted);
    CHECK(d.firstSighting);
    CHECK(!d.rotatedAddress);
    CHECK_EQ_INT(d.attempt, 1);
    CHECK(core.phase() == Phase::Probing);
    CHECK_EQ_INT(core.counters().probes, 1);
    CHECK_EQ_INT(core.counters().matched, 1);
    CHECK_EQ_INT(core.counters().pairRequests, 0);

    d = core.OnAdvertisement(PenAd(1100));
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Probing);
    CHECK_EQ_INT(core.counters().probes, 1);
    CHECK_EQ_INT(core.counters().advertisements, 2);

    d = core.OnPairingState(false, 1200);
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 1);
    CHECK(core.phase() == Phase::Pairing);
    CHECK_EQ_INT(core.counters().pairRequests, 1);
    CHECK_EQ_INT(core.attempts(), 1);

    d = core.OnAdvertisement(PenAd(1300));
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Pairing);
    CHECK_EQ_INT(core.counters().pairRequests, 1);

    d = core.OnPairResult(false, true, 1500);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::WaitingRetry);
    CHECK_EQ_INT(core.attempts(), 1);
    CHECK_EQ_INT(core.counters().pairFailures, 1);
    CHECK_EQ_INT(core.nextRetryAtMs(), 2500);

    d = core.OnAdvertisement(PenAd(2000));
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(d.retryDueInMs, 500);
    CHECK_KIND(d.match, MatchKind::Name);

    d = core.OnAdvertisement(PenAd(2499));
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(d.retryDueInMs, 1);

    d = core.OnAdvertisement(PenAd(2500));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 2);
    CHECK_EQ_INT(core.counters().pairRequests, 2);

    d = core.OnPairResult(false, true, 2600);
    CHECK(core.phase() == Phase::WaitingRetry);
    CHECK_EQ_INT(core.nextRetryAtMs(), 4600);

    d = core.OnAdvertisement(PenAd(4600));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 3);
    d = core.OnPairResult(false, true, 4700);
    CHECK_EQ_INT(core.nextRetryAtMs(), 8700);

    d = core.OnAdvertisement(PenAd(8700));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 4);
    d = core.OnPairResult(false, true, 8800);
    CHECK_EQ_INT(core.nextRetryAtMs(), 16800);

    d = core.OnAdvertisement(PenAd(16800));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 5);
    d = core.OnPairResult(false, true, 16900);
    CHECK(core.phase() == Phase::Exhausted);
    CHECK_EQ_INT(core.counters().pairFailures, 5);
    CHECK_EQ_INT(core.counters().exhaustions, 1);
    CHECK_EQ_INT(core.nextRetryAtMs(), 76900);

    d = core.OnAdvertisement(PenAd(70000));
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(d.retryDueInMs, 6900);

    d = core.OnAdvertisement(PenAd(76900));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(d.firstSighting);
    CHECK_EQ_INT(core.attempts(), 0);
    CHECK_EQ_INT(core.counters().probes, 2);

    d = core.OnPairingState(false, 77000);
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 1);
    CHECK_EQ_INT(core.counters().pairRequests, 6);

    d = core.OnPairResult(true, true, 78000);
    CHECK(d.action == Action::VerifyHid);
    CHECK(core.phase() == Phase::Verifying);
    CHECK_EQ_INT(core.counters().pairBonds, 1);
    CHECK_EQ_INT(core.counters().pairSuccesses, 0);

    d = core.OnHidVerification(true, 78100);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Paired);
    CHECK_EQ_INT(core.counters().pairSuccesses, 1);
    CHECK_EQ_INT(core.counters().hidVerifications, 1);
    CHECK_EQ_INT(core.attempts(), 0);
    CHECK_EQ_INT(core.nextRetryAtMs(), 378100);

    d = core.OnAdvertisement(PenAd(100000));
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Paired);
}

void TestAlreadyPairedAndRecheck() {
    AutoPairCore core(MakeConfig());

    Decision d = core.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);

    d = core.OnPairingState(true, 1100, true);
    CHECK(d.action == Action::VerifyHid);
    CHECK(core.phase() == Phase::Verifying);
    CHECK_EQ_INT(core.counters().alreadyPaired, 1);
    CHECK_EQ_INT(core.counters().pairRequests, 0);

    d = core.OnHidVerification(true, 1200);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Paired);
    CHECK_EQ_INT(core.counters().alreadyPaired, 1);
    CHECK_EQ_INT(core.counters().pairSuccesses, 0);
    CHECK_EQ_INT(core.nextRetryAtMs(), 301200);

    d = core.OnAdvertisement(PenAd(100000));
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Paired);

    d = core.OnAdvertisement(PenAd(301200));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(!d.firstSighting);
    CHECK_EQ_INT(core.counters().probes, 2);

    d = core.OnPairingState(true, 301300, true);
    CHECK(d.action == Action::VerifyHid);
    d = core.OnHidVerification(true, 301400);
    CHECK(core.phase() == Phase::Paired);
    CHECK_EQ_INT(core.counters().alreadyPaired, 1);
    CHECK_EQ_INT(core.nextRetryAtMs(), 601400);

    d = core.OnAdvertisement(PenAd(601400));
    CHECK(d.action == Action::ProbePairingState);

    d = core.OnPairingState(false, 601500);
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 1);
    CHECK_EQ_INT(core.counters().pairRequests, 1);

    d = core.OnPairResult(true, true, 602000);
    CHECK(d.action == Action::VerifyHid);
    d = core.OnHidVerification(true, 602100);
    CHECK(core.phase() == Phase::Paired);
    CHECK_EQ_INT(core.counters().pairSuccesses, 1);
    CHECK_EQ_INT(core.nextRetryAtMs(), 902100);
}

void TestRetainedBonds() {
    for (bool protectedBond : {false, true}) {
        for (bool hasHid : {false, true}) {
            AutoPairCore core(MakeConfig());
            CHECK(core.OnAdvertisement(PenAd(1000)).action == Action::ProbePairingState);
            CHECK(core.OnPairingState(false, 1010).action == Action::Pair);
            CHECK(core.OnPairResult(true, protectedBond, 1020).action == Action::VerifyHid);
            Decision result = core.OnHidVerification(hasHid, 1030);
            CHECK(result.action == Action::None);
            CHECK(result.degraded == !(hasHid && protectedBond));
            CHECK(core.phase() == Phase::Paired);
            CHECK_EQ_INT(core.counters().pairSuccesses, hasHid && protectedBond ? 1 : 0);
            CHECK_EQ_INT(core.counters().pairBonds, 1);
            CHECK_EQ_INT(core.counters().protectionFailures, protectedBond ? 0 : 1);
            CHECK(core.OnAdvertisement(PenAd(1040)).action == Action::None);
            CHECK_EQ_INT(core.counters().pairRequests, 1);
        }
    }
}

void TestProbeFailureAndTimeout() {
    AutoPairCore core(MakeConfig());

    Decision d = core.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);

    d = core.OnProbeFailed(1100);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.counters().probeFailures, 1);
    CHECK_EQ_INT(core.counters().probes, 1);

    d = core.OnAdvertisement(PenAd(2000));
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.counters().probes, 1);

    d = core.OnAdvertisement(PenAd(2600));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(d.firstSighting);
    CHECK_EQ_INT(core.counters().probes, 2);

    d = core.OnProbeFailed(2700);
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.counters().probeFailures, 2);

    /* OnProbeFailed outside Probing is ignored. */
    d = core.OnProbeFailed(4000);
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(core.counters().probeFailures, 2);

    AutoPairCore timeoutCore(MakeConfig());
    d = timeoutCore.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);
    d = timeoutCore.OnAdvertisement(PenAd(15999));
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(timeoutCore.counters().probes, 1);
    d = timeoutCore.OnAdvertisement(PenAd(16000));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(!d.firstSighting);
    CHECK_EQ_INT(timeoutCore.counters().probes, 2);
}

void TestEvidenceRejectionAndCounters() {
    AutoPairCore core(MakeConfig());

    Decision d = core.OnAdvertisement(
        MakeAd(kDefaultPenName, kPenAddress, 1000, false, false, false));
    CHECK(d.action == Action::None);
    CHECK(!d.accepted);
    CHECK_KIND(d.match, MatchKind::NameUnverified);
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.counters().ignored, 1);
    CHECK_EQ_INT(core.counters().rejectedEvidence, 1);
    CHECK_EQ_INT(core.counters().matched, 0);
    CHECK_EQ_INT(core.counters().probes, 0);

    /* Address-only advertisement is also rejected without evidence. */
    d = core.OnAdvertisement(MakeAd("", kPenAddress, 2000, false, false,
                                    false));
    CHECK(d.action == Action::None);
    CHECK(!d.accepted);
    CHECK_KIND(d.match, MatchKind::AddressUnverified);
    CHECK_EQ_INT(core.counters().rejectedEvidence, 2);

    /* Name-only harness flag lets it through. */
    CoreConfig config = MakeConfig();
    config.identity.allowNameOnlyMatch = true;
    AutoPairCore harness(config);
    d = harness.OnAdvertisement(
        MakeAd(kDefaultPenName, kPenAddress, 1000, false, false, false));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(d.accepted);
    CHECK_KIND(d.match, MatchKind::NameOnly);
    CHECK_EQ_INT(harness.counters().matched, 1);
    CHECK_EQ_INT(harness.counters().rejectedEvidence, 0);

    /* A direct device resolve feeds the same state machine as an ad. */
    AutoPairCore presenceCore(MakeConfig());
    d = presenceCore.OnPresence(MakePresence(kPenAddress, 3000));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(d.accepted);
    CHECK_KIND(d.match, MatchKind::AddressResolved);
    CHECK_EQ_INT(presenceCore.counters().presenceEvents, 1);
    CHECK_EQ_INT(presenceCore.counters().advertisements, 0);

    d = presenceCore.OnPairingState(false, 3100);
    CHECK(d.action == Action::Pair);
    d = presenceCore.OnPairResult(false, true, 3200);
    CHECK(presenceCore.phase() == Phase::WaitingRetry);

    d = presenceCore.OnPresence(MakePresence(kPenAddress, 4200));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 2);
}

void TestNonPenNeverPairs() {
    AutoPairCore core(MakeConfig());

    const char* names[] = {"Galaxy Buds", "", "Xiaomi Focus",
                           "Xiaomi Focus Pen 2", "Xiaomi Focus Pen Lite",
                           "Xiaomi Sound Speaker"};
    const std::uint64_t addresses[] = {0x112233445566ULL, 0x223344556677ULL,
                                       0x334455667788ULL, 0x445566778899ULL,
                                       0x5566778899AAULL, 0x66778899AABBULL};

    std::int64_t now = 0;
    for (int i = 0; i < 6; ++i) {
        const Decision d =
            core.OnAdvertisement(MakeAd(names[i], addresses[i], now));
        CHECK(d.action == Action::None);
        CHECK(core.phase() == Phase::Idle);
        CHECK_EQ_INT(core.counters().pairRequests, 0);
        now += 1000;
    }
    CHECK_EQ_INT(core.counters().advertisements, 6);
    CHECK_EQ_INT(core.counters().ignored, 6);
    CHECK_EQ_INT(core.counters().matched, 0);

    /* Non-pen traffic must not disturb a pending retry window. */
    AutoPairCore retryCore(MakeConfig());
    Decision d = retryCore.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);
    d = retryCore.OnPairingState(false, 1000);
    CHECK(d.action == Action::Pair);
    d = retryCore.OnPairResult(false, true, 1500);
    CHECK_EQ_INT(retryCore.nextRetryAtMs(), 2500);

    d = retryCore.OnAdvertisement(
        MakeAd("Galaxy Buds", kOtherAddress, 2500));
    CHECK(d.action == Action::None);
    CHECK(retryCore.phase() == Phase::WaitingRetry);
    CHECK_EQ_INT(retryCore.counters().pairRequests, 1);

    d = retryCore.OnAdvertisement(PenAd(2501));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(retryCore.counters().pairRequests, 2);

    /* After a verified pair, non-pen devices are still ignored. */
    d = retryCore.OnPairResult(true, true, 2600);
    CHECK(d.action == Action::VerifyHid);
    d = retryCore.OnHidVerification(true, 2700);
    CHECK(retryCore.phase() == Phase::Paired);
    d = retryCore.OnAdvertisement(
        MakeAd("Galaxy Buds", kOtherAddress, 3000));
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(retryCore.counters().pairRequests, 2);
}

void TestBackoffPolicy() {
    AutoPairCore defaults(MakeConfig());
    CHECK_EQ_INT(defaults.BackoffDelayMs(0), 1000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(1), 1000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(2), 2000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(3), 4000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(4), 8000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(5), 16000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(6), 30000);
    CHECK_EQ_INT(defaults.BackoffDelayMs(1000), 30000);

    AutoPairCore custom(MakeConfig(7, 250, 3000, 5000));
    CHECK_EQ_INT(custom.BackoffDelayMs(1), 250);
    CHECK_EQ_INT(custom.BackoffDelayMs(2), 500);
    CHECK_EQ_INT(custom.BackoffDelayMs(3), 1000);
    CHECK_EQ_INT(custom.BackoffDelayMs(4), 2000);
    CHECK_EQ_INT(custom.BackoffDelayMs(5), 3000);
    CHECK_EQ_INT(custom.BackoffDelayMs(6), 3000);

    CoreConfig sanitized;
    sanitized.retry.maxAttempts = 0;
    sanitized.retry.initialDelayMs = 0;
    sanitized.retry.maxDelayMs = 0;
    sanitized.dedupeWindowMs = 0;
    sanitized.probeTimeoutMs = 0;
    sanitized.pairedRecheckMs = 0;
    sanitized.verifyTimeoutMs = 0;
    sanitized.unusableRecheckMs = 0;
    AutoPairCore clamped(sanitized);
    CHECK_EQ_INT(clamped.config().retry.maxAttempts, 1);
    CHECK_EQ_INT(clamped.config().retry.initialDelayMs, 1);
    CHECK_EQ_INT(clamped.config().retry.maxDelayMs, 1);
    CHECK_EQ_INT(clamped.config().dedupeWindowMs, 1);
    CHECK_EQ_INT(clamped.config().probeTimeoutMs, 1);
    CHECK_EQ_INT(clamped.config().pairedRecheckMs, 1);
    CHECK_EQ_INT(clamped.config().verifyTimeoutMs, 1);
    CHECK_EQ_INT(clamped.config().unusableRecheckMs, 1);
    CHECK_EQ_INT(clamped.BackoffDelayMs(1), 1);

    AutoPairCore inverted(MakeConfig(5, 1000, 500));
    CHECK_EQ_INT(inverted.config().retry.maxDelayMs, 1000);
    CHECK_EQ_INT(inverted.BackoffDelayMs(5), 1000);
}

void TestAttemptsBoundedPerEpisode() {
    AutoPairCore core(MakeConfig(2, 100, 100, 1000));

    Decision d = core.OnAdvertisement(PenAd(0));
    CHECK(d.action == Action::ProbePairingState);
    d = core.OnPairingState(false, 0);
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 1);
    d = core.OnPairResult(false, true, 0);
    CHECK(core.phase() == Phase::WaitingRetry);
    CHECK_EQ_INT(core.nextRetryAtMs(), 100);

    d = core.OnAdvertisement(PenAd(100));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 2);
    d = core.OnPairResult(false, true, 100);
    CHECK(core.phase() == Phase::Exhausted);
    CHECK_EQ_INT(core.counters().pairRequests, 2);
    CHECK_EQ_INT(core.counters().pairFailures, 2);

    /* No further attempts during cooldown, however many ads arrive. */
    for (std::int64_t t = 200; t < 1100; t += 100) {
        d = core.OnAdvertisement(PenAd(t));
        CHECK(d.action == Action::None);
    }
    CHECK_EQ_INT(core.counters().pairRequests, 2);

    /* Fresh episode after cooldown. */
    d = core.OnAdvertisement(PenAd(1100));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(d.firstSighting);
    CHECK_EQ_INT(core.counters().exhaustions, 1);

    d = core.OnPairingState(false, 1100);
    CHECK_EQ_INT(d.attempt, 1);
    d = core.OnPairResult(false, true, 1100);
    CHECK(core.phase() == Phase::WaitingRetry);
    d = core.OnAdvertisement(PenAd(1200));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 2);
    d = core.OnPairResult(false, true, 1200);
    CHECK(core.phase() == Phase::Exhausted);
    CHECK_EQ_INT(core.counters().pairRequests, 4);
    CHECK_EQ_INT(core.counters().exhaustions, 2);
}

void TestActionDroppedRollback() {
    /* A dropped probe returns the core to Idle instead of waiting forever. */
    AutoPairCore probeCore(MakeConfig());
    Decision d = probeCore.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);
    CHECK_EQ_INT(probeCore.counters().probes, 1);

    d = probeCore.OnActionDropped(1100);
    CHECK(d.action == Action::None);
    CHECK(probeCore.phase() == Phase::Idle);
    CHECK_EQ_INT(probeCore.counters().probes, 0);

    d = probeCore.OnAdvertisement(PenAd(2000));
    CHECK(d.action == Action::None);
    d = probeCore.OnAdvertisement(PenAd(2600));
    CHECK(d.action == Action::ProbePairingState);
    CHECK_EQ_INT(probeCore.counters().probes, 1);

    /* A dropped pair rolls the attempt back and never wedges the core. */
    AutoPairCore pairCore(MakeConfig());
    d = pairCore.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);
    d = pairCore.OnPairingState(false, 1100);
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(pairCore.attempts(), 1);
    CHECK_EQ_INT(pairCore.counters().pairRequests, 1);

    d = pairCore.OnActionDropped(1200);
    CHECK(d.action == Action::None);
    CHECK(pairCore.phase() == Phase::WaitingRetry);
    CHECK_EQ_INT(pairCore.attempts(), 0);
    CHECK_EQ_INT(pairCore.counters().pairRequests, 0);
    CHECK_EQ_INT(pairCore.nextRetryAtMs(), 2200);

    /* Later advertisements are processed again (the old bug ignored them). */
    d = pairCore.OnAdvertisement(PenAd(2200));
    CHECK(d.action == Action::Pair);
    CHECK_EQ_INT(d.attempt, 1);
    CHECK_EQ_INT(pairCore.counters().pairRequests, 1);

    /* Dropping while Probing after a paired recheck also recovers. */
    AutoPairCore paired(MakeConfig());
    d = paired.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);
    d = paired.OnPairingState(true, 1100, true);
    CHECK(d.action == Action::VerifyHid);
    d = paired.OnHidVerification(true, 1200);
    CHECK(paired.phase() == Phase::Paired);

    d = paired.OnActionDropped(1300);
    CHECK(d.action == Action::None);
    CHECK(paired.phase() == Phase::Paired);
}

void TestRotatedAddressFlow() {
    AutoPairCore core(MakeConfig());

    Decision d = core.OnAdvertisement(
        MakeAd("xiaomi focus pen", kRotatedAddress, 500));
    CHECK(d.action == Action::ProbePairingState);
    CHECK_KIND(d.match, MatchKind::NameRotatedAddress);
    CHECK(d.rotatedAddress);
    CHECK(d.firstSighting);
    CHECK_EQ_INT(core.counters().rotated, 1);

    d = core.OnPairingState(false, 600);
    CHECK(d.action == Action::Pair);

    d = core.OnPairResult(true, true, 700);
    CHECK(d.action == Action::VerifyHid);
    d = core.OnHidVerification(true, 800);
    CHECK(core.phase() == Phase::Paired);

    d = core.OnAdvertisement(PenAd(900));
    CHECK(d.action == Action::None);
    CHECK_KIND(d.match, MatchKind::Name);
    CHECK_EQ_INT(core.counters().rotated, 1);

    AutoPairCore addressOnly(MakeConfig());
    d = addressOnly.OnAdvertisement(
        MakeAd("", kPenAddress, 1000));
    CHECK(d.action == Action::ProbePairingState);
    CHECK_KIND(d.match, MatchKind::Address);
    CHECK_EQ_INT(addressOnly.counters().rotated, 0);
}

void TestCountersAndReset() {
    AutoPairCore core(MakeConfig());
    (void)core.OnAdvertisement(PenAd(1000));
    (void)core.OnPairingState(false, 1100);
    (void)core.OnPairResult(true, true, 1200);
    (void)core.OnHidVerification(true, 1300);
    CHECK_EQ_INT(core.counters().advertisements, 1);
    CHECK_EQ_INT(core.counters().matched, 1);
    CHECK_EQ_INT(core.counters().ignored, 0);
    CHECK_EQ_INT(core.counters().probes, 1);
    CHECK_EQ_INT(core.counters().pairRequests, 1);
    CHECK_EQ_INT(core.counters().pairBonds, 1);
    CHECK_EQ_INT(core.counters().pairSuccesses, 1);
    CHECK_EQ_INT(core.counters().pairFailures, 0);
    CHECK_EQ_INT(core.counters().hidVerifications, 1);
    CHECK(core.phase() == Phase::Paired);

    core.Reset();
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.attempts(), 0);
    CHECK_EQ_INT(core.nextRetryAtMs(), 0);
    CHECK_EQ_INT(core.unusableChecks(), 0);
    /* Totals survive a reset for long-running logging. */
    CHECK_EQ_INT(core.counters().pairSuccesses, 1);
    CHECK_EQ_INT(core.counters().advertisements, 1);

    Decision d = core.OnAdvertisement(PenAd(2000));
    CHECK(d.action == Action::ProbePairingState);
    CHECK(d.firstSighting);
    CHECK_EQ_INT(core.counters().probes, 2);
}

void TestStaleAndOutOfOrderResults() {
    AutoPairCore core(MakeConfig());

    /* Pair/HID/unpair results before any operation must be ignored. */
    Decision d = core.OnPairResult(true, true, 100);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Idle);
    CHECK_EQ_INT(core.counters().pairBonds, 0);

    d = core.OnHidVerification(true, 100);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Idle);

    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Idle);

    d = core.OnPairingState(true, 100);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Idle);

    d = core.OnAdvertisement(PenAd(1000));
    CHECK(d.action == Action::ProbePairingState);

    /* A stale "already paired" after a pair attempt started is ignored. */
    d = core.OnPairingState(false, 1100);
    CHECK(d.action == Action::Pair);
    d = core.OnPairingState(true, 1200);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Pairing);

    /* A stale HID result while pairing is ignored. */
    d = core.OnHidVerification(true, 1250);
    CHECK(d.action == Action::None);
    CHECK(core.phase() == Phase::Pairing);

    d = core.OnPairResult(false, true, 1300);
    CHECK(core.phase() == Phase::WaitingRetry);
    d = core.OnPairResult(true, true, 1400);
    CHECK(core.phase() == Phase::WaitingRetry);
    CHECK_EQ_INT(core.counters().pairSuccesses, 0);
    CHECK_EQ_INT(core.counters().pairBonds, 0);

    /* A duplicate probe result after the pen was already paired must not
     * start a pairing operation or double-count it. */
    AutoPairCore pairedCore(MakeConfig());
    (void)pairedCore.OnAdvertisement(PenAd(1000));
    d = pairedCore.OnPairingState(true, 1100, true);
    CHECK(d.action == Action::VerifyHid);
    d = pairedCore.OnHidVerification(true, 1200);
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(pairedCore.counters().alreadyPaired, 1);
    d = pairedCore.OnPairingState(false, 1300);
    CHECK(d.action == Action::None);
    CHECK(pairedCore.phase() == Phase::Paired);
    CHECK_EQ_INT(pairedCore.counters().pairRequests, 0);
    d = pairedCore.OnPairingState(true, 1400);
    CHECK(d.action == Action::None);
    CHECK_EQ_INT(pairedCore.counters().alreadyPaired, 1);
    CHECK_EQ_INT(pairedCore.nextRetryAtMs(), 301200);
}

void TestFocusPenProDefaultAndDynamicSwap() {
    AutoPairCore defaultCore;
    CHECK_EQ_INT(defaultCore.config().identity.address, 0);
    CHECK_EQ_STR(defaultCore.config().identity.secondaryName, kDefaultPenProName);

    Advertisement proAd = MakeAd("Xiaomi Focus Pen Pro", kPenAddress, 1000,
                                 false, false, false);
    proAd.hasXiaomiPenService = true;
    Decision d = defaultCore.OnAdvertisement(proAd);
    CHECK(d.accepted);
    CHECK_KIND(d.match, MatchKind::Name);
    CHECK(d.action == Action::ProbePairingState);

    /* Dynamic dock MAC swap clears active phase and binds new pen address. */
    CHECK(!defaultCore.SetTargetAddress(0));
    CHECK(defaultCore.SetTargetAddress(kRotatedAddress));
    CHECK_EQ_INT(defaultCore.config().identity.address, kRotatedAddress);
    CHECK(defaultCore.phase() == Phase::Idle);
    CHECK(!defaultCore.SetTargetAddress(kRotatedAddress));
}

}  // namespace

int main() {
    TestAddressParsing();
    TestNameNormalization();
    TestAdvertisementMatchingEvidence();
    TestPresenceMatching();
    TestInitialSightingAndPairFlow();
    TestPairedSightingDoesNotStartAnotherPair();
    TestAlreadyPairedAndRecheck();
    TestRetainedBonds();
    TestProbeFailureAndTimeout();
    TestEvidenceRejectionAndCounters();
    TestNonPenNeverPairs();
    TestBackoffPolicy();
    TestAttemptsBoundedPerEpisode();
    TestActionDroppedRollback();
    TestRotatedAddressFlow();
    TestCountersAndReset();
    TestStaleAndOutOfOrderResults();
    TestFocusPenProDefaultAndDynamicSwap();

    std::printf("UkePenAutoPair_HOST_TEST checks=%d failures=%d\n", g_checks,
                g_failures);
    if (g_failures != 0) {
        std::printf("UkePenAutoPair_HOST_TEST=FAIL (%d failures of %d "
                    "assertions)\n",
                    g_failures, g_checks);
        return 1;
    }
    std::printf("UkePenAutoPair_HOST_TEST=PASS (%d assertions)\n", g_checks);
    return 0;
}
