#ifdef MESHTASTIC_ENABLE_BITCHAT
#include "BitchatBridgeModule.h"
#include "BridgeDefaults.h"
#include "BridgeDiagnostics.h"
#include "BridgeInflate.h"
#include "BridgePlatform.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "PowerStatus.h"
#include "RTC.h"
#include "Router.h"
#include "airtime.h"
#include "graphics/Screen.h"
#include "main.h"
#include "sleep.h"
#include <Curve25519.h>
#include <HKDF.h>
#include <algorithm>
#include <esp_system.h>
#include <new>

using namespace bitchat;
BitchatBridgeModule *bitchatBridge = nullptr;
static constexpr uint64_t JOURNAL_MS = 600000;
static constexpr uint32_t GUARD_MS = 30000;
static constexpr uint32_t CONFLICT_MS = 90000;
static constexpr uint32_t STANDBY_CHECK_MS = 60000;
static constexpr uint32_t STANDBY_REFUSED_MS = 30UL * 60 * 1000;
static constexpr uint32_t RADIO_DEADLINE_MS = 120000;
static constexpr uint32_t BUDGET_MS = 12000;
// The clock floor kept across restarts goes no further than ten years after the build: a faulty trusted time (a GPS
// decades ahead) must not keep every phone's time out until a good one comes back.
#ifdef BUILD_EPOCH
static constexpr uint64_t CLOCK_FLOOR_MAX = (uint64_t(BUILD_EPOCH) + 10ULL * 365 * 86400) * 1000;
#else
static constexpr uint64_t CLOCK_FLOOR_MAX = UINT64_MAX;
#endif
// A floor lowered again within this time is written when it runs out (see keepClock()).
static constexpr uint32_t FLOOR_LOWERED_MS = 10UL * 60 * 1000;
static constexpr uint32_t NOTE_EVERY_MS = 12UL * 3600 * 1000;
static constexpr uint32_t SOS_EVERY_MS = 300000;
static constexpr uint32_t NOTE_CHANGE_MS = 600000;
// The bridge's own announces: at most one signature in this time, and a phone that settles within the next gets
// the last one again.
static constexpr uint32_t ANNOUNCE_SPACING_MS = 5000;
static constexpr uint32_t ANNOUNCE_KEEP_MS = 20000;
// New frames per Bluetooth place: a burst, then one per refill (a phone relaying a crowd stays well below).
static constexpr uint8_t LINK_BURST = 24;
static constexpr uint32_t LINK_REFILL_MS = 200;
// Frames without a signature, per sender they name and Bluetooth place they come through (Noise handshakes and
// private messages): they cannot fill the frame cache under one name, nor use up a link's share.
static constexpr uint8_t CLAIM_BURST = 10;
static constexpr uint32_t CLAIM_REFILL_MS = 500;

// Whether a note command carries text that is left after cleaning.
static bool noteArgument(const BridgeRequest &request)
{
    char probe[56];
    return request.command == Command::Note && cleanText(request.argument, probe, sizeof(probe), sizeof(probe) - 1);
}
static constexpr uint32_t TEST_WAIT_MS = 120000;
static constexpr uint16_t BATTERY_LOW_MV = 3450;
static constexpr uint16_t BATTERY_RECOVERED_MV = 3600;

BitchatBridgeModule::BitchatBridgeModule() : MeshModule("bitchat"), OSThread("bitchat")
{
    storageReady = storage.begin("bitchat-v1", false);
    if (storageReady && storage.isKey("settings")) {
        if (storage.getBytesLength("settings") != sizeof(settings) ||
            storage.getBytes("settings", &settings, sizeof(settings)) != sizeof(settings) || settings.magic != 0x42433031 ||
            settings.enabled > 1 || settings.economy > 1 || settings.privateTunnel > 1 || settings.reserved[0] > 1 ||
            settings.reserved[1] > 1 || settings.reserved[2] > 1) {
            settings = Settings{};
            storageReady = false;
        }
    }
    defaultsPending = storageReady && settings.reserved[0] == 0;
    for (size_t i = 0; storageReady && i < journal.size(); ++i) {
        char key[8];
        snprintf(key, sizeof(key), "j%02u", unsigned(i));
        auto &entry = journal[i];
        if (storage.isKey(key) &&
            (storage.getBytesLength(key) != sizeof(entry) || storage.getBytes(key, &entry, sizeof(entry)) != sizeof(entry)))
            storageReady = false;
    }
    uint8_t stored = 1;
    if (storageReady && storage.isKey("link") && storage.getBytesLength("link") == 1 && storage.getBytes("link", &stored, 1) == 1)
        link = stored != 0;
    // The direct messages switch, read once here: a later read could miss a stored "off".
    directSetting = storageReady ? readDirectSetting() : int8_t(-1);
    if (storageReady && storage.isKey("note") && storage.getBytesLength("note") == sizeof(note) &&
        storage.getBytes("note", &note, sizeof(note)) == sizeof(note)) {
        note.author[sizeof(note.author) - 1] = 0;
        note.text[sizeof(note.text) - 1] = 0;
        note.portuguese = note.portuguese != 0;
        // A note kept by an older version may hold line separators it let through: cleaned as a new one is.
        const Note kept = note;
        if (!cleanText({reinterpret_cast<const uint8_t *>(kept.text), strlen(kept.text)}, note.text, sizeof(note.text),
                       sizeof(note.text) - 1))
            note = Note{};
        else
            cleanText({reinterpret_cast<const uint8_t *>(kept.author), strlen(kept.author)}, note.author, sizeof(note.author),
                      sizeof(note.author) - 1);
    } else {
        note = Note{};
    }
    if (storageReady && storage.isKey("clock") && storage.getBytesLength("clock") == sizeof(clockFloor))
        storage.getBytes("clock", &clockFloor, sizeof(clockFloor));
    // A floor past the limit, kept by an earlier version from a faulty time, is dropped.
    if (clockFloor > CLOCK_FLOOR_MAX)
        clockFloor = 0;
#ifdef BUILD_EPOCH
    clockFloor = std::max<uint64_t>(clockFloor, uint64_t(BUILD_EPOCH) * 1000);
#endif
    bootId = esp_random();
    refreshChannels();
    bleConfigure(false, false, settings.economy);
    setIntervalFromNow(1000);
}

uint64_t BitchatBridgeModule::trustedUtc() const
{
    if (!lastSetFromPhoneNtpOrGps && getRTCQuality() != RTCQualityDevice)
        return 0;
    return uint64_t(getValidTime(RTCQualityDevice)) * 1000;
}

uint64_t BitchatBridgeModule::utc() const
{
    const uint64_t trusted = trustedUtc();
    if (trusted || !peerClockUtc)
        return trusted;
    return peerClockUtc + uint32_t(millis() - peerClockAt);
}

// A radio without RTC forgets the time when power is cut. Until a trusted source returns, the phones that announce
// themselves directly supply it, one vote per Bluetooth link: never before the last trusted time. The time moves
// only when more links agree on another time than on the one held, so one device cannot carry it off against the
// phones next to it, and the phones correct it once that device is gone (a vote lasts five minutes).
void BitchatBridgeModule::adoptPeerClock(Bytes frame, const Packet &packet, uint16_t source)
{
    static constexpr uint32_t VOTE_MS = 5UL * 60 * 1000;
    static constexpr uint64_t AGREE_MS = 60000;
    if (trustedUtc() || packet.type != 1 || packet.ttl != 7 || source == NO_LINK || packet.timestamp < clockFloor)
        return;
    const uint32_t now = millis();
    PhoneTime *slot = nullptr;
    for (auto &entry : phoneTimes) {
        if (entry.used && !Throttle::isWithinTimespanMsAt(entry.at, VOTE_MS, now))
            entry.used = false;
        if (entry.used && entry.link == source)
            slot = &entry;
    }
    if (!slot)
        for (auto &entry : phoneTimes)
            if (!slot || (slot->used && (!entry.used || now - entry.at > now - slot->at)))
                slot = &entry;
    slot->link = source;
    slot->utc = packet.timestamp;
    slot->at = now;
    slot->used = true;
    const uint64_t current = utc();
    const auto carried = [now](const PhoneTime &entry) { return entry.utc + uint32_t(now - entry.at); };
    const auto near = [](uint64_t a, uint64_t b, uint64_t within) { return (a > b ? a - b : b - a) <= within; };
    uint64_t chosen = packet.timestamp;
    if (current) {
        if (near(packet.timestamp, current, FRESHNESS_MS))
            return;
        size_t support = 0, count = 0;
        uint64_t earliest = packet.timestamp;
        for (const auto &entry : phoneTimes) {
            if (!entry.used)
                continue;
            support += near(carried(entry), current, FRESHNESS_MS);
            if (near(carried(entry), packet.timestamp, AGREE_MS)) {
                ++count;
                earliest = std::min(earliest, carried(entry));
            }
        }
        if (count <= support)
            return;
        chosen = earliest;
    }
    Peer *peer = nullptr;
    if (runtime->peers->announce(crypto, frame, packet.timestamp, now, peer, source, bleOpenedAt(source)) != Result::Ok)
        return;
    peerClockUtc = chosen;
    peerClockAt = now;
    announcedAt = peerClockAt - 60000;
}

void BitchatBridgeModule::writeClockFloor()
{
    if (storageReady)
        storage.putBytes("clock", &clockFloor, sizeof(clockFloor));
    floorPending = false;
}

int BitchatBridgeModule::beforeRestart(void *)
{
    if (floorPending)
        writeClockFloor();
    return 0;
}

void BitchatBridgeModule::keepClock(uint32_t now)
{
    const uint64_t trusted = trustedUtc();
    // Only a trusted time moves the floor kept across restarts, up to the limit; a phone could otherwise lock the
    // bridge in the future. A trusted time behind the floor (a wrong one was kept: a GPS ahead, corrected since)
    // lowers it at once, and is written at once, so a power cut cannot bring the wrong floor back; a time that keeps
    // stepping back is written once in ten minutes at most (the floor in memory follows it at once), and before a
    // restart or deep sleep.
    if (trusted && trusted < clockFloor) {
        clockFloor = std::min(trusted, CLOCK_FLOOR_MAX);
        clockSaved = true;
        clockSavedAt = now;
        if (clockLoweredAt && Throttle::isWithinTimespanMsAt(clockLoweredAt, FLOOR_LOWERED_MS, now)) {
            floorPending = true;
            // (watched from the first time only; the watch ends with the module)
            if (!restartWatched) {
                rebootWatch.observe(&notifyReboot);
                sleepWatch.observe(&notifyDeepSleep);
                restartWatched = true;
            }
            return;
        }
        clockLoweredAt = now ? now : 1;
        writeClockFloor();
        return;
    }
    if (floorPending && (!clockLoweredAt || !Throttle::isWithinTimespanMsAt(clockLoweredAt, FLOOR_LOWERED_MS, now))) {
        clockLoweredAt = now ? now : 1;
        writeClockFloor();
    }
    // Else it rises once an hour, so this writes rarely. The first trusted time after a start replaces it.
    if (trusted ? (clockSaved && Throttle::isWithinTimespanMsAt(clockSavedAt, 3600000, now))
                : (!peerClockUtc || Throttle::isWithinTimespanMsAt(peerClockAt, 3600000, now)))
        return;
    if (trusted) {
        clockFloor = std::min(trusted, CLOCK_FLOOR_MAX);
        clockSaved = true;
        clockSavedAt = now;
        writeClockFloor();
    } else {
        peerClockUtc += uint32_t(now - peerClockAt);
        peerClockAt = now;
    }
}

bool BitchatBridgeModule::persist()
{
    settings.reserved[0] = 1;
    defaultsPending = false;
    if (!storageReady || storage.putBytes("settings", &settings, sizeof(settings)) != sizeof(settings)) {
        storageReady = false;
        settings.enabled = false;
        advertisingChanged = true;
        return false;
    }
    advertisingChanged = true;
    return true;
}

uint8_t BitchatBridgeModule::provisionPublicChannel()
{
    if (!nodeDB || owner.is_licensed)
        return 255;
    uint8_t available = 255;
    for (uint8_t i = 0; i < channels.getNumChannels(); ++i) {
        const auto &channel = channels.getByIndex(i);
        const auto &s = channel.settings;
        if (strnlen(s.name, sizeof(s.name)) == sizeof(PUBLIC_CHANNEL_NAME) - 1 &&
            strncasecmp(s.name, PUBLIC_CHANNEL_NAME, sizeof(PUBLIC_CHANNEL_NAME) - 1) == 0) {
            if (strcmp(s.name, PUBLIC_CHANNEL_NAME) != 0 || i == settings.tunnelChannel || !eligibleChannel(i) ||
                !std::equal(PUBLIC_CHANNEL_KEY.begin(), PUBLIC_CHANNEL_KEY.end(), s.psk.bytes))
                return 255;
            return i;
        }
        // Apps may write an unused slot with default module settings; that is still an empty slot.
        if (available == 255 && i != channels.getPrimaryIndex() && channel.role == meshtastic_Channel_Role_DISABLED &&
            s.name[0] == 0 && s.psk.size == 0 && s.channel_num == 0 && s.id == 0 && !s.uplink_enabled && !s.downlink_enabled &&
            (!s.has_module_settings || (s.module_settings.position_precision == 0 && !s.module_settings.is_muted)))
            available = i;
    }
    if (available == 255)
        return 255;
    const auto previous = channels.getByIndex(available);
    meshtastic_Channel channel = meshtastic_Channel_init_zero;
    channel.index = available;
    channel.role = meshtastic_Channel_Role_SECONDARY;
    channel.has_settings = true;
    strcpy(channel.settings.name, PUBLIC_CHANNEL_NAME);
    channel.settings.psk.size = PUBLIC_CHANNEL_KEY.size();
    std::copy(PUBLIC_CHANNEL_KEY.begin(), PUBLIC_CHANNEL_KEY.end(), channel.settings.psk.bytes);
    channel.settings.has_module_settings = true;
    channel.settings.module_settings.position_precision = 0;
    channels.setChannel(channel);
    channels.onConfigChanged();
    if (!nodeDB->saveToDisk(SEGMENT_CHANNELS)) {
        channels.setChannel(previous);
        channels.onConfigChanged();
        storageReady = false;
        return 255;
    }
    return available;
}

