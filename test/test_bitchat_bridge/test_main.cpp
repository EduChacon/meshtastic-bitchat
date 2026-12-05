#include "bridge/BridgeCodec.h"
#include "bridge/BridgeCrypto.h"
#include "bridge/BridgeHistory.h"
#include "bridge/BridgeState.h"
#include "bridge/BridgeText.h"
#include "bridge/BridgeTunnel.h"
#include "gcs_reference.h"
#include "vectors.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace bitchat;
static BridgeCrypto crypto;
static size_t checks = 0;
static void check(bool passed, int line, const char *expression)
{
    ++checks;
    if (!passed) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        std::exit(1);
    }
}
#define CHECK(expression) check((expression), __LINE__, #expression)

static std::vector<uint8_t> unhex(const char *text)
{
    const size_t length = std::strlen(text);
    CHECK(length % 2 == 0);
    std::vector<uint8_t> bytes(length / 2);
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = uint8_t(std::stoul(std::string(text + 2 * i, 2), nullptr, 16));
    return bytes;
}
static Bytes utf8(const char *value)
{
    return {reinterpret_cast<const uint8_t *>(value), std::strlen(value)};
}
static std::string string(const NativeText &value)
{
    return {reinterpret_cast<const char *>(value.data.data()), value.size};
}
static Bytes bytes(const std::vector<uint8_t> &data)
{
    return {data.data(), data.size()};
}

static void officialVectors()
{
    for (const auto &v : VECTORS) {
        auto wire = unhex(v.wire);
        auto canonical = unhex(v.canonical);
        auto key = unhex(v.key);
        Packet packet;
        Frame output;
        CHECK(decode(bytes(wire), packet) == Result::Ok);
        size_t expectedLength = 0;
        CHECK(wireFrameLength(bytes(wire), expectedLength) == Result::Ok);
        CHECK(expectedLength == wire.size());
        CHECK(signingBytes(bytes(wire), output) == Result::Ok);
        if (!equalConstantTime(output.bytes(), bytes(canonical)))
            std::cerr << "Canonical mismatch: " << v.name << '\n';
        CHECK(equalConstantTime(output.bytes(), bytes(canonical)));
        if (packet.signedPacket()) {
            CHECK(crypto.verify(output.bytes(), packet.signature, key.data()));
            wire[2] = 2;
            CHECK(signingBytes(bytes(wire), output) == Result::Ok);
            CHECK(crypto.verify(output.bytes(), packet.signature, key.data()));
            wire[3] ^= 1;
            CHECK(signingBytes(bytes(wire), output) == Result::Ok);
            CHECK(!crypto.verify(output.bytes(), packet.signature, key.data()));
        }
    }
}

static void signatureRejections()
{
    auto wire = unhex(VECTORS[0].wire);
    auto key = unhex(VECTORS[0].key);
    Packet packet;
    Frame canonical;
    CHECK(decode(bytes(wire), packet) == Result::Ok);
    CHECK(signingBytes(bytes(wire), canonical) == Result::Ok);
    std::array<uint8_t, 64> signature;
    std::copy_n(packet.signature.data, 64, signature.begin());
    const auto order = unhex("edd3f55c1a631258d69cf7a2def9de1400000000000000000000000000000010");
    unsigned carry = 0;
    for (size_t i = 0; i < 32; ++i) {
        carry += signature[32 + i] + order[i];
        signature[32 + i] = carry & 255;
        carry >>= 8;
    }
    CHECK(!crypto.verify(canonical.bytes(), {signature.data(), signature.size()}, key.data()));
    std::array<uint8_t, 32> identity{};
    identity[0] = 1;
    signature.fill(0);
    signature[0] = 1;
    CHECK(!crypto.verify(canonical.bytes(), {signature.data(), signature.size()}, identity.data()));
    CHECK(!crypto.verify(canonical.bytes(), {signature.data(), 63}, key.data()));
    for (const char *point : {"0000000000000000000000000000000000000000000000000000000000000000",
                              "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                              "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                              "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05",
                              "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a"}) {
        const auto lowOrder = unhex(point);
        CHECK(!crypto.verify(canonical.bytes(), packet.signature, lowOrder.data()));
    }
}

