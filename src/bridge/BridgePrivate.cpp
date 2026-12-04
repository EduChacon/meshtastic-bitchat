#ifdef MESHTASTIC_ENABLE_BITCHAT
// Private chats with the bridge: a phone opens one in Bitchat as with any person nearby, and asks there what it
// would ask in the public chat. The answers stay in that chat. "@name text" there goes to that Meshtastic node as
// a direct message, and the node's answer comes back to the chat (stage 2). Nothing else of it goes to LoRa but
// what a command itself sends there (an SOS, a range test).
//
// Handshake packets are unsigned, so anyone can claim a phone's ID: nothing unauthenticated ends a session or a
// handshake under way, a newcomer never pushes out a chat in use, and handshakes are limited per phone and overall.
#include "BitchatBridgeModule.h"
#include "BridgeDiagnostics.h"
#include "BridgePlatform.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "Router.h"
#include "airtime.h"
#include <algorithm>
#include <cstring>
#include <esp_system.h>

using namespace bitchat;

static constexpr uint8_t TYPE_HANDSHAKE = 0x10;
static constexpr uint8_t TYPE_ENCRYPTED = 0x11;
static constexpr uint8_t KIND_MESSAGE = 0x01;
static constexpr uint8_t KIND_DELIVERED = 0x03;
// The largest private message read: an ID and up to 255 bytes of text, with room to spare.
static constexpr size_t PRIVATE_LIMIT = 400;
static constexpr uint32_t SESSION_IDLE_MS = 30UL * 60 * 1000;
// A chat used this recently is not given up for a newcomer.
static constexpr uint32_t SESSION_KEEP_MS = 2UL * 60 * 1000;
static constexpr uint32_t HANDSHAKE_WAIT_MS = 20000;
// After the first try, the bridge starts a handshake with the same phone at most once a minute.
static constexpr uint32_t INITIATE_EVERY_MS = 60000;
// Messages that do not open count against a session only when none has opened for this long.
static constexpr uint32_t QUIET_BEFORE_RESET_MS = 10000;
// Mail is kept a day; a node's replies go back to the phone that wrote to it for half an hour.
static constexpr uint32_t KEEP_DAY_MS = 24UL * 3600 * 1000;
static constexpr uint32_t CONVERSATION_MS = 30UL * 60 * 1000;
// A phone is here when it was heard, or announced itself on this radio, within this.
static constexpr uint32_t PRESENT_MS = 30000;
// Mail not yet confirmed is sent again after this.
static constexpr uint32_t RESEND_MS = 30000;
// The same direct message from LoRa within this is a retry.
static constexpr uint32_t RETRY_MS = 120000;
// A handshake the bridge is answering gives way to a newcomer after this.
static constexpr uint32_t PENDING_MS = 3000;
static constexpr char DIRECT_PREFIX[] = "[Bitchat ";

static uint32_t idHash(Bytes id)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < id.size; ++i)
        hash = (hash ^ id.data[i]) * 16777619u;
    return hash ? hash : 1;
}

// Random bytes, or false when the generator gave nothing (the nRF52 one fills zeros after a timeout).
static bool randomBytes(uint8_t *out, size_t size)
{
    esp_fill_random(out, size);
    uint8_t any = 0;
    for (size_t i = 0; i < size; ++i)
        any |= out[i];
    return any != 0;
}

// An ID like the apps' own: a random UUID in capitals.
static bool newMessageId(char out[37])
{
    uint8_t bytes[16];
    if (!randomBytes(bytes, sizeof(bytes)))
        return false;
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    static constexpr char DIGITS[] = "0123456789ABCDEF";
    size_t o = 0;
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[o++] = '-';
        out[o++] = DIGITS[bytes[i] >> 4];
        out[o++] = DIGITS[bytes[i] & 15];
    }
    out[o] = 0;
    return true;
}

static char lowerAscii(char c)
{
    return c >= 'A' && c <= 'Z' ? char(c + 32) : c;
}

static bool sameWord(Bytes text, const char *word)
{
    const size_t size = std::strlen(word);
    if (text.size != size)
        return false;
    for (size_t i = 0; i < size; ++i)
        if (lowerAscii(char(text.data[i])) != word[i])
            return false;
    return true;
}

// `text` starts with `name` (letter case aside), and the name ends there: at the end, a space or a colon.
static bool startsWithName(Bytes text, const char *name, size_t size)
{
    if (!size || size > text.size)
        return false;
    for (size_t i = 0; i < size; ++i)
        if (lowerAscii(char(text.data[i])) != lowerAscii(name[i]))
            return false;
    return text.size == size || text.data[size] == ' ' || text.data[size] == ':';
}

// What follows a name: the colon and spaces after it left out.
static Bytes afterName(Bytes text, size_t size)
{
    size_t at = size;
    if (at < text.size && text.data[at] == ':')
        ++at;
    while (at < text.size && text.data[at] == ' ')
        ++at;
    return {text.data + at, text.size - at};
}

// Cut on a character boundary, at most `capacity` bytes.
static size_t utf8Fit(const char *text, size_t size, size_t capacity)
{
    if (size <= capacity)
        return size;
    size_t cut = capacity;
    while (cut && (uint8_t(text[cut]) & 0xc0) == 0x80)
        --cut;
    return cut;
}

static void clearSession(PrivateSession &session)
{
    session.handshake.wipe();
    noiseWipe(&session.send, sizeof(session.send));
    noiseWipe(&session.receive, sizeof(session.receive));
    session = {};
}