void BitchatBridgeModule::applyDefaults()
{
    if (!defaultsPending || !storageReady || !config.bluetooth.enabled || config.power.is_power_saving || !ensureRuntime())
        return;
    if (!initIdentity())
        return;
    if (settings.textChannel == 255) {
        const uint8_t channel = provisionPublicChannel();
        Digest fingerprint{};
        if (channel != 255 && binding(channel, fingerprint)) {
            settings.textChannel = channel;
            settings.textBinding = fingerprint;
        } else {
            defaultChannelUnavailable = true;
        }
    }
    // Apply this migration once; subsequent explicit OFF/local-only choices
    // survive reboot.
    settings.enabled = true;
    startTextGuard(millis());
    persist();
    refreshChannels();
}

// The public channel is part of the out-of-the-box setup. Unless the operator chose Bluetooth only or
// another channel, it is created again whenever it is missing, so a wiped channel list heals by itself.
void BitchatBridgeModule::ensureDefaultChannel()
{
    if (defaultsPending || !storageReady || !settings.enabled || settings.reserved[2] || textReady)
        return;
    Digest standard;
    publicBinding(standard);
    if (settings.textChannel != 255 && settings.textBinding != standard)
        return;
    const uint8_t channel = provisionPublicChannel();
    Digest fingerprint{};
    if (channel == 255 || !binding(channel, fingerprint)) {
        defaultChannelUnavailable = true;
        return;
    }
    settings.textChannel = channel;
    settings.textBinding = fingerprint;
    defaultChannelUnavailable = false;
    startTextGuard(millis());
    persist();
    refreshChannels();
}

void BitchatBridgeModule::updateClockWindow()
{
    // Either app can supply the time, so discovery alternates between the two until one does.
    const bool needed = settings.enabled && !utc() && (millis() / 20000) % 2 == 0;
    if (clockWindow != needed) {
        clockWindow = needed;
        advertisingChanged = true;
    }
}

bool BitchatBridgeModule::initIdentity()
{
    if (identityReady)
        return true;
    if (!storageReady)
        return false;
    if (storage.isKey("identity")) {
        if (storage.getBytesLength("identity") != identity.size() ||
            storage.getBytes("identity", identity.data(), identity.size()) != identity.size()) {
            storageReady = false;
            return false;
        }
    } else {
        if (!nimbleBluetooth || !nimbleBluetooth->isActive() || nimbleBluetooth->isDeInit)
            return false;
        esp_fill_random(identity.data(), identity.size());
        // Nothing usable came from the generator: try again later rather than keep a weak key.
        const auto zero = [](uint8_t b) { return b == 0; };
        if (std::all_of(identity.begin(), identity.begin() + 32, zero) ||
            std::all_of(identity.begin() + 32, identity.end(), zero))
            return false;
        identity[32] &= 0xf8;
        identity[63] = (identity[63] & 0x7f) | 0x40;
        if (storage.putBytes("identity", identity.data(), identity.size()) != identity.size()) {
            storageReady = false;
            return false;
        }
    }
    Ed25519::derivePublicKey(signingPublic.data(), identity.data());
    if (!Curve25519::eval(noisePublic.data(), identity.data() + 32, nullptr))
        return false;
    Digest hash;
    crypto.hash({noisePublic.data(), noisePublic.size()}, hash);
    std::copy_n(hash.begin(), ownId.size(), ownId.begin());
    identityReady = true;
    return true;
}

bool BitchatBridgeModule::setEnabled(bool value)
{
    resourceError = false;
    if (value) {
        if (!config.bluetooth.enabled || config.power.is_power_saving || !ensureRuntime())
            return false;
        if (!initIdentity()) {
            releaseRuntime();
            return false;
        }
    } else {
        releaseRuntime();
    }
    settings.enabled = value;
    startTextGuard(millis());
    if (runtime)
        runtime->radioQueue.clear();
    tokens = value ? BUDGET_MS : 0;
    lastBudget = millis();
    return persist();
}

bool BitchatBridgeModule::ensureRuntime()
{
    if (runtime)
        return true;
    if (!nimbleBluetooth || !nimbleBluetooth->isActive() || nimbleBluetooth->isDeInit)
        return false;
    memoryRequest("bridge-runtime", sizeof(Runtime) + sizeof(PeerTable) + sizeof(Runtime::Dedup) + bleBufferSize(),
                  std::max(sizeof(Runtime), sizeof(Runtime::Dedup)));
    if (allocateBuffer(runtime) && allocateBuffer(runtime->peers) && allocateBuffer(runtime->dedup) && bleAllocateBuffers()) {
        bootDiagnostic("bridge-buffers-ready");
        return true;
    }
    releaseRuntime();
    resourceError = true;
    bootDiagnostic("bridge-memory-refused");
    return false;
}

bool BitchatBridgeModule::startBasicMode(uint8_t channel)
{
    Digest fingerprint{};
    if (channel != 255 && !binding(channel, fingerprint))
        return false;
    resourceError = false;
    if (!config.bluetooth.enabled || config.power.is_power_saving || !ensureRuntime())
        return false;
    if (!initIdentity()) {
        releaseRuntime();
        return false;
    }
    settings.textChannel = channel;
    settings.textBinding = fingerprint;
    settings.reserved[2] = channel == 255;
    settings.tunnelChannel = 255;
    settings.tunnelBinding = {};
    settings.privateTunnel = false;
    settings.enabled = true;
    defaultChannelUnavailable = false;
    textConflict = false;
    startTextGuard(millis());
    runtime->radioQueue.clear();
    tokens = BUDGET_MS;
    lastBudget = millis();
    closeNativeWindow();
    refreshChannels();
    return persist();
}

void BitchatBridgeModule::releaseRuntime()
{
    bleReleaseBuffers();
    runtime.reset();
    // A payment on its way goes with the runtime that carried it.
    payment = {};
}
bool BitchatBridgeModule::setEconomy(bool value)
{
    settings.economy = value;
    tokens = 0;
    return persist();
}
bool BitchatBridgeModule::setPrivateTunnel(bool value)
{
    settings.privateTunnel = value;
    return persist();
}
bool BitchatBridgeModule::setLink(bool value)
{
    const uint8_t stored = value;
    if (!storageReady || storage.putBytes("link", &stored, 1) != 1)
        return false;
    link = value;
    return true;
}
// On when never stored; a stored value that cannot be read counts as off.
int8_t BitchatBridgeModule::readDirectSetting()
{
    if (!storage.isKey("dm"))
        return 1;
    uint8_t stored = 0;
    if (storage.getBytesLength("dm") != 1 || storage.getBytes("dm", &stored, 1) != 1)
        return 0;
    return int8_t(stored != 0);
}

bool BitchatBridgeModule::directMessages()
{
    if (directSetting < 0)
        directSetting = storageReady ? readDirectSetting() : int8_t(1);
    return directSetting != 0;
}

bool BitchatBridgeModule::setDirectMessages(bool value)
{
    const uint8_t stored = value;
    if (!storageReady || storage.putBytes("dm", &stored, 1) != 1)
        return false;
    directSetting = value;
    // Off: nothing kept for the phones, no conversation remembered.
    if (!value)
        forgetDirect();
    return true;
}

bool BitchatBridgeModule::setPrefixOnly(bool value)
{
    settings.reserved[1] = value;
    return persist();
}

bool BitchatBridgeModule::eligibleChannel(uint8_t index) const
{
    if (index >= channels.getNumChannels() || index == channels.getPrimaryIndex())
        return false;
    const auto &channel = channels.getByIndex(index);
    return channel.role == meshtastic_Channel_Role_SECONDARY && channel.settings.psk.size == 32 &&
           channel.settings.name[0] != 0 && !channel.settings.uplink_enabled && !channel.settings.downlink_enabled &&
           !channels.isDefaultChannel(index);
}

static void bindingOf(const char *name, size_t nameSize, const uint8_t *psk, Digest &out)
{
    SHA256 sha;
    static const char purpose[] = "meshtastic-bitchat/channel/v1";
    sha.update(purpose, sizeof(purpose));
    sha.update(name, nameSize);
    sha.update(psk, 32);
    sha.finalize(out.data(), out.size());
}

bool BitchatBridgeModule::binding(uint8_t index, Digest &out) const
{
    if (!eligibleChannel(index))
        return false;
    const auto &s = channels.getByIndex(index).settings;
    bindingOf(s.name, strnlen(s.name, sizeof(s.name)), s.psk.bytes, out);
    return true;
}

void BitchatBridgeModule::publicBinding(Digest &out) const
{
    bindingOf(PUBLIC_CHANNEL_NAME, sizeof(PUBLIC_CHANNEL_NAME) - 1, PUBLIC_CHANNEL_KEY.data(), out);
}

bool BitchatBridgeModule::setChannel(bool tunnel, uint8_t index)
{
    Digest fingerprint{};
    if (index != 255 && (!binding(index, fingerprint) || index == (tunnel ? settings.textChannel : settings.tunnelChannel)))
        return false;
    (tunnel ? settings.tunnelChannel : settings.textChannel) = index;
    (tunnel ? settings.tunnelBinding : settings.textBinding) = fingerprint;
    if (!tunnel) {
        settings.reserved[2] = index == 255;
        textConflict = false;
        startTextGuard(millis());
    }
    if (runtime)
        runtime->radioQueue.clear();
    bool result = persist();
    refreshChannels();
    return result;
}

void BitchatBridgeModule::refreshChannels()
{
    Digest current;
    const bool hadText = textReady;
    textReady = binding(settings.textChannel, current) && current == settings.textBinding;
    tunnelReady = binding(settings.tunnelChannel, current) && current == settings.tunnelBinding;
    if (settings.textChannel == settings.tunnelChannel) {
        textReady = false;
        tunnelReady = false;
    }
    channelsAt = millis();
    // Other bridges learn about this one from the proof in its next announcement.
    if (textReady != hadText)
        announcedAt = channelsAt - 60000;
    if (textReady && textKeyBinding != settings.textBinding) {
        const auto &s = channels.getByIndex(settings.textChannel).settings;
        static const char info[] = "meshtastic-bitchat/text/v1";
        hkdf<SHA256>(textKey.data(), textKey.size(), s.psk.bytes, 32, settings.textBinding.data(), 32, info, sizeof(info) - 1);
        textKeyBinding = settings.textBinding;
    }
    if (tunnelReady && tunnelKeyBinding != settings.tunnelBinding) {
        const auto &s = channels.getByIndex(settings.tunnelChannel).settings;
        static const char info[] = "meshtastic-bitchat/tunnel/v1";
        hkdf<SHA256>(tunnelKey.data(), tunnelKey.size(), s.psk.bytes, 32, settings.tunnelBinding.data(), 32, info,
                     sizeof(info) - 1);
        std::copy_n(settings.tunnelBinding.begin(), tunnelDomain.size(), tunnelDomain.begin());
        tunnelKeyBinding = settings.tunnelBinding;
    }
}

void BitchatBridgeModule::startTextGuard(uint32_t now)
{
    textGuardAt = now;
    textGuarding = true;
}

bool BitchatBridgeModule::textGuard() const
{
    return textGuarding && Throttle::isWithinTimespanMsAt(textGuardAt, GUARD_MS, millis());
}

// millis() comes round to the same values every 49.7 days: a window whose time is up is closed for good, so its start
// does not count again then (LoRa start, a refused standby claim, the SOS and note spacing, a range test answered, the
// note given to a phone, a name heard on LoRa).
void BitchatBridgeModule::closeWindows(uint32_t now)
{
    if (textGuarding && !Throttle::isWithinTimespanMsAt(textGuardAt, GUARD_MS, now))
        textGuarding = false;
    if (conflictRefusedAt && !Throttle::isWithinTimespanMsAt(conflictRefusedAt, STANDBY_REFUSED_MS, now))
        conflictRefusedAt = 0;
    if (sosSent && !Throttle::isWithinTimespanMsAt(sosAt, SOS_EVERY_MS, now))
        sosSent = false;
    if (noteChanged && !Throttle::isWithinTimespanMsAt(noteAt, NOTE_CHANGE_MS, now))
        noteChanged = false;
    if (rangeTest.answered && !Throttle::isWithinTimespanMsAt(rangeTest.answeredAt, TEST_WAIT_MS, now))
        rangeTest.answered = false;
    if (clockLoweredAt && !Throttle::isWithinTimespanMsAt(clockLoweredAt, FLOOR_LOWERED_MS, now))
        clockLoweredAt = 0;
    if (!runtime)
        return;
    // The phones given the note (again after 12 h) and the names heard on LoRa (listed for 6 h).
    for (auto &entry : runtime->delivered)
        if (entry.used && !Throttle::isWithinTimespanMsAt(entry.at, NOTE_EVERY_MS, now))
            entry = {};
    for (auto &entry : runtime->heard)
        if (entry.used && !Throttle::isWithinTimespanMsAt(entry.at, uint32_t(HISTORY_MS), now))
            entry = {};
    // A phone heard on its own link keeps its keys for some minutes, and the time of its latest announce there for a
    // day (a phone connected all along still writes over LoRa); neither comes back 49.7 days on.
    if (runtime->peers)
        for (size_t i = 0; i < PeerTable::CAPACITY; ++i)
            if (Peer *peer = runtime->peers->slot(i)) {
                if (peer->directAt && !Throttle::isWithinTimespanMsAt(peer->directAt, PeerTable::DIRECT_MS, now))
                    peer->directAt = 0;
                if (peer->heldAt && !Throttle::isWithinTimespanMsAt(peer->heldAt, PeerTable::DIRECT_MS, now))
                    peer->heldAt = 0;
                if (peer->linkAt && !Throttle::isWithinTimespanMsAt(peer->linkAt, 86400000UL, now))
                    peer->linkAt = 0;
            }
    keepWriters(now);
}

void BitchatBridgeModule::openNativeWindow()
{
    nativeWindow = true;
    nativeOpenedAt = millis();
    advertisingChanged = true;
}

void BitchatBridgeModule::closeNativeWindow()
{
    nativeWindow = false;
    advertisingChanged = true;
}