static void identitiesAndText()
{
    auto announce = unhex(VECTORS[0].wire);
    auto text = unhex(VECTORS[2].wire);
    PeerTable peers;
    Peer *peer = nullptr;
    CHECK(peers.authenticate(crypto, bytes(text), 1795000000000ULL, 1, peer) == Result::Unauthenticated);
    CHECK(peers.announce(crypto, bytes(announce), 0, 1, peer) == Result::NoClock);
    CHECK(peers.announce(crypto, bytes(announce), 1795000000000ULL, 1, peer) == Result::Ok);
    CHECK(peers.size() == 1);
    CHECK(peers.authenticate(crypto, bytes(text), 1795000000000ULL, 2, peer) == Result::Ok);
    CHECK(peers.authenticate(crypto, bytes(text), 1795000200000ULL, 2, peer) == Result::Expired);
    Packet p;
    CHECK(decode(bytes(text), p) == Result::Ok);
    Bytes body;
    CHECK(publicTextForLoRa(p, p.payload, body) == Result::Ok);
    p.flags |= 1;
    CHECK(publicTextForLoRa(p, p.payload, body) == Result::Policy);
    // To the broadcast address, as the Android app writes public text: still public.
    p.recipient.fill(0xff);
    CHECK(publicTextForLoRa(p, p.payload, body) == Result::Ok);
    p.recipient.fill(0);
    p.flags &= uint8_t(~1);
    CHECK(publicTextForLoRa(p, p.payload, body) == Result::Ok);
    // The prefix is optional; tunnel text and text another bridge imported never go to LoRa.
    Packet typed = p;
    typed.payload = utf8("plain chat");
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Ok && body.size == 10);
    typed.payload = utf8("!lora hello");
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Ok && body.size == 5 && body.data[0] == 'h');
    typed.payload = utf8("!lora ");
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Malformed);
    typed.payload = utf8("!bctun hello");
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Policy);
    typed.payload = utf8("[MT Ana] hello");
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Policy);
    typed.payload = utf8("[bridge] Ready");
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Policy);
    // The self-test word, as phone keyboards send it; anything longer is ordinary
    // text.
    CHECK(bridgeCommand(utf8("!bridge")) == Command::Status && bridgeCommand(utf8(" !Ponte \n")) == Command::Status);
    CHECK(bridgeCommand(utf8("!BRIDGE RESET")) == Command::Reset && bridgeCommand(utf8("!ponte reset")) == Command::Reset);
    CHECK(bridgeCommand(utf8("!bridge is nice")) == Command::None && bridgeCommand(utf8("bridge")) == Command::None);
    CHECK(bridgeCommand(utf8("!bridges")) == Command::None && bridgeCommand(utf8("")) == Command::None);
    CHECK(bridgeCommand(utf8("!lora !bridge")) == Command::None && bridgeCommand(utf8("!ponte  reset")) == Command::None);
    CHECK(bridgeCommand(utf8("!bridge on")) == Command::On && bridgeCommand(utf8("!PONTE OFF")) == Command::Off);
    CHECK(bridgeCommand(utf8("!Bridge Local")) == Command::Local && bridgeCommand(utf8("!ponte lora")) == Command::Lora);
    CHECK(bridgeCommand(utf8("!bridge help")) == Command::Help && bridgeCommand(utf8("!bridge onn")) == Command::None);
    CHECK(bridgeCommand(utf8("!bridge link on")) == Command::LinkOn &&
          bridgeCommand(utf8("!Ponte Link Off ")) == Command::LinkOff);
    CHECK(bridgeCommand(utf8("!bridge link")) == Command::None && bridgeCommand(utf8("!bridge link offf")) == Command::None);
    CHECK(bridgeCommand(utf8("!bridge economy on")) == Command::EconomyOn &&
          bridgeCommand(utf8("!Ponte Economy Off ")) == Command::EconomyOff);
    CHECK(bridgeCommand(utf8("!bridge economy")) == Command::None && bridgeCommand(utf8("!bridge economy onn")) == Command::None);
    CHECK(bridgeCommand(utf8("!bridge guide")) == Command::Guide && bridgeCommand(utf8("!Ponte Guia ")) == Command::GuidePt);
    CHECK(bridgeCommand(utf8("!bridge guides")) == Command::None);
    CHECK(bridgeCommand(utf8("!bridge who")) == Command::Who && bridgeCommand(utf8("!Ponte Quem ")) == Command::WhoPt &&
          bridgeCommand(utf8("!bridge whom")) == Command::None);
    // Every guide line fits a signed Bitchat message after the reply prefix, whatever the language, reader and mode.
    for (int variant = 0; variant < 12; ++variant) {
        const auto mode = static_cast<GuideMode>(variant / 4);
        for (size_t line = 0; line < GUIDE_LINES; ++line) {
            const char *text = guideLine(variant & 1, variant & 2, mode, line);
            CHECK(text && std::strlen(text) + std::strlen(REPLY_PREFIX) <= BITCHAT_TEXT_LIMIT);
            CHECK(std::string(text).find(std::to_string(line + 1) + "/4: ") != std::string::npos);
        }
        CHECK(!guideLine(variant & 1, variant & 2, mode, GUIDE_LINES));
    }
    CHECK(std::string(guideLine(false, false, GuideMode::NoLora, 0)).find("LoRa is off") != std::string::npos &&
          std::string(guideLine(false, false, GuideMode::OnlyPrefixed, 0)).find("!lora") != std::string::npos &&
          std::string(guideLine(true, true, GuideMode::AllText, 3)).find("!bridge help o resto") != std::string::npos &&
          std::string(guideLine(true, false, GuideMode::AllText, 3)).find("!ponte quem") != std::string::npos);
    {
        // Commands with text after them keep it, in its own letter case; the language follows the words used.
        BridgeRequest request;
        CHECK(parseBridgeCommand(utf8("!ponte recado Jantar às 20h, chave com a Rita"), request) &&
              request.command == Command::Note && request.portuguese &&
              std::string(reinterpret_cast<const char *>(request.argument.data), request.argument.size) ==
                  "Jantar \xc3\xa0s 20h, chave com a Rita");
        CHECK(parseBridgeCommand(utf8("!Bridge Note  Back at 8 "), request) && request.command == Command::Note &&
              !request.portuguese && request.argument.size == 9);
        CHECK(parseBridgeCommand(utf8("!bridge note"), request) && request.command == Command::Note && !request.argument.size);
        CHECK(parseBridgeCommand(utf8("!bridge note off"), request) && request.command == Command::NoteOff);
        CHECK(parseBridgeCommand(utf8("!ponte recado apagar"), request) && request.command == Command::NoteOff &&
              request.portuguese);
        CHECK(parseBridgeCommand(utf8("!bridge note off the hook"), request) && request.command == Command::Note);
        CHECK(!parseBridgeCommand(utf8("!bridge notes"), request) && request.command == Command::None);
        CHECK(parseBridgeCommand(utf8("!bridge note\t"), request) && request.command == Command::Note && !request.argument.size);
        CHECK(parseBridgeCommand(utf8("!ponte sos caí na trilha"), request) && request.command == Command::Sos &&
              request.portuguese && request.argument.size > 5);
        CHECK(parseBridgeCommand(utf8("!bridge socorro"), request) && request.command == Command::Sos && request.portuguese);
        CHECK(parseBridgeCommand(utf8("!bridge SOS"), request) && request.command == Command::Sos && !request.argument.size);
        CHECK(parseBridgeCommand(utf8("!ponte bateria"), request) && request.command == Command::Battery && request.portuguese);
        CHECK(parseBridgeCommand(utf8("!bridge battery"), request) && request.command == Command::Battery && !request.portuguese);
        CHECK(parseBridgeCommand(utf8("!ponte battery"), request) && request.portuguese);
        // Words the same in both languages are marked, so a private chat can keep the language used before.
        CHECK(parseBridgeCommand(utf8("!bridge sos"), request) && request.neutral && !request.portuguese);
        CHECK(parseBridgeCommand(utf8("!bridge radios"), request) && request.neutral &&
              parseBridgeCommand(utf8("!bridge local"), request) && request.neutral);
        CHECK(parseBridgeCommand(utf8("!bridge socorro"), request) && !request.neutral &&
              parseBridgeCommand(utf8("!bridge battery"), request) && !request.neutral &&
              parseBridgeCommand(utf8("!ponte bateria"), request) && !request.neutral &&
              parseBridgeCommand(utf8("!ponte"), request) && !request.neutral);
        CHECK(parseBridgeCommand(utf8("!ponte ajuda"), request) && request.command == Command::Help && request.portuguese &&
              parseBridgeCommand(utf8("!bridge ajuda"), request) && request.portuguese);
        CHECK(bridgeCommand(utf8("!bridge radios")) == Command::Radios && bridgeCommand(utf8("!ponte teste")) == Command::Test &&
              bridgeCommand(utf8("!bridge test")) == Command::Test &&
              bridgeCommand(utf8("!bridge prefix on")) == Command::PrefixOn &&
              bridgeCommand(utf8("!Ponte Prefix Off")) == Command::PrefixOff &&
              bridgeCommand(utf8("!bridge prefix")) == Command::None);
        CHECK(parseBridgeCommand(utf8("!bridge guide"), request) && !request.portuguese &&
              parseBridgeCommand(utf8("!ponte guide"), request) && !request.portuguese &&
              parseBridgeCommand(utf8("!bridge guia"), request) && request.portuguese);
        std::string longNote = "!bridge note " + std::string(COMMAND_TEXT_LIMIT, 'a');
        CHECK(!parseBridgeCommand(utf8(longNote.c_str()), request));
        // The text kept for a note or an SOS: no control characters, cut on a character boundary.
        char kept[16];
        CHECK(cleanText(utf8("linha\nnova\t\tde novo "), kept, sizeof(kept), 15) == 15 && std::string(kept) == "linha nova de n");
        CHECK(cleanText(utf8("ab\xc3\xa7\xc3\xa3o"), kept, sizeof(kept), 4) == 4 && std::string(kept) == "ab\xc3\xa7");
        CHECK(cleanText(utf8("ab\xc3\xa7\xc3\xa3o"), kept, sizeof(kept), 3) == 2);
        CHECK(cleanText(utf8("bad \xc3"), kept, sizeof(kept), 15) == 0 && kept[0] == 0);
        // The line breaks the apps show (U+2028, U+2029, U+0085) are spaces too: no "[bridge]" line can be made up.
        CHECK(cleanText(utf8("a\xe2\x80\xa8\xe2\x80\xa9[bridge]\xc2\x85"
                             "c"),
                        kept, sizeof(kept), 15) == 12 &&
              std::string(kept) == "a [bridge] c");
        CHECK(batteryPercent(0) == -1 && batteryPercent(5000) == -1 && batteryPercent(3000) == 0 && batteryPercent(4200) == 100 &&
              batteryPercent(4300) == 100 && batteryPercent(3800) == 50 && batteryPercent(3700) == 30);
        // Range test texts.
        uint16_t id = 0;
        bool answer = true;
        int16_t snr = 0;
        CHECK(parseRangeTest(utf8("#ponte-teste 1234"), id, answer, snr) && id == 1234 && !answer && snr == SNR_UNKNOWN);
        CHECK(parseRangeTest(utf8("#ponte-teste 0042 ouvido -4.5 dB"), id, answer, snr) && id == 42 && answer && snr == -45);
        CHECK(parseRangeTest(utf8("#ponte-teste 0042 ouvido 12.0 dB"), id, answer, snr) && snr == 120);
        CHECK(parseRangeTest(utf8("#ponte-teste 0042 ouvido ? dB"), id, answer, snr) && answer && snr == SNR_UNKNOWN);
        for (const char *refused :
             {"#ponte-teste 12", "#ponte-teste 12345", "#ponte-teste 1234 ouvido", "#ponte-teste 1234 ouvido -4 dB",
              "#ponte-teste 1234 ouvido -4.5", "#ponte-teste abcd", "ponte-teste 1234", "#ponte-teste 1234 oi"})
            CHECK(!parseRangeTest(utf8(refused), id, answer, snr));
        char value[8];
        CHECK(formatTenths(-45, value, sizeof(value), true) == 4 && std::string(value) == "-4,5");
        CHECK(formatTenths(-5, value, sizeof(value), false) == 4 && std::string(value) == "-0.5");
        CHECK(formatTenths(SNR_UNKNOWN, value, sizeof(value), false) == 1 && std::string(value) == "?");
    }
    {
        // Text of the other network's bridge: taken across once, with that network's letters before the name.
        char crossing[LABEL_LIMIT + 8];
        size_t crossingSize = 0;
        Bytes rest, crossedName, crossedBody;
        Packet foreign = p;
        foreign.payload = utf8("[MC Maria] oi");
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Ok);
        CHECK(std::string(crossing, crossingSize) == "MC Maria (1a2b)" && rest.size == 2);
        // Sent to the broadcast address (the Android app's public text), the same; to one peer, not public.
        foreign.flags |= 1;
        foreign.recipient.fill(0xff);
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Ok);
        foreign.recipient[0] = 0;
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Policy);
        foreign.flags &= uint8_t(~1);
        foreign.recipient.fill(0);
        // Anyone can add the bridge marker to an announce: the line keeps who posted it.
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("Eve"), crossing, sizeof(crossing), crossingSize, rest) ==
                  Result::Ok &&
              std::string(crossing, crossingSize) == "MC Maria (Eve)");
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("Eve\nMaria"), crossing, sizeof(crossing), crossingSize, rest) ==
                  Result::Ok &&
              std::string(crossing, crossingSize) == "MC Maria (EveMaria)");
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8(""), crossing, sizeof(crossing), crossingSize, rest) ==
              Result::Malformed);
        foreign.payload = utf8("[MC um nome de r\xc3\xa1"
                               "dio muito comprido mesmo] oi");
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Ok);
        CHECK(crossingSize <= LABEL_LIMIT && validUtf8({reinterpret_cast<const uint8_t *>(crossing), crossingSize}));
        CHECK(std::string(crossing, crossingSize).rfind("MC um nome", 0) == 0 &&
              std::string(crossing, crossingSize).find(" (1a2b)") == crossingSize - 7);
        TextPlan crossingPlan;
        CHECK(planNativeText(crossingSize, rest, crossingPlan) == Result::Ok);
        for (const char *refused : {"[MC MT ana] de volta", "[MC MC ana] de volta", "[MC Maria] MT ana: de volta",
                                    "[MT ana] daqui", "plain", "[MC Maria]sem espa\xc3\xa7o"}) {
            foreign.payload = utf8(refused);
            CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                     rest) != Result::Ok);
        }
        // A name that merely starts with the same letters is not a marking.
        foreign.payload = utf8("[MC MCZ Clube] pedal amanh\xc3\xa3");
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Ok);
        foreign.payload = utf8("[MC Maria] MT sem dois pontos");
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Ok);
        foreign.flags |= 1;
        CHECK(foreignTextForLoRa(foreign, foreign.payload, utf8("LoRa bridge 1a2b"), crossing, sizeof(crossing), crossingSize,
                                 rest) == Result::Policy);
        CHECK(crossedLoRaText(utf8("MC Maria: oi"), crossedName, crossedBody) && crossedName.size == 8 && crossedBody.size == 2);
        CHECK(!crossedLoRaText(utf8("MC Maria sem dois pontos"), crossedName, crossedBody));
        CHECK(!crossedLoRaText(utf8("Maria: oi"), crossedName, crossedBody) &&
              !crossedLoRaText(utf8("MC x: "), crossedName, crossedBody));
    }
    CHECK(bridgeCommand(utf8("!bridge o")) == Command::None && bridgeCommand(utf8("!bridge off now")) == Command::None);
    typed.payload = utf8("ok");
    typed.flags &= uint8_t(~2);
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Policy);
    std::array<uint8_t, 32> key{};
    key.fill(0x55);
    const uint8_t malformed[] = {0xf0, 0x80, 0x80, 0x80};
    CHECK(!validUtf8({malformed, sizeof(malformed)}));
    const uint8_t emoji[] = {0xf0, 0x9f, 0x8c, 0x8e};
    CHECK(validUtf8({emoji, sizeof(emoji)}));
    CHECK(!validUtf8({emoji, 3}));
    const uint8_t surrogate[] = {0xed, 0xa0, 0x80};
    CHECK(!validUtf8({surrogate, sizeof(surrogate)}));

    char label[LABEL_LIMIT + 1];
    CHECK(cleanLabel(utf8("Ana"), label, sizeof(label)) == 3 && !std::strcmp(label, "Ana"));
    CHECK(cleanLabel(utf8(" [MT x]:\n Jo\xc3\xa3o  "), label, sizeof(label)) == 11 && !std::strcmp(label, " MT x Jo\xc3\xa3o"));
    CHECK(cleanLabel({malformed, sizeof(malformed)}, label, sizeof(label)) == 0);
    // Nor do the line breaks the apps show: each is a space.
    CHECK(cleanLabel(utf8("x\xe2\x80\xa8\xe2\x80\xa9"
                          "bob\xc2\x85"
                          "!"),
                     label, sizeof(label)) == 7 &&
          !std::strcmp(label, "x bob !"));
    CHECK(cleanLabel(utf8("\xc3\xa3\xc3\xa3\xc3\xa3"), label, 6) == 4);
    std::string longName(80, 'n');
    CHECK(cleanLabel(utf8(longName.c_str()), label, sizeof(label)) == LABEL_LIMIT);

    NativeText native;
    TextPlan plan;
    CHECK(planNativeText(3, utf8("oi"), plan) == Result::Ok && plan.count == 1);
    CHECK(makeNativeText(utf8("Ana"), utf8("oi"), plan, 0, native) == Result::Ok && string(native) == "Ana: oi");
    // A line break cannot make up a second speaker, in either direction (U+2028 and U+0085 neither).
    CHECK(planNativeText(3, utf8("oi\nBob: x"), plan) == Result::Ok &&
          makeNativeText(utf8("Ana"), utf8("oi\nBob: x"), plan, 0, native) == Result::Ok && string(native) == "Ana: oi Bob: x");
    CHECK(planBitchatText(3, utf8("oi\r\n[bridge] x"), plan) == Result::Ok &&
          makeBitchatText(utf8("Ana"), utf8("oi\r\n[bridge] x"), plan, 0, native) == Result::Ok &&
          string(native) == "[MT Ana] oi  [bridge] x");
    {
        char line[] = "a\xe2\x80\xa8"
                      "b\xc2\x85"
                      "c\xe2\x80\xa9"
                      "d\x7f\xc3\xa1";
        plainLine(line, sizeof(line) - 1);
        CHECK(std::string(line) == "a   b  c   d \xc3\xa1");
    }
    CHECK(planNativeText(3, utf8("oi"), plan) == Result::Ok);
    CHECK(makeNativeText(utf8("Ana"), utf8("oi"), plan, 1, native) == Result::Malformed);
    CHECK(planNativeText(0, utf8("oi"), plan) == Result::Malformed);
    CHECK(planNativeText(3, {malformed, sizeof(malformed)}, plan) == Result::Malformed);
    std::string exact(LORA_TEXT_LIMIT - 5, 'x');
    CHECK(planNativeText(3, utf8(exact.c_str()), plan) == Result::Ok && plan.count == 1);
    CHECK(makeNativeText(utf8("Ana"), utf8(exact.c_str()), plan, 0, native) == Result::Ok && native.size == LORA_TEXT_LIMIT);
    // Longer text is split on spaces and never inside a character; nothing is truncated.
    std::string longText;
    while (longText.size() < 400)
        longText += "ol\xc3\xa1 mundo ";
    CHECK(planNativeText(3, utf8(longText.c_str()), plan) == Result::Ok && plan.count == 3);
    std::string joined;
    for (size_t part = 0; part < plan.count; ++part) {
        CHECK(makeNativeText(utf8("Ana"), utf8(longText.c_str()), plan, part, native) == Result::Ok);
        CHECK(native.size <= LORA_TEXT_LIMIT && validUtf8(native.bytes()));
        const std::string head = "Ana (" + std::to_string(part + 1) + "/3): ";
        CHECK(string(native).compare(0, head.size(), head) == 0);
        if (part + 1 < plan.count)
            CHECK(string(native).back() == ' ');
        joined += string(native).substr(head.size());
    }
    CHECK(joined == longText);
    std::string unbroken(3 * (LORA_TEXT_LIMIT - 11), 'y');
    CHECK(planNativeText(3, utf8(unbroken.c_str()), plan) == Result::Ok && plan.count == 3);
    unbroken += 'y';
    CHECK(planNativeText(3, utf8(unbroken.c_str()), plan) == Result::Oversize);

    CHECK(planBitchatText(3, utf8("oi"), plan) == Result::Ok && plan.count == 1);
    CHECK(makeBitchatText(utf8("Ana"), utf8("oi"), plan, 0, native) == Result::Ok && string(native) == "[MT Ana] oi");
    typed.flags |= 2;
    typed.payload = native.bytes();
    CHECK(publicTextForLoRa(typed, typed.payload, body) == Result::Policy);
    CHECK(planBitchatText(0, utf8("oi"), plan) == Result::Malformed);
    // The app re-encodes what it verifies and compresses payloads of 100 bytes or more, so signed text
    // from the bridge never reaches that size: a full-length LoRa message becomes several short ones.
    // With header, sender and signature the largest part is a 182-byte frame: one write at a 185-byte MTU.
    CHECK(BITCHAT_TEXT_LIMIT < 100 && 22 + BITCHAT_TEXT_LIMIT + 64 <= 182);
    std::string edge(BITCHAT_TEXT_LIMIT - 9, 'e');
    CHECK(planBitchatText(3, utf8(edge.c_str()), plan) == Result::Ok && plan.count == 1);
    CHECK(makeBitchatText(utf8("Ana"), utf8(edge.c_str()), plan, 0, native) == Result::Ok && native.size == BITCHAT_TEXT_LIMIT);
    const std::string widest = longName.substr(0, LABEL_LIMIT);
    for (const std::string &sample : {longText.substr(0, 200), std::string(200, 'z'), longText.substr(0, 233)}) {
        CHECK(planBitchatText(widest.size(), utf8(sample.c_str()), plan) == Result::Ok && plan.count > 1);
        std::string whole;
        for (size_t part = 0; part < plan.count; ++part) {
            CHECK(makeBitchatText(utf8(widest.c_str()), utf8(sample.c_str()), plan, part, native) == Result::Ok);
            CHECK(native.size < 100 && validUtf8(native.bytes()));
            const std::string head = "[MT " + widest + " " + std::to_string(part + 1) + "/" + std::to_string(plan.count) + "] ";
            CHECK(string(native).compare(0, head.size(), head) == 0);
            whole += string(native).substr(head.size());
        }
        CHECK(whole == sample);
    }
    std::string tooLong(400, 'q');
    CHECK(planBitchatText(widest.size(), utf8(tooLong.c_str()), plan) == Result::Oversize);

    std::array<uint8_t, 2 + GATEWAY_PROOF> proof;
    proof[0] = GATEWAY_TLV;
    proof[1] = GATEWAY_PROOF;
    makeGatewayProof(crypto, p.sender, 17, key.data(), proof.data() + 2);
    Packet owner = p;
    owner.type = 1;
    owner.payload = {proof.data(), proof.size()};
    uint32_t node = 0;
    CHECK(gatewayProofNode(crypto, owner, 18, key.data(), node) && node == 17);
    CHECK(!gatewayProofNode(crypto, owner, 17, key.data(), node));
    proof[9] ^= 1;
    CHECK(!gatewayProofNode(crypto, owner, 18, key.data(), node));
    proof[1] = 255;
    CHECK(!gatewayProofNode(crypto, owner, 18, key.data(), node));
}