void BitchatBridgeModule::expireHandshake(PrivateSession &session, uint32_t now)
{
    if (session.handshaking && !Throttle::isWithinTimespanMsAt(session.handshakeAt, HANDSHAKE_WAIT_MS, now)) {
        session.handshaking = false;
        session.handshake.wipe();
    }
}

PrivateSession *BitchatBridgeModule::privateSession(const PeerId &peer, uint32_t now, bool create)
{
    if (!runtime->privates && (!create || !allocateBuffer(runtime->privates)))
        return nullptr;
    PrivateSession *found = nullptr, *free = nullptr, *pending = nullptr, *idle = nullptr;
    for (auto &session : runtime->privates->slots) {
        if (session.used) {
            expireHandshake(session, now);
            if (!session.handshaking && !Throttle::isWithinTimespanMsAt(session.usedAt, SESSION_IDLE_MS, now))
                clearSession(session);
        }
        if (session.used && session.peer == peer) {
            found = &session;
        } else if (!session.used) {
            if (!free)
                free = &session;
        } else if (!session.ready) {
            // Not a chat yet: it gives way first, once its handshake had a moment to complete.
            if ((!session.handshaking || !Throttle::isWithinTimespanMsAt(session.handshakeAt, PENDING_MS, now)) &&
                (!pending || int32_t(session.usedAt - pending->usedAt) < 0))
                pending = &session;
        } else if (!session.handshaking && !Throttle::isWithinTimespanMsAt(session.usedAt, SESSION_KEEP_MS, now) &&
                   (!idle || int32_t(session.usedAt - idle->usedAt) < 0)) {
            idle = &session;
        }
    }
    if (found || !create)
        return found;
    PrivateSession *slot = free ? free : pending ? pending : idle;
    if (!slot)
        return nullptr;
    clearSession(*slot);
    slot->peer = peer;
    slot->used = true;
    slot->usedAt = now;
    return slot;
}

void BitchatBridgeModule::privateFrame(const Packet &packet, const Peer &peer, uint16_t source, uint32_t now)
{
    // Bitchat never compresses ciphertext in practice; a compressed one is not read.
    if (packet.compressed() || !utc())
        return;
    PrivateSession *session = privateSession(packet.sender, now, false);
    if (!session) {
        // Only a first handshake message, or ciphertext from a phone this bridge lost track of, may take a slot,
        // and only a few a minute: anyone can claim an ID.
        const bool opener = packet.type == TYPE_HANDSHAKE ? packet.payload.size == NOISE_MESSAGE1
                                                          : packet.payload.size > NOISE_TRANSPORT_OVERHEAD;
        if (!opener || !allocateBuffer(runtime->privates) || !runtime->privates->openers.admit(now, 6, 5000))
            return;
        session = privateSession(packet.sender, now, true);
        if (!session)
            return;
    }
    expireHandshake(*session, now);
    // The link is only a hint here: it is kept for the session when the frame authenticates.
    const uint16_t link = source != NO_LINK && packet.ttl == 7 ? source : NO_LINK;
    if (packet.type == TYPE_HANDSHAKE)
        privateHandshake(*session, packet, link, now);
    else if (packet.type == TYPE_ENCRYPTED)
        privateTransport(*session, packet, peer, link, now);
}

static void established(PrivateSession &session, NoiseHandshake &trial, uint16_t link, uint32_t now)
{
    trial.split(session.send, session.receive);
    trial.wipe();
    session.handshake.wipe();
    session.handshaking = false;
    session.ready = true;
    session.failures = 0;
    session.link = link;
    session.usedAt = now;
    session.heardAt = now ? now : 1;
    session.openedAt = now ? now : 1;
}

void BitchatBridgeModule::privateHandshake(PrivateSession &session, const Packet &packet, uint16_t link, uint32_t now)
{
    const Bytes in = packet.payload;
    auto &handshake = session.handshake;
    const uint8_t *staticPrivate = identity.data() + 32;
    PeerId proved{};
    if (session.handshaking && handshake.initiator()) {
        if (in.size == NOISE_MESSAGE2) {
            // The phone answered this bridge's handshake: it must prove the key its ID stands for. Read on a
            // copy, so bytes that do not authenticate leave the handshake waiting for the real answer.
            NoiseHandshake trial = handshake;
            uint8_t out[NOISE_MESSAGE3];
            bool ok = trial.readMessage2(in);
            if (ok) {
                noisePeerId(trial.remoteStatic(), proved);
                ok = proved == packet.sender && trial.writeMessage3(staticPrivate, noisePublic.data(), out) &&
                     sendNoise(TYPE_HANDSHAKE, packet.sender, {out, sizeof(out)}, link);
            }
            if (ok) {
                established(session, trial, link, now);
                flushMailbox(session, now);
            } else {
                trial.wipe();
            }
            return;
        }
        // Both sides started at once: the lower ID stays the initiator, as in both apps.
        if (in.size != NOISE_MESSAGE1 ||
            std::lexicographical_compare(ownId.begin(), ownId.end(), packet.sender.begin(), packet.sender.end()))
            return;
    } else if (session.handshaking && in.size == NOISE_MESSAGE3) {
        NoiseHandshake trial = handshake;
        bool ok = trial.readMessage3(in);
        if (ok) {
            noisePeerId(trial.remoteStatic(), proved);
            ok = proved == packet.sender;
        }
        // The new session replaces the old one only now; anything else keeps waiting.
        if (ok) {
            established(session, trial, link, now);
            flushMailbox(session, now);
        } else {
            trial.wipe();
        }
        return;
    }
    // Only a first message is answered: with no handshake under way the apps take anything as one, so a
    // stray second or third message is never sent back.
    if (in.size != NOISE_MESSAGE1)
        return;
    // Each answer costs three curve operations: three per phone, then one every 20 s; for all phones together,
    // six, then one every five seconds.
    if (!session.handshakes.admit(now, 3, 20000) || !runtime->handshakes.admit(now, 6, 5000))
        return;
    uint8_t ephemeral[NOISE_KEY];
    if (!randomBytes(ephemeral, sizeof(ephemeral)))
        return;
    NoiseHandshake fresh;
    fresh.start(false, ephemeral);
    noiseWipe(ephemeral, sizeof(ephemeral));
    uint8_t out[NOISE_MESSAGE2];
    // Answered on the link it came on, which is not kept: the frame proved nothing yet.
    if (!fresh.readMessage1(in) || !fresh.writeMessage2(staticPrivate, noisePublic.data(), out) ||
        !sendNoise(TYPE_HANDSHAKE, packet.sender, {out, sizeof(out)}, link)) {
        fresh.wipe();
        return;
    }
    // The answer went out: this handshake replaces any earlier one (the phone started again).
    handshake = fresh;
    fresh.wipe();
    session.handshaking = true;
    session.handshakeAt = now;
}