const char *BitchatBridgeModule::status(bool portuguese) const
{
    const auto say = [portuguese](const char *english, const char *ptText) { return portuguese ? ptText : english; };
    if (nimbleBluetooth && nimbleBluetooth->startupFailed)
        return say("Bluetooth error", "Erro no Bluetooth");
    if (!storageReady)
        return say("Storage error", "Erro de memória");
    if (resourceError)
        return say("Low memory: bridge OFF", "Pouca memória: ponte desligada");
    if (!settings.enabled)
        return say("Bridge is off", "Ponte desligada");
    if (!config.bluetooth.enabled)
        return say("Bluetooth is off", "Bluetooth desligado");
    if (config.power.is_power_saving)
        return say("Power saving is on", "Economia de energia ligada");
    if (!identityReady)
        return say("Starting...", "Iniciando...");
    if (!utc())
        return say("Clock not set", "Relógio sem hora");
    if (nativeWindow)
        return say("Meshtastic app: 5 min", "App Meshtastic: 5 min");
    if ((settings.textChannel != 255 && !textReady) || (settings.tunnelChannel != 255 && !tunnelReady))
        return say("LoRa channel changed", "Canal LoRa mudou");
    if (settings.textChannel == 255 && !settings.reserved[2] && defaultChannelUnavailable)
        return say("No LoRa channel", "Sem canal LoRa");
    if (textConflict)
        return say("Standby: other bridge", "Em espera: outra ponte");
    if (textReady && textGuard()) {
        // A countdown, so the wait is visibly moving.
        const uint32_t left = (GUARD_MS - uint32_t(millis() - textGuardAt) + 999) / 1000;
        snprintf(guardText, sizeof(guardText), say("Starting LoRa: %lu s", "Iniciando LoRa: %lu s"),
                 static_cast<unsigned long>(left));
        return guardText;
    }
    return textReady ? say("Ready: Bitchat + LoRa", "Pronta: Bitchat + LoRa") : say("Ready: Bitchat only", "Pronta: só Bitchat");
}

// What the operator can do about the current status; empty when nothing is needed.
const char *BitchatBridgeModule::hint(bool portuguese) const
{
    const auto say = [portuguese](const char *english, const char *ptText) { return portuguese ? ptText : english; };
    if ((nimbleBluetooth && nimbleBluetooth->startupFailed) || !storageReady || resourceError)
        return say("Restart the radio", "Reinicie o rádio");
    if (!settings.enabled)
        return "Menu: System > Bitchat";
    if (!config.bluetooth.enabled || config.power.is_power_saving)
        return say("Fix in Meshtastic app", "Corrija no app Meshtastic");
    if (identityReady && !utc())
        return say("Open Bitchat nearby", "Abra o Bitchat perto do rádio");
    if ((settings.textChannel != 255 && !textReady) || (settings.tunnelChannel != 255 && !tunnelReady))
        return say("Choose it again in menu", "Escolha de novo no menu");
    if (settings.textChannel == 255 && !settings.reserved[2] && defaultChannelUnavailable)
        return say("Free a channel in app", "Libere um canal no app");
    return "";
}

// Four short lines for the menu: the clock the bridge is using and why phone packets were refused.
void BitchatBridgeModule::diagnostics(char *out, size_t size) const
{
    const uint32_t seconds = uint32_t(utc() / 1000);
    const auto count = [this](Result result) { return static_cast<unsigned long>(rejected[static_cast<size_t>(result)]); };
    snprintf(out, size, "UTC %02lu:%02lu:%02lu %s\nrx %lu ok %lu tx %lu\nold %lu sig %lu fmt %lu\nver %lu pol %lu full %lu",
             static_cast<unsigned long>(seconds / 3600 % 24), static_cast<unsigned long>(seconds / 60 % 60),
             static_cast<unsigned long>(seconds % 60),
             trustedUtc()   ? "app"
             : peerClockUtc ? "phone"
                            : "none",
             static_cast<unsigned long>(receivedBle), static_cast<unsigned long>(acceptedBle),
             static_cast<unsigned long>(originatedBle), count(Result::Expired) + count(Result::NoClock),
             count(Result::Unauthenticated), count(Result::Malformed) + count(Result::Oversize) + count(Result::Incomplete),
             count(Result::Unsupported), count(Result::Policy), count(Result::Full));
}

static void displayCount(uint32_t value, char out[8])
{
    const char *suffix = "";
    if (value >= 1000000000) {
        value /= 1000000000;
        suffix = "G";
    } else if (value >= 1000000) {
        value /= 1000000;
        suffix = "M";
    } else if (value >= 100000) {
        value /= 1000;
        suffix = "k";
    }
    snprintf(out, 8, "%lu%s", static_cast<unsigned long>(value), suffix);
}

void BitchatBridgeModule::replyToApp(const char *text)
{
    auto *reply = router->allocForSending();
    if (!reply)
        return;
    reply->to = NODENUM_BROADCAST;
    reply->channel = appChannel;
    reply->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
    reply->decoded.payload.size = std::min(strlen(text), LORA_TEXT_LIMIT);
    std::copy_n(text, reply->decoded.payload.size, reply->decoded.payload.bytes);
    // Shown only in the app attached to this radio; nothing goes on the air.
    service->sendToPhone(reply);
}

// Self-test asked from the Meshtastic app: what the bridge sees, then what to
// do about it.
void BitchatBridgeModule::answerApp()
{
    const Command command = appCommand;
    appCommand = Command::None;
    // !ponte, or a Portuguese word, answers in Portuguese.
    const bool portuguese = appPortuguese;
    const auto say = [portuguese](const char *english, const char *ptText) { return portuguese ? ptText : english; };
    char text[LORA_TEXT_LIMIT + 1];
    if (command == Command::Reset) {
        restartLinks();
        replyToApp(say("[bridge] Bluetooth restarts in 3 s. Then open Bitchat near the radio and wait 1 min.",
                       "[bridge] O Bluetooth reinicia em 3 s. Depois abra o Bitchat perto do rádio e espere 1 min."));
        return;
    }
    if (command == Command::Help && portuguese) {
        replyToApp("[bridge] !ponte mostra o estado. !ponte on, off, local (só Bluetooth), lora (LoRa neste canal), "
                   "link on, link off, economy on, economy off, reset, quem, guia. Em inglês: !bridge help.");
        replyToApp("[bridge] Também: prefix on, prefix off (só o texto que começa com !lora vai ao LoRa), recado <texto>, "
                   "recado apagar, bateria, radios, sos <texto>, teste.");
        replyToApp("[bridge] privado on, privado off (!bridge dm on/off): chat privado do Bitchat com a ponte, @nome texto "
                   "a um nó favorito e a resposta dele de volta.");
        return;
    }
    if (command == Command::Help) {
        replyToApp("[bridge] !bridge shows the state. !bridge on, off, local (Bluetooth only), lora (LoRa on this channel), "
                   "link on, link off, economy on, economy off, reset, who, guide. Portuguese: !ponte quem, guia.");
        replyToApp("[bridge] Also: prefix on, prefix off (only text starting with !lora goes to LoRa), note <text>, note off, "
                   "battery, radios, sos <text>, test. Portuguese: !ponte recado, bateria, radios, sos, teste.");
        replyToApp("[bridge] dm on, dm off (!ponte privado on/off): Bitchat private chat with the bridge, @name text to a "
                   "favourite node and its answer back.");
        return;
    }
    if (command == Command::Guide || command == Command::GuidePt) {
        for (size_t line = 0; line < GUIDE_LINES; ++line) {
            snprintf(text, sizeof(text), "%s%s", REPLY_PREFIX, guideLine(command == Command::GuidePt, true, guideMode(), line));
            replyToApp(text);
        }
        return;
    }
    if (command == Command::Who || command == Command::WhoPt) {
        const size_t prefix = snprintf(text, sizeof(text), "%s", REPLY_PREFIX);
        whoText(command == Command::WhoPt, text + prefix, sizeof(text) - prefix);
        replyToApp(text);
        return;
    }
    const size_t head = strlen(REPLY_PREFIX);
    char *body = text + head;
    const size_t room = sizeof(text) - head;
    memcpy(text, REPLY_PREFIX, head);
    body[0] = 0;
    BridgeRequest request;
    request.command = command;
    request.portuguese = portuguese;
    request.argument = {reinterpret_cast<const uint8_t *>(appArgument), strlen(appArgument)};
    switch (command) {
    case Command::PrefixOn:
    case Command::PrefixOff: {
        const bool value = command == Command::PrefixOn;
        if (!setPrefixOnly(value))
            snprintf(body, room, "%s", portuguese ? "Não mudou: erro de memória" : "Not changed: Storage error");
        else if (portuguese)
            snprintf(body, room, "%s",
                     value ? "Prefixo ligado: só o texto do #mesh iniciado por !lora vai ao LoRa; o resto fica no Bitchat."
                           : "Prefixo desligado: todo o texto público do #mesh vai ao LoRa.");
        else
            snprintf(body, room, "%s",
                     value ? "Prefix on: only #mesh text starting with !lora goes to LoRa; the rest stays in Bitchat."
                           : "Prefix off: all public #mesh text goes to LoRa.");
        replyToApp(text);
        return;
    }
    case Command::Note:
    case Command::NoteOff:
        if (command == Command::Note && !noteArgument(request))
            noteText(portuguese, body, room);
        else if (!setNote(request, owner.long_name))
            snprintf(body, room, "%s", portuguese ? "Não mudou: erro de memória" : "Not changed: Storage error");
        else if (command == Command::NoteOff)
            snprintf(body, room, "%s", portuguese ? "Recado apagado." : "Note cleared.");
        else
            snprintf(body, room, "%s",
                     portuguese ? "Recado guardado: cada telefone com Bitchat que chegar o recebe, uma vez a cada 12 h."
                                : "Note kept: each Bitchat phone that arrives gets it, once every 12 h.");
        replyToApp(text);
        return;
    case Command::Battery:
        batteryText(portuguese, body, room);
        replyToApp(text);
        return;
    case Command::Radios:
        radiosText(portuguese, body, room);
        replyToApp(text);
        return;
    case Command::Sos:
        // what was typed went to the channel as well; this adds the position
        sos(request, "", body, room);
        replyToApp(text);
        return;
    case Command::Test:
        startRangeTest(portuguese, true, body, room);
        replyToApp(text);
        return;
    default:
        break;
    }
    if (command == Command::EconomyOn || command == Command::EconomyOff) {
        // The screen menu's "Battery saver", for radios without a screen.
        const bool value = command == Command::EconomyOn;
        if (!setEconomy(value))
            replyToApp(say("[bridge] Not changed: Storage error", "[bridge] Não mudou: erro de memória."));
        else if (portuguese)
            replyToApp(value ? "[bridge] Economia de bateria ligada: o Bluetooth anuncia uma vez por segundo e menos "
                               "mensagens vão ao LoRa. Os apps podem demorar mais para achar o rádio."
                             : "[bridge] Economia de bateria desligada.");
        else
            replyToApp(value ? "[bridge] Battery saver on: Bluetooth announces once a second and fewer messages go to "
                               "LoRa. Apps may take longer to find the radio."
                             : "[bridge] Battery saver off.");
        return;
    }
    if (command == Command::DirectOn || command == Command::DirectOff) {
        const bool value = command == Command::DirectOn;
        if (!setDirectMessages(value))
            replyToApp(say("[bridge] Not changed: Storage error", "[bridge] Não mudou: erro de memória."));
        else if (portuguese)
            replyToApp(value ? "[bridge] Mensagens privadas pelo LoRa ligadas: no chat privado com a ponte, @nome texto "
                               "vai a esse nó favorito do rádio; a resposta volta ao telefone se o nó usar Responder ou "
                               "@apelido."
                             : "[bridge] Mensagens privadas pelo LoRa desligadas.");
        else
            replyToApp(value ? "[bridge] Direct messages on: in the private chat with the bridge, @name text goes to "
                               "that node if it is a favourite here; its answer comes back if it uses Reply or starts "
                               "with @nickname."
                             : "[bridge] Direct messages off.");
        return;
    }
    if (command == Command::LinkOn || command == Command::LinkOff) {
        const bool value = command == Command::LinkOn;
        if (!setLink(value))
            replyToApp(say("[bridge] Not changed: Storage error", "[bridge] Não mudou: erro de memória."));
        else if (portuguese)
            replyToApp(value ? "[bridge] Link ligado: o texto que uma ponte MeshCore traz ao Bitchat também vai a este canal."
                             : "[bridge] Link desligado: o texto das pontes MeshCore fica no Bitchat.");
        else
            replyToApp(value ? "[bridge] Link on: text a MeshCore bridge brings to Bitchat also goes to this channel."
                             : "[bridge] Link off: text from MeshCore bridges stays in Bitchat.");
        return;
    }
    if (command != Command::Status) {
        // The same choices as the screen menu, for radios without one.
        bool done = false;
        const char *result = "";
        if (command == Command::Off) {
            done = setEnabled(false);
            result = say("Bridge turned off. Send !bridge on to turn it back on.",
                         "Ponte desligada. Envie !ponte on para ligar de novo.");
        } else if (command == Command::On) {
            done = setEnabled(true);
            result = say("Bridge turned on. Send !bridge to see its state.", "Ponte ligada. Envie !ponte para ver o estado.");
        } else if (command == Command::Local) {
            done = startBasicMode();
            result = say("Bitchat only: phones are relayed by Bluetooth, nothing goes to LoRa.",
                         "Só Bitchat: os telefones passam mensagens pelo Bluetooth, nada vai ao LoRa.");
        } else if (!eligibleChannel(appChannel)) {
            replyToApp(say("[bridge] Not changed: send !bridge lora in a secondary channel that has a name and its own key.",
                           "[bridge] Não mudou: envie !ponte lora num canal secundário que tenha nome e chave própria."));
            return;
        } else {
            done = startBasicMode(appChannel);
            result = say("Bitchat + LoRa on this channel.", "Bitchat + LoRa neste canal.");
        }
        if (done)
            snprintf(text, sizeof(text), "[bridge] %s", result);
        else
            snprintf(text, sizeof(text), say("[bridge] Not changed: %s", "[bridge] Não mudou: %s"), status(portuguese));
        replyToApp(text);
        return;
    }
    const unsigned phones = unsigned(blePhones()), people = unsigned(runtime ? runtime->peers->size() : 0);
    // The counters come last and are cut to what one message holds.
    char detail[100], tx[8], rx[8], missed[8];
    diagnostics(detail, sizeof(detail));
    displayCount(submittedRadio, tx);
    displayCount(importedRadio, rx);
    displayCount(drops(), missed);
    const char *channel = textReady ? channels.getName(settings.textChannel) : say("off", "desligado");
    if (portuguese)
        snprintf(text, sizeof(text),
                 "[bridge] %s\nBluetooth %u, Bitchat %u, pessoas %u\nLoRa %.11s saíram %s entraram %s perdidas %s\n"
                 "Economia %s, guardadas %u\n%.84s",
                 status(true), unsigned(bleConnections()), phones, people, channel, tx, rx, missed,
                 settings.economy ? "ligada" : "desligada", unsigned(kept() % 100), detail);
    else
        snprintf(text, sizeof(text),
                 "[bridge] %s\nBluetooth %u, Bitchat %u, people %u\nLoRa %.11s out "
                 "%s in %s lost %s\nSaver %s, kept %u\n%.84s",
                 status(), unsigned(bleConnections()), phones, people, channel, tx, rx, missed, settings.economy ? "on" : "off",
                 unsigned(kept() % 100), detail);
    replyToApp(text);
    const int prefix = snprintf(text, sizeof(text), "%s", REPLY_PREFIX);
    bleDescribe(text + prefix, sizeof(text) - prefix);
    replyToApp(text);
    if (!settings.enabled && storageReady && !resourceError)
        snprintf(text, sizeof(text), "%s",
                 say("[bridge] To turn it on, send: !bridge on", "[bridge] Para ligar, envie: !ponte on"));
    else if (hint()[0])
        snprintf(text, sizeof(text), "[bridge] %s", hint(portuguese));
    else if (!wasActive)
        snprintf(text, sizeof(text), say("[bridge] The bridge is not running: %s", "[bridge] A ponte não está funcionando: %s"),
                 status(portuguese));
    else if (!phones)
        snprintf(text, sizeof(text), "%s",
                 say("[bridge] No Bitchat app has talked to this radio. Open Bitchat nearby and wait 1 min. If it stays at "
                     "0, close this app and try again, or send: !bridge reset",
                     "[bridge] Nenhum app Bitchat falou com este rádio. Abra o Bitchat perto do rádio e espere 1 min. Se "
                     "continuar em 0, feche este app e tente de novo, ou envie: !ponte reset"));
    else if (!people)
        snprintf(text, sizeof(text), "%s",
                 say("[bridge] Bitchat is talking but nobody was accepted: see old, sig and fmt above.",
                     "[bridge] O Bitchat está falando, mas ninguém foi aceito: veja old, sig e fmt acima."));
    else
        snprintf(text, sizeof(text), "%s",
                 say("[bridge] Bitchat link OK. Send !bridge in Bitchat #mesh to test the way back.",
                     "[bridge] Ligação com o Bitchat OK. Envie !ponte no #mesh do Bitchat para testar a volta."));
    replyToApp(text);
}