static void queuesAndTime()
{
    BoundedQueue<int, 2> queue;
    CHECK(queue.push(1) && queue.push(2));
    CHECK(!queue.push(3));
    CHECK(*queue.front() == 1);
    queue.pop();
    CHECK(queue.push(3));
    CHECK(*queue.front() == 2);
    queue.pop();
    CHECK(*queue.front() == 3);
    queue.pop();
    CHECK(queue.front() == nullptr);
    RateGate gate;
    CHECK(gate.admit(0xfffffff0U, 50));
    CHECK(!gate.admit(20, 50));
    CHECK(gate.admit(100, 50));
    // A burst is admitted at once, then one message per refill interval, across a millis() wrap.
    RateBucket bucket;
    for (int i = 0; i < 3; ++i)
        CHECK(bucket.admit(0xfffffff0U, 3, 100));
    CHECK(!bucket.admit(0xfffffff0U, 3, 100));
    CHECK(!bucket.admit(50, 3, 100));
    CHECK(bucket.admit(100, 3, 100));
    CHECK(!bucket.admit(150, 3, 100));
    CHECK(bucket.admit(250, 3, 100));
    for (int i = 0; i < 3; ++i)
        CHECK(bucket.admit(100000, 3, 100));
    CHECK(!bucket.admit(100000, 3, 100));
    // Looking does not take: only admit() does.
    CHECK(!bucket.available(100050, 3, 100) && bucket.available(100100, 3, 100) && bucket.available(100100, 3, 100));
    CHECK(bucket.admit(100100, 3, 100) && !bucket.available(100150, 3, 100));
    CHECK(RateBucket{}.available(0, 1, 100) && !RateBucket{}.available(0, 0, 100));
    DedupCache<2> dedup;
    Digest a{}, b{}, c{};
    b[0] = 1;
    c[0] = 2;
    CHECK(dedup.insert(a, 0xfffffff0U, 50) == Result::Ok);
    CHECK(dedup.insert(a, 20, 50) == Result::Duplicate);
    CHECK(dedup.insert(b, 20, 50) == Result::Ok);
    // Full: the oldest entry gives way instead of the new frame being refused.
    CHECK(dedup.insert(c, 20, 50) == Result::Ok);
    CHECK(!dedup.contains(a, 20, 50) && dedup.contains(b, 20, 50) && dedup.contains(c, 20, 50));
    CHECK(dedup.insert(a, 21, 50) == Result::Ok && !dedup.contains(b, 21, 50) && dedup.contains(c, 21, 50));
    CHECK(dedup.insert(c, 100, 50) == Result::Ok);
    // Twice the freshness window: a frame stamped ahead of the clock is still a copy when it comes back.
    CHECK(DEDUP_MS >= 2 * FRESHNESS_MS);
    CHECK(!fresh(0, 1795000000000ULL));
    CHECK(!fresh(UINT64_MAX, 1));
    CHECK(fresh(120001, 1));
    CHECK(!fresh(120002, 1));
}