bool BitchatBridgeModule::initiatePrivate(PrivateSession &session, uint32_t now)
{
    expireHandshake(session, now);
    if (session.handshaking ||
        (session.initiatedAt && Throttle::isWithinTimespanMsAt(session.initiatedAt, INITIATE_EVERY_MS, now)) ||
        !session.handshakes.admit(now, 3, 20000) || !runtime->handshakes.admit(now, 6, 5000))
        return false;
    uint8_t ephemeral[NOISE_KEY];
    if (!randomBytes(ephemeral, sizeof(ephemeral)))
        return false;
    session.initiatedAt = now ? now : 1;
    session.handshake.start(true, ephemeral);
    noiseWipe(ephemeral, sizeof(ephemeral));
    uint8_t out[NOISE_MESSAGE1];
    if (!session.handshake.writeMessage1(out) || !sendNoise(TYPE_HANDSHAKE, session.peer, {out, sizeof(out)}, session.link)) {
        session.handshake.wipe();
        return false;
    }
    session.handshaking = true;
    session.handshakeAt = now;
    return true;
}

void BitchatBridgeModule::privateTransport(PrivateSession &session, const Packet &packet, const Peer &peer, uint16_t link,
                                           uint32_t now)
{
    const Bytes in = packet.payload;
    if (!session.ready) {
        // A phone that still holds a session this bridge lost (a restart): a new handshake, as the apps do.
        initiatePrivate(session, now);
        return;
    }
    if (in.size <= NOISE_TRANSPORT_OVERHEAD || in.size > PRIVATE_LIMIT + NOISE_TRANSPORT_OVERHEAD)
        return;
    uint8_t plain[PRIVATE_LIMIT];
    if (!noiseDecrypt(session.receive, in, plain)) {
        // Three in a row that do not open, while nothing opened for a while: the phone's keys are not this
        // session's. Junk under the phone's ID while it is talking changes nothing.
        if (!Throttle::isWithinTimespanMsAt(session.usedAt, QUIET_BEFORE_RESET_MS, now) && ++session.failures >= 3) {
            session.failures = 0;
            initiatePrivate(session, now);
        }
        return;
    }
    const size_t size = in.size - NOISE_TRANSPORT_OVERHEAD;
    // Authentic: the phone is here, on this link.
    session.failures = 0;
    session.usedAt = now;
    session.heardAt = now ? now : 1;
    session.link = link;
    if (plain[0] == KIND_DELIVERED) {
        // The phone has a message the bridge kept for it: that one is done.
        if (runtime->privates)
            for (auto &entry : runtime->privates->mailbox)
                if (entry.used && entry.peer == session.peer && size - 1 == strnlen(entry.id.data(), entry.id.size()) &&
                    std::memcmp(entry.id.data(), plain + 1, size - 1) == 0)
                    noiseWipe(&entry, sizeof(entry));
        noiseWipe(plain, size);
        flushMailbox(session, now);
        return;
    }
    // Read receipts, verification, files: nothing for the bridge to do.
    if (plain[0] != KIND_MESSAGE) {
        noiseWipe(plain, size);
        return;
    }
    Bytes id{}, content{};
    bool valid = true;
    for (size_t offset = 1; offset < size && valid;) {
        if (offset + 2 > size || offset + 2 + plain[offset + 1] > size) {
            valid = false;
            break;
        }
        const Bytes value{plain + offset + 2, plain[offset + 1]};
        if (plain[offset] == 0)
            id = value;
        else if (plain[offset] == 1)
            content = value;
        else
            valid = false; // both apps refuse fields they do not know
        offset += 2 + value.size;
    }
    if (valid && id.size) {
        // Delivered, every time: without it the app keeps the message and sends it again. A message is
        // remembered only when the delivery went out, so one that could not be acknowledged is answered when
        // the app sends it again.
        if (sendPrivate(session, KIND_DELIVERED, id)) {
            const uint32_t hash = idHash(id);
            const bool repeat = std::find(session.recent.begin(), session.recent.end(), hash) != session.recent.end();
            if (!repeat) {
                session.recent[session.recentNext] = hash;
                session.recentNext = uint8_t((session.recentNext + 1) % session.recent.size());
                // Favourite marks are the app's own control messages, not chat.
                if (content.size && validUtf8(content) && !startsWith(content, "[FAVORITED]") &&
                    !startsWith(content, "[UNFAVORITED]"))
                    privateRequest(session, peer, content, link != NO_LINK, now);
            }
        }
    }
    noiseWipe(plain, size);
    // A phone writing in its chat is here: mail kept for it goes now.
    flushMailbox(session, now);
}