// Self-test asked from Bitchat: seeing this answer proves both directions of
// the Bluetooth link.
void BitchatBridgeModule::answerBitchat(bool portuguese)
{
    char text[BITCHAT_TEXT_LIMIT + 1], tx[8], rx[8], missed[8];
    displayCount(submittedRadio, tx);
    displayCount(importedRadio, rx);
    displayCount(drops(), missed);
    const int size =
        snprintf(text, sizeof(text),
                 portuguese ? "%s%s. Telefones %u, pessoas %u. LoRa saíram %s, entraram %s, perdidas %s"
                            : "%s%s. Phones %u, people %u. LoRa out %s, in %s, lost %s",
                 REPLY_PREFIX, status(portuguese), unsigned(blePhones()), unsigned(runtime->peers->size()), tx, rx, missed);
    if (privateReply) {
        replyPrivately(text, std::min<size_t>(size, BITCHAT_TEXT_LIMIT));
        return;
    }
    if (!Throttle::isWithinTimespanMsAt(announcedAt, 5000, millis()))
        announce();
    originate(2, {reinterpret_cast<const uint8_t *>(text), std::min<size_t>(size, BITCHAT_TEXT_LIMIT)});
}

GuideMode BitchatBridgeModule::guideMode() const
{
    return !textReady ? GuideMode::NoLora : settings.reserved[1] ? GuideMode::OnlyPrefixed : GuideMode::AllText;
}

// The guide asked from Bitchat, for people who never see the radio's own app.
void BitchatBridgeModule::guideBitchat(bool portuguese)
{
    if (!privateReply && !Throttle::isWithinTimespanMsAt(announcedAt, 5000, millis()))
        announce();
    for (size_t line = 0; line < GUIDE_LINES; ++line) {
        char text[BITCHAT_TEXT_LIMIT + 1];
        const int size = snprintf(text, sizeof(text), "%s%s", REPLY_PREFIX, guideLine(portuguese, false, guideMode(), line));
        if (privateReply)
            replyPrivately(text, std::min<size_t>(size, BITCHAT_TEXT_LIMIT));
        else
            originate(2, {reinterpret_cast<const uint8_t *>(text), std::min<size_t>(size, BITCHAT_TEXT_LIMIT)});
    }
}

// What snprintf wrote, limited to the buffer.
static size_t fitted(int size, size_t capacity)
{
    return size < 0 || !capacity ? 0 : std::min<size_t>(size_t(size), capacity - 1);
}

void BitchatBridgeModule::tellBitchat(const char *text, size_t size, bool keep)
{
    if (!runtime || !identityReady)
        return;
    if (privateReply) {
        replyPrivately(text, size);
        return;
    }
    char line[BITCHAT_TEXT_LIMIT + 1];
    const size_t length = fitted(snprintf(line, sizeof(line), "%s%.*s", REPLY_PREFIX, int(size), text), sizeof(line));
    if (!Throttle::isWithinTimespanMsAt(announcedAt, 5000, millis()))
        announce();
    originate(2, {reinterpret_cast<const uint8_t *>(line), length}, keep);
}

size_t BitchatBridgeModule::peerLabel(const Peer &peer, char *out, size_t capacity, bool *marked) const
{
    size_t size = cleanLabel({reinterpret_cast<const uint8_t *>(peer.announcement.nickname.data()),
                              strnlen(peer.announcement.nickname.data(), peer.announcement.nickname.size())},
                             out, std::min(capacity, LABEL_LIMIT - 4));
    // Same rule as the Bitchat app: equal nicknames are told apart by the start of the peer ID.
    const bool mark = !size || runtime->peers->nicknameShared(peer);
    if (mark)
        size += snprintf(out + size, 6, "#%02x%02x", peer.id[0], peer.id[1]);
    if (marked)
        *marked = mark;
    return size;
}

bool BitchatBridgeModule::queueText(Bytes label, Bytes body)
{
    if (!runtime || !textReady || textConflict || textGuard() || runtime->radioQueue.size() >= RadioItem::QUEUE)
        return false;
    if (!label.size)
        return body.size && body.size <= LORA_TEXT_LIMIT && validUtf8(body) &&
               queueRadio(body, meshtastic_PortNum_TEXT_MESSAGE_APP, settings.textChannel);
    TextPlan plan;
    NativeText native;
    return planNativeText(label.size, body, plan) == Result::Ok && plan.count == 1 &&
           makeNativeText(label, body, plan, 0, native) == Result::Ok &&
           queueRadio(native.bytes(), meshtastic_PortNum_TEXT_MESSAGE_APP, settings.textChannel);
}

// Anyone nearby may ask, so answers are spaced out. The settings stay with the app attached to the radio:
// for those, Bitchat gets the state.
void BitchatBridgeModule::answerAsked(const BridgeRequest &asked, const Peer &peer, bool direct, uint32_t now)
{
    const bool portuguese = asked.portuguese;
    char text[BITCHAT_TEXT_LIMIT + 1];
    const size_t room = sizeof(text) - (sizeof(REPLY_PREFIX) - 1);
    size_t size = 0;
    if (asked.command == Command::Guide || asked.command == Command::GuidePt) {
        // In a private chat the guide goes to the one who asked, every time.
        if (privateReply || !Throttle::isWithinTimespanMsAt(guidedAt, 30000, now)) {
            if (!privateReply)
                guidedAt = now;
            guideBitchat(asked.command == Command::GuidePt);
        }
        return;
    }
    // A help request is not held back by someone else's question; it has its own spacing.
    // Only a request that can go out now; refusals wait like any other answer.
    const bool urgent = asked.command == Command::Sos && textReady && !textConflict && !textGuard() &&
                        runtime->radioQueue.size() < RadioItem::QUEUE &&
                        !(sosSent && Throttle::isWithinTimespanMsAt(sosAt, SOS_EVERY_MS, now));
    // A private chat has its own spacing (BridgePrivate.cpp).
    if (!urgent && !privateReply && Throttle::isWithinTimespanMsAt(repliedAt, 5000, now))
        return;
    if (!privateReply)
        repliedAt = now;
    char label[LABEL_LIMIT + 8];
    switch (asked.command) {
    case Command::Who:
    case Command::WhoPt:
        size = whoText(asked.command == Command::WhoPt, text, room);
        break;
    case Command::Battery:
        size = batteryText(portuguese, text, room);
        break;
    case Command::Radios:
        // The list says who the radio hears and when: it stays with the radio's own app.
        size = fitted(snprintf(text, room, "%s",
                               portuguese ? "Rádios: só no aplicativo do próprio rádio, por privacidade."
                                          : "Radios: only in the radio's own app, for privacy."),
                      room);
        break;
    case Command::Test:
        size = startRangeTest(portuguese, false, text, room);
        break;
    case Command::Sos:
        peerLabel(peer, label, sizeof(label));
        size = sos(asked, label, text, room);
        break;
    case Command::Note:
    case Command::NoteOff:
        if (asked.command == Command::Note && !noteArgument(asked)) {
            size = noteText(portuguese, text, room);
        } else if (!direct) {
            // Only someone next to the radio changes the note, not a phone further along the Bitchat mesh.
            size = fitted(snprintf(text, room, "%s",
                                   portuguese ? "Para trocar o recado, fique perto do rádio."
                                              : "To change the note, be next to the radio."),
                          room);
        } else if (noteChanged && Throttle::isWithinTimespanMsAt(noteAt, NOTE_CHANGE_MS, now)) {
            // Anyone nearby may change it; each change is a write to flash and goes to every phone again.
            size = fitted(snprintf(text, room, "%s",
                                   portuguese ? "O recado mudou há pouco; pode ser trocado de novo em 10 min."
                                              : "The note changed a moment ago; it can change again in 10 min."),
                          room);
        } else {
            peerLabel(peer, label, sizeof(label));
            const bool saved = setNote(asked, label);
            if (saved) {
                noteChanged = true;
                noteAt = now;
            }
            size =
                fitted(snprintf(text, room, "%s",
                                !saved ? (portuguese ? "Recado não guardado: erro de memória." : "Note not kept: storage error.")
                                : asked.command == Command::NoteOff ? (portuguese ? "Recado apagado." : "Note cleared.")
                                : portuguese                        ? "Recado guardado: quem chegar com o Bitchat o recebe."
                                                                    : "Note kept: whoever arrives with Bitchat gets it."),
                       room);
        }
        break;
    default:
        answerBitchat(portuguese);
        return;
    }
    tellBitchat(text, size);
}

size_t BitchatBridgeModule::batteryText(bool portuguese, char *out, size_t capacity) const
{
    if (!powerStatus || !powerStatus->getHasBattery() || powerStatus->getBatteryVoltageMv() <= 0)
        return fitted(
            snprintf(out, capacity, "%s",
                     portuguese ? "Bateria: este rádio não informa a carga." : "Battery: this radio does not report it."),
            capacity);
    const unsigned millivolts = unsigned(powerStatus->getBatteryVoltageMv());
    const int percent = std::min<int>(100, powerStatus->getBatteryChargePercent());
    return fitted(snprintf(out, capacity, portuguese ? "Bateria: %u,%02u V, cerca de %d%%." : "Battery: %u.%02u V, about %d%%.",
                           millivolts / 1000, millivolts % 1000 / 10, percent),
                  capacity);
}

static size_t ageText(uint32_t seconds, bool portuguese, char *out, size_t capacity)
{
    if (seconds < 60)
        return fitted(snprintf(out, capacity, "%s", portuguese ? "agora" : "now"), capacity);
    if (seconds < 3600)
        return fitted(snprintf(out, capacity, "%lu min", static_cast<unsigned long>(seconds / 60)), capacity);
    return fitted(snprintf(out, capacity, "%lu h", static_cast<unsigned long>(seconds / 3600)), capacity);
}

// "Casa Ana (direct, 5 min, 6.5 dB), Sul (2 hops, 1 h) +3": nodes heard over LoRa in the last day, the
// latest first. The signal is the one of the last packet, so it is shown for direct neighbours only.
size_t BitchatBridgeModule::radiosText(bool portuguese, char *out, size_t capacity) const
{
    static constexpr uint32_t DAY = 86400;
    // Without the time, a node heard days ago would look heard now.
    if (!getValidTime(RTCQualityDevice))
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "Rádios: o relógio deste rádio ainda não tem hora; tente depois."
                                          : "Radios: this radio's clock has no time yet; try later."),
                      capacity);
    struct Item {
        const meshtastic_NodeInfoLite *node;
        uint32_t ago;
    };
    static constexpr size_t MOST = 16;
    Item items[MOST];
    size_t found = 0, total = 0;
    for (size_t i = 0; i < nodeDB->getNumMeshNodes(); ++i) {
        const auto *node = nodeDB->getMeshNodeByIndex(i);
        if (!node || node->num == nodeDB->getNodeNum() || node->via_mqtt || !node->last_heard)
            continue;
        const uint32_t ago = sinceLastSeen(node);
        if (ago >= DAY)
            continue;
        ++total;
        size_t slot = found;
        if (found == MOST) {
            slot = 0;
            for (size_t j = 1; j < found; ++j)
                if (items[j].ago > items[slot].ago)
                    slot = j;
            if (items[slot].ago <= ago)
                continue;
        } else {
            ++found;
        }
        items[slot] = {node, ago};
    }
    if (!total)
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "Nenhum rádio foi ouvido no LoRa nas últimas 24 h."
                                          : "No radio was heard on LoRa in the last 24 h."),
                      capacity);
    std::sort(items, items + found, [](const Item &a, const Item &b) { return a.ago < b.ago; });
    size_t size = fitted(snprintf(out, capacity, "%s", portuguese ? "Rádios ouvidos: " : "Radios heard: "), capacity);
    const size_t head = size;
    size_t left = total;
    for (size_t i = 0; i < found; ++i) {
        const auto *node = items[i].node;
        char name[LABEL_LIMIT + 1], age[16], hops[16] = "", snr[16] = "", item[96];
        size_t nameSize = 0;
        if (node->has_user)
            nameSize = cleanLabel({reinterpret_cast<const uint8_t *>(node->user.long_name),
                                   strnlen(node->user.long_name, sizeof(node->user.long_name))},
                                  name, sizeof(name));
        if (!nameSize)
            snprintf(name, sizeof(name), "!%08lx", static_cast<unsigned long>(node->num));
        ageText(items[i].ago, portuguese, age, sizeof(age));
        if (node->has_hops_away && node->hops_away == 0)
            snprintf(hops, sizeof(hops), "%s, ", portuguese ? "direto" : "direct");
        else if (node->has_hops_away)
            snprintf(hops, sizeof(hops), "%u %s, ", unsigned(node->hops_away),
                     node->hops_away == 1 ? (portuguese ? "salto" : "hop") : (portuguese ? "saltos" : "hops"));
        if (node->has_hops_away && node->hops_away == 0) {
            char value[8];
            const float raw = node->snr;
            formatTenths(int16_t(raw * 10.0f + (raw < 0 ? -0.5f : 0.5f)), value, sizeof(value), portuguese);
            snprintf(snr, sizeof(snr), ", %s dB", value);
        }
        const size_t length =
            fitted(snprintf(item, sizeof(item), "%s%s (%s%s%s)", size > head ? ", " : "", name, hops, age, snr), sizeof(item));
        // room for this one and, if others stay out, for how many they are
        if (size + length + (left > 1 ? 5 : 0) >= capacity)
            break;
        memcpy(out + size, item, length);
        size += length;
        out[size] = 0;
        --left;
    }
    if (left && size + 5 < capacity)
        size += fitted(snprintf(out + size, capacity - size, " +%u", unsigned(left)), capacity - size);
    return size;
}