static void tunnels()
{
    std::array<uint8_t, 32> key{};
    key.fill(0x75);
    TunnelIdentity identity{{1, 2, 3, 4, 5, 6, 7, 8}, 22, 33, 44};
    auto wire = unhex(VECTORS[0].wire);
    TunnelReassembly reassembly;
    Frame output;
    const size_t count = (wire.size() + TUNNEL_CHUNK - 1) / TUNNEL_CHUNK;
    for (size_t i = count; i-- > 0;) {
        std::array<uint8_t, TUNNEL_MAX_FRAGMENT> encoded;
        size_t length;
        CHECK(encodeTunnelFragment(crypto, bytes(wire), identity, key.data(), uint8_t(i), encoded.data(), encoded.size(),
                                   length) == Result::Ok);
        TunnelFragment fragment;
        CHECK(decodeTunnelFragment(crypto, {encoded.data(), length}, identity.domain, key.data(), fragment) == Result::Ok);
        const auto result = reassembly.accept(crypto, fragment, 10, output);
        CHECK(result == (i == 0 ? Result::Ok : Result::Incomplete));
        if (i != 0)
            CHECK(reassembly.accept(crypto, fragment, 10, output) == Result::Duplicate);
        encoded[length - 1] ^= 1;
        CHECK(decodeTunnelFragment(crypto, {encoded.data(), length}, identity.domain, key.data(), fragment) ==
              Result::Unauthenticated);
    }
    CHECK(equalConstantTime(output.bytes(), bytes(wire)));
    std::array<uint8_t, TUNNEL_MAX_FRAGMENT> encoded;
    size_t length;
    CHECK(encodeTunnelFragment(crypto, bytes(wire), identity, key.data(), 0, encoded.data(), encoded.size(), length) ==
          Result::Ok);
    TunnelFragment fragment;
    CHECK(decodeTunnelFragment(crypto, {encoded.data(), length}, identity.domain, key.data(), fragment) == Result::Ok);
    CHECK(reassembly.accept(crypto, fragment, 100, output) == Result::Incomplete);
    CHECK(reassembly.expire(45100) == 1);
    encoded[41] = 255;
    CHECK(decodeTunnelFragment(crypto, {encoded.data(), length}, identity.domain, key.data(), fragment) == Result::Malformed);
}