void BitchatBridgeModule::privateRequest(PrivateSession &session, const Peer &peer, Bytes text, bool direct, uint32_t now)
{
    privateReply = &session;
    if (text.size && text.data[0] == '@') {
        directToLoRa(session, peer, text, now);
        privateReply = nullptr;
        return;
    }
    BridgeRequest asked;
    // In the private chat the command words are enough: "bateria" as "!ponte bateria". "!ponte" or "!bridge" typed
    // in full chooses the language; a bare word the same in both languages (sos, radios, status) keeps the one the
    // phone used before.
    char line[COMMAND_TEXT_LIMIT + 1];
    if (parseBridgeCommand(text, asked)) {
        session.portuguese = asked.portuguese;
    } else {
        if (sameWord(text, "ponte") || sameWord(text, "estado")) {
            asked.command = Command::Status;
            asked.portuguese = true;
        } else if (sameWord(text, "bridge")) {
            asked.command = Command::Status;
        } else if (sameWord(text, "status")) {
            asked.command = Command::Status;
            asked.neutral = true;
        } else {
            for (const char *prefix : {"!bridge ", "!ponte "}) {
                const size_t length = std::strlen(prefix);
                if (text.size + length >= sizeof(line))
                    continue;
                std::memcpy(line, prefix, length);
                std::memcpy(line + length, text.data, text.size);
                if (parseBridgeCommand({reinterpret_cast<const uint8_t *>(line), length + text.size}, asked))
                    break;
            }
        }
        if (asked.command != Command::None) {
            if (asked.neutral)
                asked.portuguese = session.portuguese;
            else
                session.portuguese = asked.portuguese;
        }
    }
    if (asked.command == Command::None || asked.command == Command::Help) {
        static constexpr char HELP[] =
            "Ponte LoRa. Escreva: ponte (estado), bateria, quem, guia, teste, recado <texto>, sos <texto>, "
            "@contato texto (mensagem privada pelo LoRa a um favorito do rádio). In English: bridge, battery, who, "
            "guide, test, note, sos, @node text (to one of the radio's favourites).";
        replyPrivately(HELP, sizeof(HELP) - 1);
    } else {
        answerAsked(asked, peer, direct, now);
    }
    privateReply = nullptr;
}

bool BitchatBridgeModule::replyPrivately(const char *text, size_t size)
{
    if (!privateReply)
        return false;
    const size_t prefix = sizeof(REPLY_PREFIX) - 1;
    if (size >= prefix && std::memcmp(text, REPLY_PREFIX, prefix) == 0) {
        text += prefix;
        size -= prefix;
    }
    char id[37];
    if (!newMessageId(id))
        return false;
    return sendPrivateMessage(*privateReply, id, text, size);
}

bool BitchatBridgeModule::sendPrivateMessage(PrivateSession &session, const char *id, const char *text, size_t size)
{
    if (!session.ready)
        return false;
    const size_t idSize = strnlen(id, 36);
    size = utf8Fit(text, size, 255);
    uint8_t body[2 + 36 + 2 + 255];
    size_t offset = 0;
    body[offset++] = 0;
    body[offset++] = uint8_t(idSize);
    std::memcpy(body + offset, id, idSize);
    offset += idSize;
    body[offset++] = 1;
    body[offset++] = uint8_t(size);
    std::memcpy(body + offset, text, size);
    offset += size;
    const bool sent = sendPrivate(session, KIND_MESSAGE, {body, offset});
    noiseWipe(body, offset);
    return sent;
}

bool BitchatBridgeModule::sendPrivate(PrivateSession &session, uint8_t kind, Bytes body)
{
    if (!session.ready || body.size + 1 > PRIVATE_LIMIT || !session.outgoing.admit(millis(), 10, 1000))
        return false;
    uint8_t plain[PRIVATE_LIMIT];
    uint8_t sealed[PRIVATE_LIMIT + NOISE_TRANSPORT_OVERHEAD];
    plain[0] = kind;
    std::memcpy(plain + 1, body.data, body.size);
    const bool ok = noiseEncrypt(session.send, {plain, body.size + 1}, sealed) &&
                    sendNoise(TYPE_ENCRYPTED, session.peer, {sealed, body.size + 1 + NOISE_TRANSPORT_OVERHEAD}, session.link);
    noiseWipe(plain, body.size + 1);
    return ok;
}

// Unsigned and addressed to one phone, as iOS sends them. Padded as the apps pad these two types: the apps'
// stream reader takes their length as the padded one. Straight to the phone when it is connected here; else to
// every phone, which pass it on. Never tunneled: the copies the phones relay back carry this bridge's own ID and
// are dropped.
bool BitchatBridgeModule::sendNoise(uint8_t type, const PeerId &to, Bytes payload, uint16_t link)
{
    if (!identityReady || !utc())
        return false;
    const uint64_t timestamp = nextTimestamp();
    if (encode(type, ownId, &to, timestamp, 7, payload, {}, runtime->working, true) != Result::Ok)
        return false;
    const bool sent = (link != NO_LINK && bleSendTo(runtime->working.bytes(), link)) || bleBroadcast(runtime->working.bytes());
    if (!sent) {
        reject(Result::Full);
        return false;
    }
    ++originatedBle;
    return true;
}