size_t BitchatBridgeModule::noteText(bool portuguese, char *out, size_t capacity) const
{
    if (!note.text[0])
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "Não há recado. Para deixar um: !ponte recado <texto>"
                                          : "No note. To leave one: !bridge note <text>"),
                      capacity);
    if (!note.author[0])
        return fitted(snprintf(out, capacity, "%s%s", portuguese ? "Recado: " : "Note: ", note.text), capacity);
    return fitted(snprintf(out, capacity, portuguese ? "Recado de %s: %s" : "Note from %s: %s", note.author, note.text),
                  capacity);
}

bool BitchatBridgeModule::setNote(const BridgeRequest &request, const char *author)
{
    Note next{};
    if (request.command == Command::Note) {
        if (!cleanText(request.argument, next.text, sizeof(next.text), sizeof(next.text) - 1))
            return false;
        cleanText({reinterpret_cast<const uint8_t *>(author), strlen(author)}, next.author, sizeof(next.author),
                  sizeof(next.author) - 1);
        next.portuguese = request.portuguese;
    }
    if (!storageReady || storage.putBytes("note", &next, sizeof(next)) != sizeof(next))
        return false;
    note = next;
    // A new note goes to everyone again.
    if (runtime)
        runtime->delivered = {};
    return true;
}

// The note goes to the arriving phone alone, after the bridge's announcement so the phone can check it,
// and with a TTL that keeps other phones from relaying it.
void BitchatBridgeModule::deliverNote(const Packet &packet, uint16_t source)
{
    const uint32_t now = millis();
    if (source == NO_LINK || !utc())
        return;
    auto *slot = &runtime->delivered[0];
    for (auto &entry : runtime->delivered) {
        if (entry.used && entry.peer == packet.sender) {
            slot = &entry;
            break;
        }
        if (slot->used && (!entry.used || int32_t(entry.at - slot->at) < 0))
            slot = &entry;
    }
    if (slot->used && slot->peer == packet.sender && Throttle::isWithinTimespanMsAt(slot->at, NOTE_EVERY_MS, now))
        return;
    char text[BITCHAT_TEXT_LIMIT + 1];
    const size_t prefix = fitted(snprintf(text, sizeof(text), "%s", REPLY_PREFIX), sizeof(text));
    const size_t size = prefix + noteText(note.portuguese, text + prefix, sizeof(text) - prefix);
    if (!Throttle::isWithinTimespanMsAt(announcedAt, 5000, now))
        announce();
    if (!sign(2, {reinterpret_cast<const uint8_t *>(text), size}, 1) || !bleSendTo(runtime->working.bytes(), source))
        return;
    ++originatedBle;
    *slot = {packet.sender, now, true};
}

// "-23.55052": five decimals, about a metre.
static size_t coordinate(int32_t tenMillionths, char *out, size_t capacity)
{
    const uint32_t magnitude = tenMillionths < 0 ? uint32_t(-int64_t(tenMillionths)) : uint32_t(tenMillionths);
    return fitted(snprintf(out, capacity, "%s%lu.%05lu", tenMillionths < 0 ? "-" : "",
                           static_cast<unsigned long>(magnitude / 10000000),
                           static_cast<unsigned long>(magnitude % 10000000 / 100)),
                  capacity);
}

size_t BitchatBridgeModule::sos(const BridgeRequest &request, const char *who, char *out, size_t capacity)
{
    const bool portuguese = request.portuguese;
    const uint32_t now = millis();
    if (!runtime || !wasActive || !textReady || textConflict)
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "SOS não enviado: esta ponte não está ligada ao LoRa."
                                          : "SOS not sent: this bridge is not on LoRa."),
                      capacity);
    if (sosSent && Throttle::isWithinTimespanMsAt(sosAt, SOS_EVERY_MS, now)) {
        const unsigned left = unsigned((SOS_EVERY_MS - uint32_t(now - sosAt) + 59999) / 60000);
        return fitted(snprintf(out, capacity,
                               portuguese ? "SOS já enviado há pouco; pode ser repetido em %u min."
                                          : "SOS sent a moment ago; it can be repeated in %u min.",
                               left),
                      capacity);
    }
    char said[81], where[40] = "", body[LORA_TEXT_LIMIT], label[LABEL_LIMIT + 1];
    if (!cleanText(request.argument, said, sizeof(said), sizeof(said) - 1))
        snprintf(said, sizeof(said), "%s", portuguese ? "pedido de socorro" : "help needed");
    // The position goes out as precisely as this channel shares positions, and not at all where it shares none.
    const auto *self = nodeDB->getMeshNode(nodeDB->getNodeNum());
    const auto &channel = channels.getByIndex(settings.textChannel);
    const uint32_t precision = channel.settings.has_module_settings ? channel.settings.module_settings.position_precision : 0;
    bool located = self && self->has_position && (self->position.latitude_i || self->position.longitude_i) && precision;
    if (located) {
        int32_t latitude = self->position.latitude_i, longitude = self->position.longitude_i;
        if (precision < 32) {
            latitude = int32_t((uint32_t(latitude) & (UINT32_MAX << (32 - precision))) + (1u << (31 - precision)));
            longitude = int32_t((uint32_t(longitude) & (UINT32_MAX << (32 - precision))) + (1u << (31 - precision)));
        }
        char lat[16], lon[16];
        coordinate(latitude, lat, sizeof(lat));
        coordinate(longitude, lon, sizeof(lon));
        snprintf(where, sizeof(where), " (%s, %s)", lat, lon);
    }
    const size_t bodySize = fitted(snprintf(body, sizeof(body), "SOS: %s%s", said, where), sizeof(body));
    const size_t labelSize = cleanLabel({reinterpret_cast<const uint8_t *>(who), strlen(who)}, label, sizeof(label));
    if (!queueText({reinterpret_cast<const uint8_t *>(label), labelSize}, {reinterpret_cast<const uint8_t *>(body), bodySize}))
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "SOS não enviado: o LoRa está ocupado; tente de novo em instantes."
                                          : "SOS not sent: LoRa is busy; try again shortly."),
                      capacity);
    sosSent = true;
    sosAt = now;
    return fitted(snprintf(out, capacity, "%s",
                           located
                               ? (portuguese ? "SOS enviado ao LoRa, com a posição do rádio."
                                             : "SOS sent to LoRa, with the radio's position.")
                               : (portuguese ? "SOS enviado ao LoRa, sem posição: o rádio não a tem ou o canal não a compartilha."
                                             : "SOS sent to LoRa, without a position: none known, or the channel shares none.")),
                  capacity);
}

size_t BitchatBridgeModule::startRangeTest(bool portuguese, bool fromApp, char *out, size_t capacity)
{
    const uint32_t now = millis();
    if (!runtime || !wasActive || !textReady || textConflict)
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "Teste não enviado: esta ponte não está ligada ao LoRa."
                                          : "Test not sent: this bridge is not on LoRa."),
                      capacity);
    if (rangeTest.pending)
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "Já há um teste em curso; o resultado sai em até 2 min."
                                          : "A test is already running; results come within 2 min."),
                      capacity);
    const uint16_t id = uint16_t(1000 + esp_random() % 9000);
    char body[24];
    const size_t bodySize = fitted(snprintf(body, sizeof(body), "%s%04u", TEST_MARK, unsigned(id)), sizeof(body));
    if (!queueText({}, {reinterpret_cast<const uint8_t *>(body), bodySize}))
        return fitted(snprintf(out, capacity, "%s",
                               portuguese ? "Teste não enviado: o LoRa está ocupado; tente de novo em instantes."
                                          : "Test not sent: LoRa is busy; try again shortly."),
                      capacity);
    rangeTest.id = id;
    rangeTest.at = now;
    rangeTest.pending = true;
    rangeTest.fromApp = fromApp;
    rangeTest.privately = !fromApp && privateReply;
    if (privateReply)
        rangeTest.asker = privateReply->peer;
    rangeTest.portuguese = portuguese;
    rangeTest.channel = appChannel;
    rangeTest.answers = 0;
    return fitted(snprintf(out, capacity,
                           portuguese ? "Teste %04u enviado ao LoRa. As pontes que o ouvirem respondem; resultado em até 2 min."
                                      : "Test %04u sent to LoRa. Bridges that hear it answer; results within 2 min.",
                           unsigned(id)),
                  capacity);
}

// A probe from another bridge is answered once with how it arrived; an answer to this radio's probe is
// reported to whoever asked for it.
void BitchatBridgeModule::rangeTestHeard(Bytes name, uint16_t id, bool answer, int16_t theirSnr, int16_t snrTenths)
{
    const uint32_t now = millis();
    char label[LABEL_LIMIT + 1];
    size_t labelSize = cleanLabel(name, label, sizeof(label));
    if (!labelSize)
        labelSize = fitted(snprintf(label, sizeof(label), "mesh"), sizeof(label));
    noteHeard(label, labelSize);
    char heard[8], back[8];
    if (!answer) {
        if (rangeTest.pending && id == rangeTest.id)
            return;
        if (rangeTest.answered &&
            (rangeTest.answeredId == id || Throttle::isWithinTimespanMsAt(rangeTest.answeredAt, 20000, now)) &&
            Throttle::isWithinTimespanMsAt(rangeTest.answeredAt, TEST_WAIT_MS, now))
            return;
        char body[48];
        formatTenths(snrTenths, heard, sizeof(heard), false);
        const size_t bodySize =
            fitted(snprintf(body, sizeof(body), "%s%04u ouvido %s dB", TEST_MARK, unsigned(id), heard), sizeof(body));
        if (queueText({}, {reinterpret_cast<const uint8_t *>(body), bodySize})) {
            rangeTest.answered = true;
            rangeTest.answeredId = id;
            rangeTest.answeredAt = now;
        }
        return;
    }
    if (!rangeTest.pending || id != rangeTest.id)
        return;
    ++rangeTest.answers;
    // a shorter name keeps the whole result in one Bitchat message
    char shortName[21];
    if (!cleanLabel(name, shortName, sizeof(shortName)))
        snprintf(shortName, sizeof(shortName), "%s", "mesh");
    formatTenths(theirSnr, heard, sizeof(heard), rangeTest.portuguese);
    formatTenths(snrTenths, back, sizeof(back), rangeTest.portuguese);
    char text[BITCHAT_TEXT_LIMIT];
    snprintf(text, sizeof(text),
             rangeTest.portuguese ? "Teste %04u: %s ouviu com %s dB; a volta chegou com %s dB."
                                  : "Test %04u: %s heard it at %s dB; the answer came at %s dB.",
             unsigned(id), shortName, heard, back);
    reportRangeTest(text);
}

void BitchatBridgeModule::reportRangeTest(const char *text)
{
    if (rangeTest.fromApp) {
        char line[LORA_TEXT_LIMIT + 1];
        snprintf(line, sizeof(line), "%s%s", REPLY_PREFIX, text);
        const uint8_t asked = appChannel;
        appChannel = rangeTest.channel;
        replyToApp(line);
        appChannel = asked;
    } else if (rangeTest.privately) {
        // Back to the private chat it was asked in; never to the public one.
        PrivateSession *session = runtime ? privateSession(rangeTest.asker, millis(), false) : nullptr;
        if (session && session->ready) {
            privateReply = session;
            tellBitchat(text, strlen(text));
            privateReply = nullptr;
        }
    } else {
        tellBitchat(text, strlen(text));
    }
}

// Low battery is told to the phones nearby once, and again only after the radio was charged.
void BitchatBridgeModule::watchBattery(uint32_t now)
{
    if (Throttle::isWithinTimespanMsAt(batteryAt, 60000, now))
        return;
    batteryAt = now;
    if (!powerStatus || !powerStatus->getHasBattery())
        return;
    const int millivolts = powerStatus->getBatteryVoltageMv();
    if (millivolts > BATTERY_RECOVERED_MV || powerStatus->getIsCharging()) {
        batteryWarned = false;
        return;
    }
    // without a clock the warning could not be signed; it waits for one
    if (batteryWarned || millivolts < 2500 || millivolts >= BATTERY_LOW_MV || !bleListeners() || !utc())
        return;
    char text[BITCHAT_TEXT_LIMIT];
    const size_t size = fitted(snprintf(text, sizeof(text), "Bateria baixa / Battery low: %u,%02u V", unsigned(millivolts / 1000),
                                        unsigned(millivolts % 1000 / 10)),
                               sizeof(text));
    tellBitchat(text, size);
    batteryWarned = true;
}

void BitchatBridgeModule::reject(Result result)
{
    if (result != Result::Ok && result != Result::Incomplete)
        ++rejected[static_cast<size_t>(result)];
}
uint32_t BitchatBridgeModule::drops() const
{
    // Duplicates and policy refusals are normal mesh traffic, not lost messages.
    return bleDrops() + lost;
}

bool BitchatBridgeModule::seen(const Digest &id) const
{
    const uint64_t now = utc();
    for (const auto &entry : journal)
        // (An entry from a clock that was ahead, then corrected, counts only while within the freshness window.)
        if (entry.utc && std::equal(entry.id.begin(), entry.id.end(), id.begin()) &&
            (entry.utc > now ? entry.utc - now <= FRESHNESS_MS : now - entry.utc < JOURNAL_MS))
            return true;
    return false;
}