static void fragments()
{
    auto wire = unhex(VECTORS[0].wire);
    Packet original;
    CHECK(decode(bytes(wire), original) == Result::Ok);
    BleReassembly assembly;
    Frame out;
    for (int index : {1, 0}) {
        std::vector<uint8_t> payload(13);
        payload[0] = 42;
        write16(payload.data() + 8, uint16_t(index));
        write16(payload.data() + 10, 2);
        payload[12] = original.type;
        const size_t begin = index ? wire.size() / 2 : 0;
        const size_t end = index ? wire.size() : wire.size() / 2;
        payload.insert(payload.end(), wire.begin() + begin, wire.begin() + end);
        Frame fragmentWire;
        CHECK(encode(0x20, original.sender, nullptr, original.timestamp, 5, bytes(payload), {}, fragmentWire) == Result::Ok);
        Packet fragment;
        CHECK(decode(fragmentWire.bytes(), fragment) == Result::Ok);
        CHECK(assembly.accept(fragment, 100, out) == (index ? Result::Incomplete : Result::Ok));
    }
    CHECK(out.size == wire.size());
    CHECK(out.data[2] == 5);
    out.data[2] = wire[2];
    CHECK(equalConstantTime(out.bytes(), bytes(wire)));
}

static void malformedInputs()
{
    auto wire = unhex(VECTORS[0].wire);
    Packet packet;
    for (size_t size = 0; size < wire.size(); ++size)
        CHECK(decode({wire.data(), size}, packet) != Result::Ok);
    auto invalid = wire;
    invalid[11] |= 0x80;
    CHECK(decode(bytes(invalid), packet) == Result::Unsupported);
    invalid = wire;
    invalid[12] = 0xff;
    invalid[13] = 0xff;
    CHECK(decode(bytes(invalid), packet) == Result::Oversize);
    Frame output;
    invalid = wire;
    invalid[1] = 0x21;
    CHECK(relay(bytes(invalid), output) == Result::Policy);
    invalid = wire;
    invalid[11] |= 0x10;
    CHECK(relay(bytes(invalid), output) == Result::Policy);
    invalid = wire;
    invalid[2] = 1;
    CHECK(relay(bytes(invalid), output) == Result::Policy);
    for (const auto &vector : VECTORS) {
        if (std::string(vector.name) != "compressed")
            continue;
        invalid = unhex(vector.wire);
        CHECK(decode(bytes(invalid), packet) == Result::Ok);
        const size_t offset = packet.payload.data - invalid.data();
        invalid[offset] = 0xff;
        invalid[offset + 1] = 0xff;
        CHECK(decode(bytes(invalid), packet) == Result::Oversize);
        invalid[offset] = invalid[offset + 1] = 0;
        CHECK(decode(bytes(invalid), packet) == Result::Oversize);
    }
    std::mt19937 random(0xBC2026);
    for (size_t i = 0; i < 100000; ++i) {
        Frame mutated;
        mutated.size = random() % (MAX_FRAME + 1);
        for (size_t j = 0; j < mutated.size; ++j)
            mutated.data[j] = uint8_t(random());
        if (decode(mutated.bytes(), packet) == Result::Ok)
            CHECK(signingBytes(mutated.bytes(), output) == Result::Ok);
        size_t length = 0;
        wireFrameLength(mutated.bytes(), length);
        validUtf8(mutated.bytes());
    }
}