// The name a node goes by in the chat: its long name, with the end of its number when another node has the same.
static size_t nodeLabel(const meshtastic_NodeInfoLite *node, uint32_t num, char *out, size_t capacity)
{
    size_t size = 0;
    if (node && node->has_user)
        size = cleanLabel({reinterpret_cast<const uint8_t *>(node->user.long_name),
                           strnlen(node->user.long_name, sizeof(node->user.long_name))},
                          out, capacity);
    if (!size)
        return size_t(std::max(0, snprintf(out, capacity, "!%08lx", static_cast<unsigned long>(num))));
    bool shared = false;
    for (size_t i = 0; i < nodeDB->getNumMeshNodes() && !shared; ++i) {
        const meshtastic_NodeInfoLite *other = nodeDB->getMeshNodeByIndex(i);
        shared = other && other->num != num && other->has_user &&
                 !strncmp(other->user.long_name, node->user.long_name, sizeof(node->user.long_name));
    }
    if (shared && size + 6 < capacity)
        size += size_t(std::max(0, snprintf(out + size, capacity - size, "#%04lx", static_cast<unsigned long>(num & 0xffff))));
    return std::min(size, capacity - 1);
}

// Stage 2, from Bitchat: "@name text" in the private chat, to the Meshtastic node of that name (long name, then
// short name; the longest that matches), among the nodes the owner marked as favourites.
void BitchatBridgeModule::directToLoRa(PrivateSession &session, const Peer &peer, Bytes text, uint32_t now)
{
    const auto say = [this](const char *line) { replyPrivately(line, std::strlen(line)); };
    if (!directMessages()) {
        say("Mensagens privadas pelo LoRa estão desligadas neste rádio. / Direct messages over LoRa are off here.");
        return;
    }
    // A licensed (ham) node may not encrypt: its direct messages would go in the clear.
    if (owner.is_licensed) {
        say("Rádio em modo radioamador: sem mensagens privadas pelo LoRa. / Ham mode: no direct messages over LoRa.");
        return;
    }
    // Only a phone connected here directly, whose latest direct announce came on this chat's own connection after
    // it opened: the chat proves the ID, not the announce, and the table may hold another device's keys and name
    // for that ID (one that announced it first, or over another link). The message goes out under that name, and
    // the phone's conversation holds those keys against every other announce. "Directly" is the TTL, which is not
    // signed: a device that announced the ID first and passes on the phone's packets with TTL 7 still gets the
    // message out under its own name (the answer below shows the name).
    const uint32_t opened = session.link == NO_LINK ? 0 : bleOpenedAt(session.link);
    if (!opened || peer.link != session.link || !peer.linkAt || uint32_t(now - peer.linkAt) > uint32_t(now - opened)) {
        say("Conecte o Bitchat direto a esta ponte e tente de novo em instantes. / Connect directly to this bridge and "
            "try again shortly.");
        return;
    }
    const Bytes rest{text.data + 1, text.size - 1};
    const meshtastic_NodeInfoLite *best = nullptr;
    size_t bestSize = 0;
    bool twin = false;
    for (size_t i = 0; i < nodeDB->getNumMeshNodes(); ++i) {
        const meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
        if (!node || !node->has_user || !node->is_favorite || node->num == nodeDB->getNodeNum())
            continue;
        for (const auto *name : {node->user.long_name, node->user.short_name}) {
            const size_t size =
                strnlen(name, name == node->user.long_name ? sizeof(node->user.long_name) : sizeof(node->user.short_name));
            if (!startsWithName(rest, name, size))
                continue;
            if (size > bestSize) {
                best = node;
                bestSize = size;
                twin = false;
            } else if (size == bestSize && best && node->num != best->num) {
                twin = true;
            }
            break;
        }
    }
    char line[LORA_TEXT_LIMIT + 96];
    if (!best) {
        // One answer for any name that is not a favourite: the chat does not tell which nodes the radio knows.
        size_t word = 0;
        while (word < rest.size && rest.data[word] != ' ' && rest.data[word] != ':')
            ++word;
        word = utf8Fit(reinterpret_cast<const char *>(rest.data), word, 30);
        snprintf(line, sizeof(line),
                 "Não é possível mandar a \"%.*s\": só aos favoritos do rádio. / Only the radio's favourites.", int(word),
                 rest.data);
        say(line);
        return;
    }
    char name[LABEL_LIMIT + 8];
    const size_t nameSize = nodeLabel(best, best->num, name, sizeof(name));
    if (twin) {
        snprintf(line, sizeof(line), "Há mais de um favorito \"%.*s\"; mensagem não enviada. / Two favourites have that name.",
                 int(bestSize), rest.data);
        say(line);
        return;
    }
    const Bytes body = afterName(rest, bestSize);
    if (!body.size) {
        say("Escreva o texto depois do nome: @contato texto. / Write the text after the name.");
        return;
    }
    char label[LABEL_LIMIT + 8];
    const size_t labelSize = peerLabel(peer, label, sizeof(label));
    const int head = snprintf(line, sizeof(line), "%s%.*s] ", DIRECT_PREFIX, int(labelSize), label);
    if (head < 0 || size_t(head) + body.size > LORA_TEXT_LIMIT) {
        snprintf(line, sizeof(line), "Mensagem longa demais: até %u bytes. / Too long.",
                 unsigned(head < 0 ? 0 : LORA_TEXT_LIMIT - std::min<size_t>(LORA_TEXT_LIMIT, size_t(head))));
        say(line);
        return;
    }
    // Without the node's key the firmware refuses a direct message (no legacy direct messages).
    if (best->user.public_key.size != 32) {
        snprintf(line, sizeof(line), "%.*s ainda não tem chave pública; mensagem não enviada. / No public key yet.",
                 int(nameSize), name);
        say(line);
        return;
    }
    // The node's replies to this message go back to this phone for half an hour. Each phone's conversation with a
    // node is kept for that time, and none under way gives way to another: not to another phone writing to the same
    // node, nor to messages others send to other nodes, nor to the phone's own to a new node (a conversation gone
    // early would leave a phone with its name the only one that wrote, and the writer's ID free to take). A phone
    // holds at most half of them: with all of them held, or half by the phone, one with a new node waits.
    auto &conversations = runtime->privates->conversations;
    const auto live = [now](const Conversation &entry) {
        return entry.used && Throttle::isWithinTimespanMsAt(entry.at, CONVERSATION_MS, now);
    };
    Conversation *slot = nullptr;
    size_t own = 0;
    for (auto &entry : conversations)
        if (live(entry) && entry.peer == session.peer) {
            if (entry.node == best->num)
                slot = &entry;
            ++own;
        }
    // The phone's message before this one to the same node may still get its reply.
    const uint32_t earlier = slot ? slot->sent[0] : 0;
    if (!slot && own < CONVERSATIONS / 2)
        for (auto &entry : conversations)
            if (!live(entry)) {
                slot = &entry;
                break;
            }
    if (!slot) {
        say("Aguarde: conversas pelo LoRa demais em aberto. / Please wait: too many LoRa conversations open.");
        return;
    }
    std::memcpy(line + head, body.data, body.size);
    const size_t size = size_t(head) + body.size;
    plainLine(line + head, body.size);
    uint32_t cost = 0;
    auto *packet =
        (airTime && airTime->isTxAllowedAirUtil() && airTime->isTxAllowedChannelUtil(true) && router->getQueueStatus().free >= 2)
            ? router->allocForSending()
            : nullptr;
    if (packet) {
        packet->to = best->num;
        packet->channel = 0;
        packet->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
        packet->decoded.payload.size = size;
        std::copy_n(reinterpret_cast<const uint8_t *>(line), size, packet->decoded.payload.bytes);
        // Encrypted to the node's key, never on the channel's.
        packet->pki_encrypted = true;
        // Repeated by the radio until heard, as the bridge's chat text is, and on the same terms: only when a relaying
        // neighbour was heard lately.
        packet->want_ack = !settings.economy && packet->hop_limit > 0 && neighbourHeard();
        packet->priority = meshtastic_MeshPacket_Priority_DEFAULT;
        // The bridge's airtime budget, as for its other LoRa text.
        cost = router->bridgeAirtime(packet);
        if (cost > tokens) {
            packetPool.release(packet);
            packet = nullptr;
        }
    }
    if (!packet) {
        say("LoRa ocupado; tente de novo em instantes. / LoRa busy; try again shortly.");
        return;
    }
    if (!session.direct.admit(now, 2, 20000) || !runtime->privates->directOverall.admit(now, 5, 180000)) {
        packetPool.release(packet);
        say("Aguarde um pouco: limite de mensagens pelo LoRa. / Please wait: LoRa message limit.");
        return;
    }
    tokens -= cost;
    const uint32_t sentId = packet->id;
    service->sendToMesh(packet, RX_SRC_LOCAL, true);
    ++submittedRadio;
    *slot = {best->num, session.peer, now, true, {sentId, earlier}};
    keepWriters(now);
    // The name it went out under, as the node sees it: the phone can tell when it is not its own (see the check
    // above: a device in the phone's path can pass for it, the hops not being signed).
    snprintf(line, sizeof(line), "Enviado a %.*s pelo LoRa como %s%.*s].", int(nameSize), name, DIRECT_PREFIX, int(labelSize),
             label);
    say(line);
}