bool BitchatBridgeModule::record(const Digest &id, bool persist)
{
    const uint64_t now = utc();
    if (!storageReady || !now || seen(id))
        return false;
    // A full journal gives up its oldest entry (first one dated ahead of the clock, from a time later corrected):
    // refusing new messages would silence the bridge.
    const auto age = [now](uint64_t at) { return at > now + FRESHNESS_MS ? UINT64_MAX : at > now ? 0 : now - at; };
    size_t slot = 0;
    for (size_t i = 1; i < journal.size(); ++i)
        if (age(journal[i].utc) > age(journal[slot].utc))
            slot = i;
    auto &entry = journal[slot];
    std::copy_n(id.begin(), entry.id.size(), entry.id.begin());
    entry.utc = now;
    // Text kept for an absent phone is remembered in memory only: nothing is written to flash for nobody.
    if (!persist)
        return true;
    char key[8];
    snprintf(key, sizeof(key), "j%02u", unsigned(slot));
    if (storage.putBytes(key, &entry, sizeof(entry)) == sizeof(entry))
        return true;
    storageReady = false;
    advertisingChanged = true;
    return false;
}

// Two messages in the same instant still need distinct timestamps; a corrected clock must not keep an old lead.
uint64_t BitchatBridgeModule::nextTimestamp()
{
    uint64_t timestamp = utc();
    if (lastOriginTimestamp >= timestamp && lastOriginTimestamp - timestamp < 1000)
        timestamp = lastOriginTimestamp + 1;
    lastOriginTimestamp = timestamp;
    return timestamp;
}

bool BitchatBridgeModule::sign(uint8_t type, Bytes payload, uint8_t ttl)
{
    if (!identityReady || !utc()) {
        reject(Result::NoClock);
        return false;
    }
    const uint64_t timestamp = nextTimestamp();
    if (encode(type, ownId, nullptr, timestamp, ttl, payload, {}, runtime->working) != Result::Ok ||
        signingBytes(runtime->working.bytes(), runtime->canonical) != Result::Ok)
        return false;
    std::array<uint8_t, 64> signature;
    Ed25519::sign(signature.data(), identity.data(), signingPublic.data(), runtime->canonical.data.data(),
                  runtime->canonical.size);
    // Not kept in the cache of frames seen: what comes back with this bridge's own ID is dropped before it, so
    // a full cache never stops the bridge from speaking.
    return encode(type, ownId, nullptr, timestamp, ttl, payload, {signature.data(), signature.size()}, runtime->working) ==
           Result::Ok;
}

void BitchatBridgeModule::originate(uint8_t type, Bytes payload, bool keep)
{
    if (!sign(type, payload, 7))
        return;
    // Kept even with nobody listening: the phone that arrives later asks for what it lacks.
    if (keep && BITCHAT_HISTORY_ENTRIES && allocateBuffer(runtime->history))
        runtime->history->keep(crypto, runtime->working.bytes());
    if (!bleBroadcast(runtime->working.bytes()))
        reject(Result::Full);
    else
        ++originatedBle;
}

void BitchatBridgeModule::noteHeard(const char *name, size_t size)
{
    const uint32_t now = millis();
    auto *slot = &runtime->heard[0];
    for (auto &entry : runtime->heard) {
        if (entry.used && strlen(entry.name.data()) == size && !memcmp(entry.name.data(), name, size)) {
            slot = &entry;
            break;
        }
        // otherwise a free place, or the one heard longest ago
        if (slot->used && (!entry.used || int32_t(entry.at - slot->at) < 0))
            slot = &entry;
    }
    slot->name.fill(0);
    memcpy(slot->name.data(), name, std::min(size, slot->name.size() - 1));
    slot->at = now;
    slot->used = true;
}

size_t BitchatBridgeModule::heardNames(char *out, size_t capacity) const
{
    const uint32_t now = millis();
    std::array<bool, 12> listed{};
    size_t size = 0, left = 0;
    for (const auto &entry : runtime->heard)
        left += entry.used && Throttle::isWithinTimespanMsAt(entry.at, uint32_t(HISTORY_MS), now);
    out[0] = 0;
    while (left) {
        const Runtime::Heard *latest = nullptr;
        size_t index = 0;
        for (size_t i = 0; i < runtime->heard.size(); ++i) {
            const auto &entry = runtime->heard[i];
            if (!listed[i] && entry.used && Throttle::isWithinTimespanMsAt(entry.at, uint32_t(HISTORY_MS), now) &&
                (!latest || int32_t(entry.at - latest->at) > 0)) {
                latest = &entry;
                index = i;
            }
        }
        // room for this name, its separator and, if others stay out, the count of them
        const size_t need = strlen(latest->name.data()) + (size ? 2 : 0), tail = left > 1 ? 4 : 0;
        if (size + need + tail >= capacity)
            break;
        size += snprintf(out + size, capacity - size, "%s%s", size ? ", " : "", latest->name.data());
        listed[index] = true;
        --left;
    }
    if (left && size + 4 < capacity)
        size += snprintf(out + size, capacity - size, " +%u", unsigned(left));
    return size;
}

size_t BitchatBridgeModule::whoText(bool portuguese, char *out, size_t capacity) const
{
    const size_t size = snprintf(out, capacity, "%s", portuguese ? "No LoRa, últimas 6 h: " : "On LoRa, last 6 h: ");
    if (!runtime || !heardNames(out + size, capacity - size))
        return snprintf(out, capacity, "%s",
                        portuguese ? "Ninguém foi ouvido no LoRa nas últimas 6 h." : "Nobody was heard on LoRa in the last 6 h.");
    return strlen(out);
}

size_t BitchatBridgeModule::kept() const
{
    return runtime && runtime->history ? runtime->history->count(utc()) : 0;
}

// A phone says what public messages it holds; the kept ones it lacks go back to it alone, a few at a
// time, the newest first. It asks again every few seconds, so the rest follows.
void BitchatBridgeModule::answerSync(const Packet &packet, uint16_t source)
{
    static constexpr size_t BURST = 3;
    const uint32_t now = millis();
    SyncRequest request;
    if (!runtime->history || source == NO_LINK || !utc() || (packet.addressed() && packet.recipient != ownId) ||
        decodeSyncRequest(packet.payload, request) != Result::Ok)
        return;
    // One answer per phone every five seconds; the table keeps the phones that asked last.
    auto *slot = &runtime->asked[0];
    for (auto &entry : runtime->asked) {
        if (entry.link == source) {
            slot = &entry;
            break;
        }
        if (slot->link != NO_LINK && (entry.link == NO_LINK || int32_t(entry.at - slot->at) < 0))
            slot = &entry;
    }
    if (slot->link == source && Throttle::isWithinTimespanMsAt(slot->at, 5000, now))
        return;
    *slot = {source, now};
    size_t cursor = 0;
    for (size_t sent = 0; sent < BURST && runtime->history->next(crypto, request, utc(), cursor, runtime->working);)
        if (bleSendTo(runtime->working.bytes(), source))
            ++sent;
        else
            break;
}

void BitchatBridgeModule::announce()
{
    const uint32_t now = millis();
    // One signature at most every few seconds, whatever asks for it: a device that keeps subscribing and leaving
    // gets the one already signed (see work()).
    if (!utc() || (runtime->announceSize && Throttle::isWithinTimespanMsAt(runtime->announceSignedAt, ANNOUNCE_SPACING_MS, now)))
        return;
    std::array<uint8_t, 150> payload{};
    char name[24];
    snprintf(name, sizeof(name), "LoRa bridge %04lx", static_cast<unsigned long>(nodeDB->getNodeNum() & 0xffff));
    size_t length = strlen(name);
    payload[0] = 1;
    payload[1] = length;
    std::copy_n(reinterpret_cast<uint8_t *>(name), length, payload.begin() + 2);
    size_t offset = length + 2;
    payload[offset++] = 2;
    payload[offset++] = 32;
    std::copy(noisePublic.begin(), noisePublic.end(), payload.begin() + offset);
    offset += 32;
    payload[offset++] = 3;
    payload[offset++] = 32;
    std::copy(signingPublic.begin(), signingPublic.end(), payload.begin() + offset);
    offset += 32;
    if (textReady) {
        payload[offset++] = 0x7f;
        payload[offset++] = GATEWAY_PROOF;
        makeGatewayProof(crypto, ownId, nodeDB->getNodeNum(), textKey.data(), payload.data() + offset);
        offset += GATEWAY_PROOF;
    }
    if (!sign(1, {payload.data(), offset}, 7))
        return;
    announcedAt = runtime->announceSignedAt = now;
    runtime->announceSize = 0;
    if (runtime->working.size <= runtime->announceFrame.size()) {
        std::copy_n(runtime->working.data.begin(), runtime->working.size, runtime->announceFrame.begin());
        runtime->announceSize = uint16_t(runtime->working.size);
    }
    // Every settled link hears this one, the newly settled ones included.
    bleWelcomed(NO_LINK);
    if (!bleBroadcast(runtime->working.bytes()))
        reject(Result::Full);
    else
        ++originatedBle;
}

bool BitchatBridgeModule::queueRadio(Bytes payload, uint16_t port, uint8_t channel)
{
    if (payload.size > 233)
        return false;
    RadioItem item;
    item.size = payload.size;
    item.port = port;
    item.channel = channel;
    item.queuedAt = millis();
    std::copy_n(payload.data, payload.size, item.payload.begin());
    if (runtime->radioQueue.push(item))
        return true;
    reject(Result::Full);
    return false;
}

void BitchatBridgeModule::queueTunnel(Bytes frame, const Digest &id, bool persistent)
{
    // Larger frames cannot finish within current freshness and airtime limits.
    if (frame.size > 512) {
        reject(Result::Oversize);
        return;
    }
    size_t count = (frame.size + TUNNEL_CHUNK - 1) / TUNNEL_CHUNK;
    if (runtime->radioQueue.size() + count > RadioItem::QUEUE) {
        reject(Result::Full);
        return;
    }
    if (persistent && !record(id))
        return;
    TunnelIdentity envelope;
    envelope.domain = tunnelDomain;
    envelope.origin = nodeDB->getNodeNum();
    envelope.boot = bootId;
    envelope.sequence = ++sequence;
    for (size_t i = 0; i < count; ++i) {
        std::array<uint8_t, TUNNEL_MAX_FRAGMENT> fragment;
        size_t length = 0;
        Result result =
            encodeTunnelFragment(crypto, frame, envelope, tunnelKey.data(), i, fragment.data(), fragment.size(), length);
        if (result != Result::Ok) {
            reject(result);
            return;
        }
        queueRadio({fragment.data(), length}, meshtastic_PortNum_PRIVATE_APP, settings.tunnelChannel);
    }
}