static void twoGatewaySimulation()
{
    auto announce = unhex(VECTORS[0].wire);
    auto text = unhex(VECTORS[3].wire);
    PeerTable gatewayA, gatewayB;
    Peer *peer = nullptr;
    CHECK(gatewayA.authenticate(crypto, bytes(announce), 1795000000000ULL, 1, peer) == Result::Ok);
    CHECK(gatewayB.authenticate(crypto, bytes(announce), 1795000000000ULL, 1, peer) == Result::Ok);
    CHECK(gatewayA.authenticate(crypto, bytes(text), 1795000000000ULL, 2, peer) == Result::Ok);
    Digest id;
    CHECK(packetDigest(crypto, bytes(text), id) == Result::Ok);
    DedupCache<4> cacheA, cacheB;
    CHECK(cacheA.insert(id, 2, 125000) == Result::Ok);
    Frame outgoing, received, local;
    CHECK(relay(bytes(text), outgoing) == Result::Ok);
    std::array<uint8_t, 32> key{};
    key.fill(0x61);
    TunnelIdentity identity{{8, 7, 6, 5, 4, 3, 2, 1}, 11, 12, 13};
    TunnelReassembly receiver;
    const size_t count = (outgoing.size + TUNNEL_CHUNK - 1) / TUNNEL_CHUNK;
    for (size_t index = count; index-- > 0;) {
        std::array<uint8_t, TUNNEL_MAX_FRAGMENT> envelope;
        size_t size;
        CHECK(encodeTunnelFragment(crypto, outgoing.bytes(), identity, key.data(), index, envelope.data(), envelope.size(),
                                   size) == Result::Ok);
        TunnelFragment fragment;
        auto wrongDomain = identity.domain;
        wrongDomain[0] ^= 1;
        CHECK(decodeTunnelFragment(crypto, {envelope.data(), size}, wrongDomain, key.data(), fragment) != Result::Ok);
        CHECK(decodeTunnelFragment(crypto, {envelope.data(), size}, identity.domain, key.data(), fragment) == Result::Ok);
        CHECK(receiver.accept(crypto, fragment, 3000, received) == (index ? Result::Incomplete : Result::Ok));
    }
    CHECK(gatewayB.authenticate(crypto, received.bytes(), 1795000003000ULL, 3000, peer) == Result::Ok);
    Digest remoteId;
    CHECK(packetDigest(crypto, received.bytes(), remoteId) == Result::Ok);
    CHECK(id == remoteId);
    CHECK(cacheB.insert(remoteId, 3000, 125000) == Result::Ok);
    CHECK(cacheB.insert(remoteId, 3001, 125000) == Result::Duplicate);
    CHECK(relay(received.bytes(), local) == Result::Ok);
    CHECK(local.data[2] == text[2] - 2);
    CHECK(packetDigest(crypto, local.bytes(), remoteId) == Result::Ok);
    CHECK(cacheA.insert(remoteId, 5000, 125000) == Result::Duplicate);
    CHECK(gatewayB.authenticate(crypto, local.bytes(), 1795000200000ULL, 200000, peer) == Result::Expired);
}