// Stage 2, from LoRa: a direct message to this node, from a favourite, encrypted to this node's key. "@nickname
// text" goes to that Bitchat phone on this radio; a reply (reply_id) to a message a phone sent the node through the
// bridge in the last half hour goes to that phone. The rest is the owner's own mail: a favourite who writes to the
// owner is never read by a stranger who wrote to the same node lately.
void BitchatBridgeModule::directFromLoRa(uint32_t from, Bytes text, bool pkiEncrypted, bool tapback, uint32_t replyId)
{
    if (!directMessages() || !pkiEncrypted || tapback || !text.size || !validUtf8(text))
        return;
    const auto *node = nodeDB->getMeshNode(from);
    if (!node || !node->is_favorite)
        return;
    const uint32_t now = millis();
    PeerId target{};
    bool found = false, ambiguous = false;
    const Bytes rest{text.data + 1, text.size - 1};
    // Whether the name of the phone `id` (its label or nickname) starts the text after the '@'.
    const auto fits = [&](const PeerId &id) {
        const Peer *peer = runtime->peers->find(id);
        if (!peer)
            return false;
        char label[LABEL_LIMIT + 8];
        const size_t labelSize = peerLabel(*peer, label, sizeof(label));
        return startsWithName(rest, label, labelSize) ||
               startsWithName(rest, peer->announcement.nickname.data(),
                              strnlen(peer->announcement.nickname.data(), peer->announcement.nickname.size()));
    };
    if (text.data[0] == '@') {
        // Phones on this radio's Bluetooth side only. The longest name wins; two phones it could be, none. Nor
        // does it win when a phone with a shorter name that fits wrote to this node lately, whether or not the longer
        // one wrote too: a phone named "Teca oi" gets no answer meant for Teca. (The label with the start of the ID,
        // given when a nickname is shared, names its phone whatever shorter name fits.) A reply (reply_id) to a
        // phone's message still reaches it when its name is one of those that fit.
        const auto wrote = [&](const PeerId &id) {
            if (runtime->privates)
                for (const auto &entry : runtime->privates->conversations)
                    if (entry.used && entry.node == from && entry.peer == id &&
                        Throttle::isWithinTimespanMsAt(entry.at, CONVERSATION_MS, now))
                        return true;
            return false;
        };
        size_t bestSize = 0;
        bool tie = false, bestWrote = false, shorterWrote = false, bestMarked = false;
        for (size_t i = 0; i < PeerTable::CAPACITY; ++i) {
            const Peer *peer = runtime->peers->slot(i);
            if (!peer || peer->announcement.gateway || !peer->localAt)
                continue;
            char label[LABEL_LIMIT + 8];
            bool labelMarked = false;
            const size_t labelSize = peerLabel(*peer, label, sizeof(label), &labelMarked);
            const size_t nickSize = strnlen(peer->announcement.nickname.data(), peer->announcement.nickname.size());
            const bool shared = runtime->peers->nicknameShared(*peer);
            size_t size = 0;
            bool byMark = false;
            if (startsWithName(rest, label, labelSize)) {
                size = labelSize;
                byMark = labelMarked;
            } else if (startsWithName(rest, peer->announcement.nickname.data(), nickSize)) {
                size = nickSize;
            }
            if (!size)
                continue;
            const bool hasWritten = wrote(peer->id);
            if (size > bestSize) {
                shorterWrote = shorterWrote || bestWrote;
                bestSize = size;
                target = peer->id;
                bestWrote = hasWritten;
                // Only the label with the start of the ID: a name the label only cleaned (brackets, colons,
                // spaces at the end left out, cut short) is a name like any other.
                bestMarked = byMark;
                // A nickname two phones share names neither: the label with the start of the ID is needed.
                tie = shared && !byMark;
            } else if (size == bestSize && peer->id != target) {
                tie = true;
                bestWrote = bestWrote || hasWritten;
            } else if (size < bestSize) {
                shorterWrote = shorterWrote || hasWritten;
            }
        }
        if (bestSize && shorterWrote && !bestMarked)
            tie = true;
        if (bestSize && !tie) {
            text = afterName(rest, bestSize);
            found = true;
        }
        ambiguous = tie;
    }
    if (!found && replyId && runtime->privates)
        for (const auto &entry : runtime->privates->conversations)
            if (entry.used && entry.node == from && (entry.sent[0] == replyId || entry.sent[1] == replyId) &&
                Throttle::isWithinTimespanMsAt(entry.at, CONVERSATION_MS, now) && (!ambiguous || fits(entry.peer))) {
                target = entry.peer;
                found = true;
            }
    if (!found || !text.size)
        return;
    // A retry of a message already passed on, under a new packet ID, is not passed on again.
    if (!allocateBuffer(runtime->privates))
        return;
    const uint32_t hash = idHash(text);
    for (auto &recent : runtime->privates->recentIn) {
        if (recent.used && !Throttle::isWithinTimespanMsAt(recent.at, RETRY_MS, now))
            recent = {};
        if (recent.used && recent.from == from && recent.hash == hash)
            return;
    }
    RecentDirect *slot = nullptr;
    for (auto &recent : runtime->privates->recentIn)
        if (!slot || (slot->used && (!recent.used || int32_t(recent.at - slot->at) < 0)))
            slot = &recent;
    *slot = {from, hash, now, true};
    char name[LABEL_LIMIT + 8];
    const size_t nameSize = nodeLabel(node, from, name, sizeof(name));
    char line[MAILBOX_TEXT + 1];
    const int head = snprintf(line, sizeof(line), "%s%.*s] ", IMPORT_PREFIX, int(nameSize), name);
    if (head < 0)
        return;
    const size_t body = utf8Fit(reinterpret_cast<const char *>(text.data), text.size, MAILBOX_TEXT - size_t(head));
    std::memcpy(line + head, text.data, body);
    plainLine(line + head, body);
    ++importedRadio;
    deliverToPhone(target, from, line, size_t(head) + body, now);
    noiseWipe(line, sizeof(line));
}