// Returns true when the frame cost a signature check, so the caller can pace the next one.
bool BitchatBridgeModule::handleFrame(Bytes frame, uint16_t source, bool fromTunnel, uint8_t slot)
{
    const uint32_t now = millis();
    Packet packet;
    Result result = decode(frame, packet);
    if (result != Result::Ok) {
        reject(result);
        return false;
    }
    if (packet.type == 0x20) {
        if (!allocateBuffer(runtime->fragments)) {
            reject(Result::Full);
            ++lost;
            return false;
        }
        result = runtime->fragments->accept(packet, now, runtime->assembled);
        if (result != Result::Ok) {
            reject(result);
            return false;
        }
        frame = runtime->assembled.bytes();
        if (decode(frame, packet) != Result::Ok)
            return false;
    }
    if (packet.type == 0x21 && packet.sender != ownId && !packet.replay() && !fromTunnel) {
        answerSync(packet, source);
        return false;
    }
    if (packet.sender == ownId || packet.type == 0x21 || packet.replay()) {
        reject(Result::Policy);
        return false;
    }
    if (!fromTunnel)
        adoptPeerClock(frame, packet, source);
    Digest id;
    result = packetDigest(crypto, frame, id);
    // Every phone relays what it hears, so most arrivals are copies: drop them before the signature check.
    if (result == Result::Ok && runtime->dedup->contains(id, now, DEDUP_MS))
        result = Result::Duplicate;
    // Each Bluetooth place has its own share of new frames, kept when a phone reconnects: one device cannot push
    // everyone else's frames out of the cache. A share is drawn only by a frame that is taken.
    static_assert(std::tuple_size<decltype(Runtime::linkShares)>::value >= BLE_PLACES &&
                      std::tuple_size<decltype(Runtime::opaqueShares)>::value > BLE_PLACES &&
                      std::tuple_size<decltype(Peer::claims)>::value > BLE_PLACES,
                  "a share for each Bluetooth place, and one more for the tunnel where it has one");
    auto *share = !fromTunnel && slot < runtime->linkShares.size() ? &runtime->linkShares[slot] : nullptr;
    if (result == Result::Ok && share && !share->available(now, LINK_BURST, LINK_REFILL_MS))
        result = Result::Full;
    if (result != Result::Ok) {
        reject(result);
        return false;
    }
    Peer *peer = nullptr;
    const uint16_t directLink = !fromTunnel && packet.ttl == 7 ? source : NO_LINK;
    result = runtime->peers->authenticate(crypto, frame, utc(), now, peer, directLink, bleOpenedAt(directLink));
    if (result == Result::Ok && !peer)
        result = Result::Unauthenticated;
    if (result != Result::Ok) {
        reject(result);
        return true;
    }
    // Per sender too, before the cache. A frame without a signature only names its sender, so it draws on a
    // share of its own: frames that claim a phone cannot crowd out what the phone signs, nor the link that relays
    // them. That share is kept per Bluetooth place: anyone may name a phone, and frames that do so through another
    // link do not use up what the phone sends through its own.
    auto &claims = peer->claims[std::min<size_t>(fromTunnel ? 0xff : slot, peer->claims.size() - 1)];
    if (packet.signedPacket() ? !peer->traffic.admit(now, 30) : !claims.admit(now, CLAIM_BURST, CLAIM_REFILL_MS)) {
        reject(Result::Full);
        ++lost;
        return true;
    }
    if (share)
        share->admit(now, LINK_BURST, LINK_REFILL_MS);
    runtime->dedup->insert(id, now, DEDUP_MS);
    ++acceptedBle;
    uint32_t other = 0;
    // Two bridges on one channel would duplicate every text: the higher node number stands by.
    // (Not again for half an hour after a standby whose other bridge never carried the text: anyone with the key
    // of a public channel can write the proof.)
    if (!fromTunnel && textReady && packet.type == 1 &&
        gatewayProofNode(crypto, packet, nodeDB->getNodeNum(), textKey.data(), other) && other < nodeDB->getNodeNum() &&
        !(conflictRefusedAt && Throttle::isWithinTimespanMsAt(conflictRefusedAt, STANDBY_REFUSED_MS, now))) {
        textConflict = true;
        conflictAt = now;
    }
    // Addressed to this bridge: a private chat, from a phone nearby only. Never passed on, never tunneled.
    if (packet.directed() && packet.recipient == ownId) {
        if (!fromTunnel && (packet.type == 0x10 || packet.type == 0x11))
            privateFrame(packet, *peer, source, now);
        return true;
    }
    if (fromTunnel && packet.type != 1 && !record(id)) {
        reject(Result::Duplicate);
        return true;
    }
    if (relay(frame, runtime->working) == Result::Ok) {
        if (bleBroadcast(runtime->working.bytes(), source))
            ++forwardedBle;
    }
    if (fromTunnel)
        return true;
    if (packet.type == 1 && !peer->announcement.gateway) {
        rememberAnnounce(packet, frame);
        // Here, on this radio's Bluetooth side (tunneled frames returned above). Whether it is directly on a link
        // of its own, the peer table decided.
        peer->localAt = now ? now : 1;
        // Announcing itself directly on another link than its private chat's: the phone reconnected, and its old
        // link number may be another phone's now.
        if (packet.ttl == 7 && source != NO_LINK)
            privateLinkSeen(packet.sender, source);
        // A phone with LoRa mail waiting: the bridge opens the private chat to deliver it.
        phoneArrived(packet.sender, now);
    }
    // A phone that arrives, announcing itself directly to this radio, is given the house note.
    if (packet.type == 1 && packet.ttl == 7 && note.text[0] && !peer->announcement.gateway)
        deliverNote(packet, source);
    const bool publicMessage = packet.type == 2 && !packet.addressed();
    // The text as typed: the app compresses 100 bytes or more. Commands, prefixes, the standby check and the
    // export all read this, never the payload. Longer than three LoRa messages, it is not read at all.
    std::unique_ptr<std::array<uint8_t, PUBLIC_TEXT_LIMIT>> inflated;
    Bytes said = packet.payload;
    bool readable = !publicMessage || !packet.compressed();
    if (!readable && allocateBuffer(inflated))
        readable = messageText(packet, inflated->data(), inflated->size(), said);
    if (!readable)
        said = {};
    BridgeRequest asked;
    if (publicMessage && readable)
        parseBridgeCommand(said, asked);
    if (asked.command != Command::None) {
        answerAsked(asked, *peer, packet.ttl == 7 && source != NO_LINK, now);
        return true;
    }
    // A Cashu token travels whole by its own way, or not at all: never as text, never in pieces.
    if (publicMessage && !peer->announcement.gateway && carryCashu(packet, frame, *peer, id))
        return true;
    // Like any phone that stays in the house, the bridge keeps what it heard for whoever arrives later. The
    // newcomer shows a message only if it has met the author before: the app accepts a peer's announce for
    // fifteen minutes and then relies on the identities it remembers.
    if (publicMessage && !startsWith(said, TUNNEL_PREFIX) && BITCHAT_HISTORY_ENTRIES && allocateBuffer(runtime->history))
        runtime->history->keep(crypto, frame);
    if (textReady && publicMessage && !readable) {
        // Too long for three LoRa messages (or no memory to read it): it stays with the phones.
        if (!settings.reserved[1]) {
            reject(inflated ? Result::Oversize : Result::Full);
            ++lost;
        }
        return true;
    }
    if (textReady && publicMessage && !startsWith(said, TUNNEL_PREFIX) &&
        (!settings.reserved[1] || startsWith(said, LORA_PREFIX))) {
        exportText(packet, said, *peer, id);
        return true;
    }
    if (tunnelReady) {
        const bool publicText =
            publicMessage && readable && startsWith(said, TUNNEL_PREFIX) && said.size <= TUNNEL_TEXT_LIMIT && validUtf8(said);
        const bool opaque = settings.privateTunnel && (packet.type == 0x10 || packet.type == 0x11 || packet.type == 0x25 ||
                                                       packet.type == 0x24 || packet.type == 0x26 || packet.type == 0x27);
        const bool presence = packet.type == 1 && peer->presence.admit(now, 30000);
        auto &share = opaque ? runtime->opaqueShares[std::min<size_t>(slot, runtime->opaqueShares.size() - 1)] : peer->lora;
        if (presence || ((publicText || opaque) && share.admit(now, 4, opaque ? 1000 : 10000))) {
            if (relay(frame, runtime->working) == Result::Ok && (presence || !seen(id)))
                queueTunnel(runtime->working.bytes(), id, !presence);
        }
    }
    return true;
}

void BitchatBridgeModule::exportText(const Packet &packet, Bytes said, Peer &peer, const Digest &id)
{
    Bytes body;
    char label[LABEL_LIMIT + 8];
    size_t labelSize = 0;
    Result result;
    if (peer.announcement.gateway) {
        // Text from a bridge of this network already came from LoRa: sending it back would loop. What a
        // bridge of the other network brought crosses to this one, once, under the name of who posted it too:
        // anyone can claim to be that bridge.
        char poster[LABEL_LIMIT + 8];
        const size_t posterSize = peerLabel(peer, poster, sizeof(poster));
        result = link ? foreignTextForLoRa(packet, said, {reinterpret_cast<const uint8_t *>(poster), posterSize}, label,
                                           sizeof(label), labelSize, body)
                      : Result::Policy;
    } else {
        result = publicTextForLoRa(packet, said, body);
    }
    // A token never goes to LoRa as text, whoever brought it: only whole, by the payment tunnel.
    if (result == Result::Ok && mentionsCashu(said))
        result = Result::Policy;
    if (result == Result::Ok && seen(id))
        result = Result::Duplicate;
    // Only text that would go, from a phone right here (which the other bridge hears too): the other bridge
    // should carry it, so its start must show up on LoRa soon (see accept()).
    if (result == Result::Ok && textConflict) {
        if (!standbyCheck && body.size && packet.ttl == 7 && !peer.announcement.gateway) {
            // Kept as the other bridge sends it: cut between characters, line breaks as spaces (makeNativeText).
            size_t size = std::min(body.size, standbyBody.size());
            while (size && size < body.size && (body.data[size] & 0xc0) == 0x80)
                --size;
            std::copy_n(body.data, size, standbyBody.begin());
            plainLine(reinterpret_cast<char *>(standbyBody.data()), size);
            standbyBodySize = uint8_t(size);
            standbyCheck = true;
            standbyCheckAt = millis();
        }
        result = Result::Policy;
    }
    if (result != Result::Ok) {
        reject(result);
        return;
    }
    if (!peer.announcement.gateway)
        labelSize = peerLabel(peer, label, sizeof(label));
    TextPlan plan;
    result = planNativeText(labelSize, body, plan);
    if (result == Result::Ok && (textGuard() || runtime->radioQueue.size() + plan.count > RadioItem::QUEUE ||
                                 !peer.lora.admit(millis(), 6, settings.economy ? 30000 : 6000) || !record(id)))
        result = Result::Full;
    if (result != Result::Ok) {
        reject(result);
        ++lost;
        return;
    }
    for (size_t part = 0; part < plan.count; ++part) {
        NativeText native;
        if (makeNativeText({reinterpret_cast<const uint8_t *>(label), labelSize}, body, plan, part, native) == Result::Ok)
            queueRadio(native.bytes(), meshtastic_PortNum_TEXT_MESSAGE_APP, settings.textChannel);
    }
}

bool BitchatBridgeModule::wantPacket(const meshtastic_MeshPacket *packet)
{
    // Text is always read so the self-test answers even while the bridge is off
    // or waiting.
    return packet->decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP ||
           (settings.enabled && runtime && wasActive && packet->decoded.portnum == meshtastic_PortNum_PRIVATE_APP);
}

ProcessMessage BitchatBridgeModule::handleReceived(const meshtastic_MeshPacket &packet)
{
    struct Call {
        BitchatBridgeModule *self;
        const meshtastic_MeshPacket *packet;
        ProcessMessage result;
    } call{this, &packet, ProcessMessage::CONTINUE};
    onLargeStack(
        [](void *argument) {
            auto *c = static_cast<Call *>(argument);
            c->result = c->self->accept(*c->packet);
        },
        &call);
    return call.result;
}

ProcessMessage BitchatBridgeModule::accept(const meshtastic_MeshPacket &packet)
{
    if (!wantPacket(&packet) || packet.via_mqtt || packet.which_payload_variant != meshtastic_MeshPacket_decoded_tag)
        return ProcessMessage::CONTINUE;
    Bytes payload{packet.decoded.payload.bytes, packet.decoded.payload.size};
    // Cashu payments between bridges: parts and wants on the text channel, answers also as direct messages.
    if (packet.decoded.portnum == meshtastic_PortNum_PRIVATE_APP && payDatagram(payload) && !isFromUs(&packet)) {
        const bool direct = packet.to == nodeDB->getNodeNum();
        if (settings.enabled && runtime && wasActive && identityReady && utc() && (direct || packet.to == NODENUM_BROADCAST)) {
            refreshChannels();
            if (textReady && !textConflict && (direct || packet.channel == settings.textChannel))
                payData(getFrom(&packet), direct, packet.pki_encrypted, payload);
        }
        return ProcessMessage::CONTINUE;
    }
    // A direct message to this node: perhaps an answer for a Bitchat phone (stage 2). The owner's app gets it as
    // always.
    if (packet.to == nodeDB->getNodeNum() && packet.from != 0 && !isFromUs(&packet) &&
        packet.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP) {
        if (settings.enabled && runtime && wasActive && identityReady && utc())
            directFromLoRa(getFrom(&packet), payload, packet.pki_encrypted, packet.decoded.emoji != 0, packet.decoded.reply_id);
        return ProcessMessage::CONTINUE;
    }
    if (packet.to != NODENUM_BROADCAST)
        return ProcessMessage::CONTINUE;
    if (packet.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP) {
        BridgeRequest request;
        // Only the attached app's text has from 0; a packet on the air may carry this radio's own number.
        const bool fromApp = packet.from == 0;
        // From another radio, a note or a help request is someone's text, and goes on to Bitchat as such.
        if (parseBridgeCommand(payload, request) &&
            (fromApp ||
             (request.command != Command::Sos && request.command != Command::Note && request.command != Command::NoteOff))) {
            // Answered on the next tick, and only to the app attached to this radio;
            // never forwarded to Bitchat.
            if (fromApp) {
                appCommand = request.command;
                appChannel = packet.channel;
                appPortuguese = request.portuguese;
                const size_t length = std::min(request.argument.size, sizeof(appArgument) - 1);
                if (length)
                    memcpy(appArgument, request.argument.data, length);
                appArgument[length] = 0;
            }
            return ProcessMessage::CONTINUE;
        }
    }
    if (!settings.enabled || !runtime || !wasActive || !storageReady || !identityReady || !utc())
        return ProcessMessage::CONTINUE;
    refreshChannels();
    // The other bridge carried the text of a phone here: the standby is real. Looked for with line breaks made spaces
    // on both sides, as an older bridge sends them as they are.
    if (standbyCheck && textReady && packet.channel == settings.textChannel &&
        packet.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP && standbyBodySize) {
        // (bytes, as the text kept: a signed char would never match a byte past ASCII)
        uint8_t heard[sizeof(packet.decoded.payload.bytes)];
        const size_t size = std::min(payload.size, sizeof(heard));
        std::memcpy(heard, payload.data, size);
        plainLine(reinterpret_cast<char *>(heard), size);
        if (std::search(heard, heard + size, standbyBody.begin(), standbyBody.begin() + standbyBodySize) != heard + size)
            standbyCheck = false;
    }
    if (textReady && !textConflict && !textGuard() && packet.channel == settings.textChannel &&
        packet.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP) {
        const NodeNum from = getFrom(&packet);
        // A range test between bridges is answered or reported here; it is not text for Bitchat.
        uint16_t testId = 0;
        bool testAnswer = false;
        int16_t theirSnr = SNR_UNKNOWN;
        if (!isFromUs(&packet) && parseRangeTest(payload, testId, testAnswer, theirSnr)) {
            char name[LABEL_LIMIT + 1];
            const auto *sender = nodeDB->getMeshNode(from);
            size_t nameSize = 0;
            if (sender && sender->has_user)
                nameSize = cleanLabel({reinterpret_cast<const uint8_t *>(sender->user.long_name),
                                       strnlen(sender->user.long_name, sizeof(sender->user.long_name))},
                                      name, sizeof(name));
            if (!nameSize)
                nameSize = snprintf(name, sizeof(name), "!%08lx", static_cast<unsigned long>(from));
            const float snr = packet.rx_snr;
            // The signal is of the last hop: for a relayed packet it says nothing about the other bridge.
            const bool relayed = packet.hop_start > packet.hop_limit;
            const int16_t tenths = relayed || (packet.rx_snr == 0 && packet.rx_rssi == 0)
                                       ? SNR_UNKNOWN
                                       : int16_t(snr * 10.0f + (snr < 0 ? -0.5f : 0.5f));
            rangeTestHeard({reinterpret_cast<const uint8_t *>(name), nameSize}, testId, testAnswer, theirSnr, tenths);
            return ProcessMessage::CONTINUE;
        }
        // With no phone connected the text is still signed and kept, for whoever arrives in the next hours.
        if (!blePhones() && !BITCHAT_HISTORY_ENTRIES)
            return ProcessMessage::CONTINUE;
        // A token cut to fit LoRa text is useless and looks like money, and its later pieces no longer
        // carry its name: tokens cross only whole, by the payment tunnel.
        if (tokenLike(payload)) {
            reject(Result::Policy);
            return ProcessMessage::CONTINUE;
        }
        std::array<uint8_t, 42> material{};
        material[0] = 'M';
        material[1] = 'T';
        std::copy(settings.textBinding.begin(), settings.textBinding.end(), material.begin() + 2);
        write32(material.data() + 34, from);
        write32(material.data() + 38, packet.id);
        Digest id;
        crypto.hash({material.data(), material.size()}, id);
        if (seen(id)) {
            reject(Result::Duplicate);
            return ProcessMessage::CONTINUE;
        }
        char label[LABEL_LIMIT + 1];
        const auto *node = nodeDB->getMeshNode(from);
        size_t labelSize = 0;
        if (node && node->has_user)
            labelSize = cleanLabel({reinterpret_cast<const uint8_t *>(node->user.long_name),
                                    strnlen(node->user.long_name, sizeof(node->user.long_name))},
                                   label, sizeof(label));
        if (!labelSize)
            labelSize = snprintf(label, sizeof(label), "!%08lx", static_cast<unsigned long>(from));
        // Text that came from the other LoRa network keeps the marked name it has there instead of the
        // relaying node's, so that every piece of it is recognised and no bridge takes it back.
        Bytes crossedName, crossedBody;
        if (crossedLoRaText(payload, crossedName, crossedBody)) {
            const size_t cleaned = cleanLabel(crossedName, label, sizeof(label));
            if (cleaned) {
                labelSize = cleaned;
                payload = crossedBody;
            }
        }
        const Bytes name{reinterpret_cast<const uint8_t *>(label), labelSize};
        noteHeard(label, labelSize);
        TextPlan plan;
        Result result = planBitchatText(labelSize, payload, plan);
        if (result == Result::Ok && record(id, blePhones() > 0)) {
            // A phone that just connected may not know the bridge key yet; its messages would be discarded.
            if (bleListeners() && !Throttle::isWithinTimespanMsAt(announcedAt, 5000, millis()))
                announce();
            for (size_t part = 0; part < plan.count; ++part) {
                NativeText text;
                if (makeBitchatText(name, payload, plan, part, text) == Result::Ok)
                    originate(2, text.bytes(), true);
            }
            ++importedRadio;
        } else {
            reject(result == Result::Ok ? Result::Full : result);
            ++lost;
        }
    } else if (tunnelReady && packet.channel == settings.tunnelChannel &&
               packet.decoded.portnum == meshtastic_PortNum_PRIVATE_APP) {
        TunnelFragment view;
        Result result = decodeTunnelFragment(crypto, payload, tunnelDomain, tunnelKey.data(), view);
        if (result == Result::Ok && view.total > 512)
            result = Result::Oversize;
        if (result == Result::Ok && view.identity.origin != packet.from)
            result = Result::Unauthenticated;
        if (result == Result::Ok && !allocateBuffer(runtime->tunnelFragments))
            result = Result::Full;
        if (result == Result::Ok)
            result = runtime->tunnelFragments->accept(crypto, view, millis(), runtime->assembled);
        if (result == Result::Ok) {
            Packet inner;
            // Tunnel text as typed, compressed by the app when 100 bytes or more.
            std::array<uint8_t, TUNNEL_TEXT_LIMIT> typed;
            Bytes innerText;
            if (decode(runtime->assembled.bytes(), inner) == Result::Ok &&
                (inner.type == 1 ||
                 (inner.type == 2 && !inner.addressed() && messageText(inner, typed.data(), typed.size(), innerText) &&
                  startsWith(innerText, TUNNEL_PREFIX) && innerText.size <= TUNNEL_TEXT_LIMIT && validUtf8(innerText)) ||
                 (settings.privateTunnel && (inner.type == 0x10 || inner.type == 0x11 || inner.type == 0x25 ||
                                             inner.type == 0x24 || inner.type == 0x26 || inner.type == 0x27))))
                handleFrame(runtime->assembled.bytes(), NO_LINK, true);
            else
                reject(Result::Policy);
        } else
            reject(result);
    }
    return ProcessMessage::CONTINUE;
}