static Frame publicText(uint8_t senderByte, uint64_t timestamp, const char *text, bool signedFrame = true, bool toSomeone = false,
                        bool toEveryone = false)
{
    PeerId sender, everyone;
    sender.fill(senderByte);
    everyone.fill(0xff);
    std::array<uint8_t, 64> signature;
    signature.fill(0x5a);
    Frame frame;
    CHECK(encode(2, sender, toSomeone ? &sender : (toEveryone ? &everyone : nullptr), timestamp, 7, utf8(text),
                 signedFrame ? Bytes{signature.data(), signature.size()} : Bytes{}, frame) == Result::Ok);
    return frame;
}

static void history()
{
    // The coded set by hand, from the app's description: positions 3 and 7 with p = 2 are the deltas 3
    // and 4, written 0|10 and 0|11; position 22 alone is 21 >> 2 = 5 ones, a zero, then 01.
    const uint8_t near[] = {0x4c}, far[] = {0xf9};
    CHECK(syncFilterHolds(2, 16, {near, 1}, 3) && syncFilterHolds(2, 16, {near, 1}, 7));
    CHECK(!syncFilterHolds(2, 16, {near, 1}, 1) && !syncFilterHolds(2, 16, {near, 1}, 4) &&
          !syncFilterHolds(2, 16, {near, 1}, 8));
    CHECK(syncFilterHolds(2, 64, {far, 1}, 22) && !syncFilterHolds(2, 64, {far, 1}, 21) && !syncFilterHolds(2, 64, {far, 1}, 23));
    // A position at or past the range ends the set; unusable parameters mean the phone holds nothing.
    CHECK(syncFilterHolds(2, 7, {near, 1}, 3) && !syncFilterHolds(2, 7, {near, 1}, 7));
    CHECK(!syncFilterHolds(0, 16, {near, 1}, 3) && !syncFilterHolds(33, 16, {near, 1}, 3) &&
          !syncFilterHolds(2, 1, {near, 1}, 3));
    CHECK(!syncFilterHolds(2, 16, {}, 3));
    CHECK(gcsEncode({7, 3, 3}, 2) == std::vector<uint8_t>{0x4c} && gcsEncode({22}, 2) == std::vector<uint8_t>{0xf9});

    // Identifier and position computed apart, with another SHA-256: type 2, sender 01..08, this time, "oi".
    Packet packet;
    packet.type = 2;
    packet.sender = {1, 2, 3, 4, 5, 6, 7, 8};
    packet.timestamp = 1795000000000ULL;
    packet.payload = utf8("oi");
    SyncId id;
    syncId(crypto, packet, id);
    CHECK(std::vector<uint8_t>(id.begin(), id.end()) == unhex("a6090c7854e7a4a2c44e1e427c23650d"));
    CHECK(syncBucket(crypto, id, 3072) == 513 && syncBucket(crypto, id, 1) == 0);

    // The request: P, M and the set are required; a set over the limit and a cut field are refused.
    SyncRequest request;
    auto wire = syncRequest(crypto, {id}, 7, 1795000000123ULL, 3);
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok && request.p == 7 && request.m == 128 && request.messages &&
          request.since == 1795000000123ULL);
    CHECK(syncFilterHolds(request.p, request.m, request.filter, syncBucket(crypto, id, request.m)));
    wire = syncRequest(crypto, {}, 7, 0, 1);
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok && request.m == 1 && !request.messages && !request.filter.size);
    wire = syncRequest(crypto, {}, 7, 0, -1);
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok && request.messages);
    wire.pop_back();
    wire.pop_back();
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Malformed);
    wire = syncRequest(crypto, {}, 40);
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Malformed);
    std::vector<uint8_t> huge{1, 0, 1, 7, 2, 0, 4, 0, 0, 0, 9, 3, 4, 1};
    huge.resize(huge.size() + 1025, 0);
    CHECK(decodeSyncRequest(bytes(huge), request) == Result::Oversize);
    CHECK(decodeSyncRequest({}, request) == Result::Malformed);

    // The table keeps signed public messages, newest first, and lets the oldest go.
    const uint64_t start = 1795000000000ULL;
    History kept;
    Frame out;
    size_t cursor = 0;
    wire = syncRequest(crypto, {});
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok);
    CHECK(!kept.next(crypto, request, start, cursor, out) && kept.count(start) == 0);
    CHECK(!kept.keep(crypto, publicText(9, start, "sem assinatura", false).bytes()));
    CHECK(!kept.keep(crypto, publicText(9, start, "para uma pessoa", true, true).bytes()));
    {
        // The Android app writes public text to the broadcast address (all 0xFF), the recipient field present:
        // public all the same, and kept.
        Packet android;
        CHECK(decode(publicText(9, start, "para todos", true, false, true).bytes(), android) == Result::Ok &&
              android.directed() && !android.addressed());
        CHECK(decode(publicText(9, start, "para uma pessoa", true, true).bytes(), android) == Result::Ok && android.directed() &&
              android.addressed());
        History forEveryone;
        CHECK(forEveryone.keep(crypto, publicText(9, start, "para todos", true, false, true).bytes()) &&
              forEveryone.count(start) == 1);
    }
    CHECK(!kept.keep(crypto, publicText(9, start, std::string(HISTORY_FRAME, 'x').c_str()).bytes()));
    std::vector<SyncId> ids;
    for (size_t i = 0; i < BITCHAT_HISTORY_ENTRIES + 2; ++i) {
        const Frame frame = publicText(9, start + i * 1000, ("texto " + std::to_string(i)).c_str());
        CHECK(kept.keep(crypto, frame.bytes()));
        CHECK(decode(frame.bytes(), packet) == Result::Ok);
        syncId(crypto, packet, id);
        ids.push_back(id);
    }
    const uint64_t now = start + (BITCHAT_HISTORY_ENTRIES + 2) * 1000;
    CHECK(kept.count(now) == BITCHAT_HISTORY_ENTRIES);
    cursor = 0;
    size_t given = 0;
    while (kept.next(crypto, request, now, cursor, out)) {
        CHECK(decode(out.bytes(), packet) == Result::Ok && packet.ttl == 0 && packet.replay() && packet.signedPacket());
        // newest first, and the two oldest are gone
        CHECK(packet.timestamp == start + (BITCHAT_HISTORY_ENTRIES + 1 - given) * 1000);
        Frame canonical;
        // What the signature covers is the frame as it was kept.
        CHECK(signingBytes(out.bytes(), canonical) == Result::Ok);
        ++given;
    }
    CHECK(given == BITCHAT_HISTORY_ENTRIES);
    // A phone that holds the three newest gets the fourth first.
    wire = syncRequest(crypto, {ids[ids.size() - 1], ids[ids.size() - 2], ids[ids.size() - 3]});
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok);
    cursor = 0;
    CHECK(kept.next(crypto, request, now, cursor, out) && decode(out.bytes(), packet) == Result::Ok &&
          packet.timestamp == start + (BITCHAT_HISTORY_ENTRIES - 2) * 1000);
    // The cursor of the request leaves out what is older than the phone's own set.
    wire = syncRequest(crypto, {}, 7, now - 1500);
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok);
    cursor = 0;
    given = 0;
    while (kept.next(crypto, request, now, cursor, out))
        ++given;
    CHECK(given == 1);
    // A request for other kinds of packet gets nothing; six hours later nothing is offered.
    wire = syncRequest(crypto, {}, 7, 0, 1);
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok);
    cursor = 0;
    CHECK(!kept.next(crypto, request, now, cursor, out));
    wire = syncRequest(crypto, {});
    CHECK(decodeSyncRequest(bytes(wire), request) == Result::Ok);
    cursor = 0;
    CHECK(!kept.next(crypto, request, now + HISTORY_MS + 1, cursor, out) && kept.count(now + HISTORY_MS + 1) == 0);
    cursor = 0;
    CHECK(kept.next(crypto, request, now + HISTORY_MS - 5000, cursor, out));
    // A clock that went back does not show messages dated far ahead of it.
    cursor = 0;
    CHECK(!kept.next(crypto, request, start - 10 * FRESHNESS_MS, cursor, out));
}

int main()
{
    history();
    officialVectors();
    signatureRejections();
    identitiesAndText();
    queuesAndTime();
    tunnels();
    fragments();
    twoGatewaySimulation();
    malformedInputs();
    std::cout << "PASS: " << checks
              << " assertions; 19 official-client vectors; 100000 "
                 "malformed-input cases\n";
}