bool BitchatBridgeModule::phonePresent(const PeerId &peer, uint32_t now)
{
    if (runtime->privates)
        for (const auto &session : runtime->privates->slots)
            if (session.used && session.ready && session.peer == peer && session.heardAt &&
                Throttle::isWithinTimespanMsAt(session.heardAt, PRESENT_MS, now))
                return true;
    const Peer *known = runtime->peers->find(peer);
    return known && !known->announcement.gateway && known->localAt &&
           Throttle::isWithinTimespanMsAt(known->localAt, PRESENT_MS, now);
}

void BitchatBridgeModule::deliverToPhone(const PeerId &peer, uint32_t from, const char *text, size_t size, uint32_t now)
{
    if (!allocateBuffer(runtime->privates))
        return;
    auto &mailbox = runtime->privates->mailbox;
    // Room for it: three per phone and three per sender at most, eight in all; the oldest of the full group gives
    // way, so one sender cannot push out what others wrote.
    MailboxEntry *oldestPhone = nullptr, *oldestSender = nullptr, *oldest = nullptr, *free = nullptr;
    size_t forPhone = 0, fromSender = 0;
    for (auto &entry : mailbox) {
        if (entry.used && !Throttle::isWithinTimespanMsAt(entry.at, KEEP_DAY_MS, now))
            noiseWipe(&entry, sizeof(entry));
        if (!entry.used) {
            if (!free)
                free = &entry;
            continue;
        }
        if (entry.peer == peer) {
            ++forPhone;
            if (!oldestPhone || int32_t(entry.at - oldestPhone->at) < 0)
                oldestPhone = &entry;
        }
        if (entry.from == from) {
            ++fromSender;
            if (!oldestSender || int32_t(entry.at - oldestSender->at) < 0)
                oldestSender = &entry;
        }
        if (!oldest || int32_t(entry.at - oldest->at) < 0)
            oldest = &entry;
    }
    MailboxEntry *slot = forPhone >= MAILBOX_PER_PHONE      ? oldestPhone
                         : fromSender >= MAILBOX_PER_SENDER ? oldestSender
                         : free                             ? free
                                                            : oldest;
    noiseWipe(slot, sizeof(*slot));
    if (!newMessageId(slot->id.data()))
        return;
    slot->peer = peer;
    slot->from = from;
    slot->at = now ? now : 1;
    slot->size = uint16_t(std::min(size, slot->text.size()));
    std::memcpy(slot->text.data(), text, slot->size);
    slot->used = true;
    // Sent now only to a phone that is here; kept until it says it has it either way.
    if (!phonePresent(peer, now))
        return;
    PrivateSession *session = privateSession(peer, now, false);
    if (session && session->ready)
        flushMailbox(*session, now);
    else
        phoneArrived(peer, now);
}