bool BitchatBridgeModule::neighbourHeard() const
{
    static constexpr uint32_t LATELY = 2 * 60 * 60;
    for (size_t i = 0; i < nodeDB->getNumMeshNodes(); ++i) {
        const auto *node = nodeDB->getMeshNodeByIndex(i);
        if (!node || node->num == nodeDB->getNodeNum() || node->via_mqtt || !node->last_heard || !node->has_hops_away ||
            node->hops_away != 0)
            continue;
        // A muted client never relays, so it gives no implicit acknowledgement.
        if (node->has_user && node->user.role == meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE)
            continue;
        if (sinceLastSeen(node) < LATELY)
            return true;
    }
    return false;
}

void BitchatBridgeModule::sendRadio()
{
    auto *item = runtime->radioQueue.front();
    // A payment's answer goes first, and its parts when no text waits: the payer's two minutes are running. Two
    // answers in a row at most go ahead of waiting text, so a stream of them cannot hold the text back.
    if ((!item || (runtime->pay && runtime->pay->control.size() && answersAhead < 2)) && payDue()) {
        if (airTime && airTime->isTxAllowedAirUtil() && airTime->isTxAllowedChannelUtil(true) &&
            runtime->radioGate.admit(millis(), 1500)) {
            if (item)
                ++answersAhead;
            sendPay();
        }
        return;
    }
    if (!item)
        return;
    if (!Throttle::isWithinTimespanMsAt(item->queuedAt, RADIO_DEADLINE_MS, millis()) ||
        (item->port == meshtastic_PortNum_TEXT_MESSAGE_APP ? (!textReady || textConflict) : !tunnelReady)) {
        reject(Result::Expired);
        ++lost;
        runtime->radioQueue.pop();
        return;
    }
    if (!airTime || !airTime->isTxAllowedAirUtil() || !airTime->isTxAllowedChannelUtil(true) ||
        !runtime->radioGate.admit(millis(), 1500))
        return;
    auto *packet = router->allocForSending();
    if (!packet) {
        reject(Result::Full);
        return;
    }
    packet->to = NODENUM_BROADCAST;
    packet->channel = item->channel;
    packet->decoded.portnum = static_cast<meshtastic_PortNum>(item->port);
    packet->decoded.payload.size = item->size;
    std::copy_n(item->payload.begin(), item->size, packet->decoded.payload.bytes);
    // As with text typed in the Meshtastic app, the radio repeats chat text nobody was heard relaying, but only when a
    // relaying neighbour was heard lately: alone, it would send each text three times (NUM_RELIABLE_RETX).
    packet->want_ack =
        item->port == meshtastic_PortNum_TEXT_MESSAGE_APP && !settings.economy && packet->hop_limit > 0 && neighbourHeard();
    // Chat text travels like text typed in the Meshtastic app; tunnel fragments yield to everything else.
    packet->priority = item->port == meshtastic_PortNum_TEXT_MESSAGE_APP ? meshtastic_MeshPacket_Priority_DEFAULT
                                                                         : meshtastic_MeshPacket_Priority_BACKGROUND;
    uint32_t cost = router->bridgeAirtime(packet);
    if (cost > tokens || router->getQueueStatus().free < 2) {
        packetPool.release(packet);
        return;
    }
    tokens -= cost;
    runtime->radioQueue.pop();
    ++submittedRadio;
    answersAhead = 0;
    service->sendToMesh(packet, RX_SRC_LOCAL, true);
}

int32_t BitchatBridgeModule::runOnce()
{
    struct Call {
        BitchatBridgeModule *self;
        int32_t next;
    } call{this, 1000};
    onLargeStack(
        [](void *argument) {
            auto *c = static_cast<Call *>(argument);
            c->next = c->self->work();
        },
        &call);
    return call.next;
}

int32_t BitchatBridgeModule::work()
{
    const uint32_t now = millis();
    closeWindows(now);
    const bool bluetoothReady = nimbleBluetooth && nimbleBluetooth->isActive() && !nimbleBluetooth->isDeInit;
    if (bluetoothReady && !resourceError)
        applyDefaults();
    if (!Throttle::isWithinTimespanMsAt(defaultChannelAt, 10000, now)) {
        defaultChannelAt = now;
        ensureDefaultChannel();
    }
    if (settings.enabled && storageReady && config.bluetooth.enabled && !config.power.is_power_saving && bluetoothReady &&
        !resourceError && ensureRuntime() && !identityReady)
        initIdentity();
    if (nativeWindow && !Throttle::isWithinTimespanMsAt(nativeOpenedAt, 300000, now)) {
        nativeWindow = false;
        advertisingChanged = true;
    }
    const bool active = settings.enabled && storageReady && identityReady && runtime && bluetoothReady &&
                        config.bluetooth.enabled && !config.power.is_power_saving;
    if (!active && runtime)
        releaseRuntime();
    if (active != wasActive) {
        advertisingChanged = true;
        tokens = active ? BUDGET_MS : 0;
        lastBudget = now;
        wasActive = active;
    }
    updateClockWindow();
    if (appCommand != Command::None) {
        // A command may turn the bridge off or change its mode, so this tick ends here.
        answerApp();
        return 20;
    }
    if (restart == 1 && bluetoothReady) {
        bleServicesChanged();
        restart = 2;
        restartAt = now;
    } else if (restart == 2 && !Throttle::isWithinTimespanMsAt(restartAt, 3000, now)) {
        restart = 0;
        if (bluetoothReady)
            bleDropConnections();
        advertisingChanged = true;
    }
    // Bitchat phones came to hold all the links they may, or one left: the advertising follows (see bleAdvertise()).
    if (bleShareChanged())
        advertisingChanged = true;
    if (advertisingChanged) {
        bleConfigure(active, nativeWindow || clockWindow, settings.economy);
        // The radio's own name when it fits, otherwise "Mesh" with the same four-digit ending.
        const char *full = getDeviceName();
        const size_t length = strlen(full);
        char name[12];
        snprintf(name, sizeof(name), "%s%s", length > 11 ? "Mesh" : "", length > 11 ? full + length - 5 : full);
        bleName(name);
        if (nimbleBluetooth && nimbleBluetooth->isActive() && !nimbleBluetooth->isDeInit)
            nimbleBluetooth->refreshBridgeAdvertising();
        advertisingChanged = false;
    }
    if (!active)
        return 1000;
    keepClock(now);
    watchBattery(now);
    if (rangeTest.pending && !Throttle::isWithinTimespanMsAt(rangeTest.at, TEST_WAIT_MS, now)) {
        rangeTest.pending = false;
        if (!rangeTest.answers) {
            char text[BITCHAT_TEXT_LIMIT];
            snprintf(text, sizeof(text),
                     rangeTest.portuguese ? "Teste %04u: nenhuma outra ponte respondeu em 2 min."
                                          : "Test %04u: no other bridge answered within 2 min.",
                     unsigned(rangeTest.id));
            reportRangeTest(text);
        }
    }
    if (!Throttle::isWithinTimespanMsAt(channelsAt, 1000, now))
        refreshChannels();
    if (textConflict && standbyCheck && !Throttle::isWithinTimespanMsAt(standbyCheckAt, STANDBY_CHECK_MS, now)) {
        // No other bridge carried a phone's text: whoever claimed to be one is not, or cannot reach LoRa. This
        // bridge takes the text back, and believes no such claim for half an hour.
        textConflict = standbyCheck = false;
        conflictRefusedAt = now ? now : 1;
        ++lost;
    }
    if (textConflict && !Throttle::isWithinTimespanMsAt(conflictAt, CONFLICT_MS, now)) {
        textConflict = standbyCheck = false;
        startTextGuard(now);
    }
    const uint32_t elapsed = now - lastBudget;
    if (elapsed >= 1000) {
        // Extra LoRa airtime the bridge allows itself: 10% of the time, or 1% on battery.
        tokens = std::min<uint32_t>(BUDGET_MS, tokens + std::min<uint32_t>(elapsed, 60000) / (settings.economy ? 100 : 10));
        lastBudget = now;
    }
    // Signing costs CPU: announce to a phone that just subscribed, then only while someone listens. A phone that
    // settles while the last announce is recent gets that one, as it was signed.
    if (runtime->announceSize && !Throttle::isWithinTimespanMsAt(runtime->announceSignedAt, ANNOUNCE_KEEP_MS, now))
        runtime->announceSize = 0;
    const uint16_t welcome = bleWelcome();
    if (welcome != NO_LINK && runtime->announceSize && Throttle::isWithinTimespanMsAt(announcedAt, ANNOUNCE_KEEP_MS, now)) {
        bleWelcomed(welcome);
        bleSendTo({runtime->announceFrame.data(), runtime->announceSize}, welcome);
    } else if (welcome != NO_LINK || (bleListeners() && !Throttle::isWithinTimespanMsAt(announcedAt, ANNOUNCE_KEEP_MS, now))) {
        announce();
    }
    if (runtime->cryptoGate.admit(now, 30))
        for (unsigned frames = 0; frames < 4 && bleReceive(runtime->input); ++frames) {
            ++receivedBle;
            if (handleFrame(runtime->input.frame.bytes(), runtime->input.link, false, runtime->input.slot))
                break;
        }
    blePoll();
    if (runtime->fragments) {
        runtime->fragments->expire(now);
        if (runtime->fragments->empty())
            runtime->fragments.reset();
    }
    if (runtime->tunnelFragments) {
        runtime->tunnelFragments->expire(now);
        if (!tunnelReady || runtime->tunnelFragments->empty())
            runtime->tunnelFragments.reset();
    }
    watchPayment(now);
    sendRadio();
    return 20;
}

#if HAS_SCREEN
void BitchatBridgeModule::drawFrame(OLEDDisplay *display, OLEDDisplayUiState *, int16_t x, int16_t y)
{
    display->setFont(FONT_SMALL);
    display->setTextAlignment(TEXT_ALIGN_LEFT);
    const int16_t row = FONT_HEIGHT_SMALL - 1;
    display->drawString(x, y, "Bitchat bridge");
    display->drawString(x, y + row, status());
    char line[60];
    // Talking phones over subscribed ones: "0/1" is a phone that connected and never sent anything.
    snprintf(line, sizeof(line), "Phones %u/%u  People %u", unsigned(blePhones()), unsigned(bleSubscribers()),
             unsigned(runtime ? runtime->peers->size() : 0));
    display->drawString(x, y + 2 * row, line);
    char tx[8], rx[8], missed[8];
    displayCount(submittedRadio, tx);
    displayCount(importedRadio, rx);
    displayCount(drops(), missed);
    snprintf(line, sizeof(line), "LoRa out %s  in %s", tx, rx);
    display->drawString(x, y + 3 * row, line);
    if (hint()[0])
        snprintf(line, sizeof(line), "%s", hint());
    else if (drops())
        snprintf(line, sizeof(line), "Not delivered %s", missed);
    else
        snprintf(line, sizeof(line), "Menu: System > Bitchat");
    display->drawString(x, y + 4 * row, line);
}
#endif
#endif