void BitchatBridgeModule::flushMailbox(PrivateSession &session, uint32_t now)
{
    if (!runtime->privates || !session.ready || !directMessages())
        return;
    // Oldest first; each waits for its delivery confirmation and is sent again after a while.
    for (;;) {
        MailboxEntry *next = nullptr;
        for (auto &entry : runtime->privates->mailbox) {
            if (!entry.used)
                continue;
            if (!Throttle::isWithinTimespanMsAt(entry.at, KEEP_DAY_MS, now)) {
                noiseWipe(&entry, sizeof(entry));
                continue;
            }
            if (entry.peer != session.peer || (entry.sentAt && Throttle::isWithinTimespanMsAt(entry.sentAt, RESEND_MS, now)))
                continue;
            if (!next || int32_t(entry.at - next->at) < 0)
                next = &entry;
        }
        if (!next || !sendPrivateMessage(session, next->id.data(), next->text.data(), next->size))
            return; // the rest waits for the next message or announce
        next->sentAt = now ? now : 1;
    }
}

void BitchatBridgeModule::phoneArrived(const PeerId &peer, uint32_t now)
{
    if (!runtime || !runtime->privates || !directMessages())
        return;
    bool mail = false;
    for (const auto &entry : runtime->privates->mailbox)
        mail |= entry.used && entry.peer == peer && Throttle::isWithinTimespanMsAt(entry.at, KEEP_DAY_MS, now);
    if (!mail)
        return;
    PrivateSession *session = privateSession(peer, now, true);
    if (!session)
        return;
    if (session->ready)
        flushMailbox(*session, now);
    else
        initiatePrivate(*session, now);
}

// A phone announced itself directly on `link`. When its private chat answers on another link, that link number may
// be another phone's by now (numbers are reused after a disconnect): the chat's frames go to every phone until the
// phone's next authenticated frame names its link again. The announce itself never sets the link, as any phone can
// pass one on as if it were its own.
void BitchatBridgeModule::privateLinkSeen(const PeerId &peer, uint16_t link)
{
    if (!runtime || !runtime->privates)
        return;
    for (auto &session : runtime->privates->slots)
        if (session.used && session.peer == peer && session.link != NO_LINK && session.link != link)
            session.link = NO_LINK;
}

// "dm off": nothing kept for phones and no conversation is remembered.
void BitchatBridgeModule::forgetDirect()
{
    if (!runtime || !runtime->privates)
        return;
    for (auto &entry : runtime->privates->mailbox)
        noiseWipe(&entry, sizeof(entry));
    for (auto &entry : runtime->privates->conversations)
        entry = {};
    for (auto &entry : runtime->privates->recentIn)
        entry = {};
    keepWriters(millis());
}

// A conversation is forgotten after half an hour (and then not again 49.7 days on); the phones the others hold keep
// their places in the table (Peer::wrote), at most one for each conversation.
void BitchatBridgeModule::keepWriters(uint32_t now)
{
    if (!runtime || !runtime->peers)
        return;
    if (runtime->privates)
        for (auto &entry : runtime->privates->conversations)
            if (entry.used && !Throttle::isWithinTimespanMsAt(entry.at, CONVERSATION_MS, now))
                entry = {};
    for (size_t i = 0; i < PeerTable::CAPACITY; ++i)
        if (Peer *peer = runtime->peers->slot(i)) {
            peer->wrote = false;
            if (runtime->privates)
                for (const auto &entry : runtime->privates->conversations)
                    if (entry.used && entry.peer == peer->id)
                        peer->wrote = true;
        }
}
#endif
