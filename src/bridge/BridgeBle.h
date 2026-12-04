#pragma once

#ifdef MESHTASTIC_ENABLE_BITCHAT
#include "BridgeCodec.h"
#include <cstdint>

class NimBLEServer;
namespace bitchat
{
constexpr uint16_t NO_LINK = 0xffff;
// The Bluetooth places a phone may come through: BleInput::slot is below it (or 0xff).
constexpr size_t BLE_PLACES = 3;
struct BleInput {
    Frame frame;
    uint16_t link = NO_LINK;
    // Which of the Bluetooth places it came through: kept when a phone reconnects under a new link number.
    uint8_t slot = 0xff;
};
void bleAttach(NimBLEServer *server);
void bleDetach();
size_t bleBufferSize();
bool bleAllocateBuffers();
void bleReleaseBuffers();
void bleConnect(uint16_t handle);
void bleDisconnect(uint16_t handle);
// millis() when the connection now on `handle` opened (never 0); 0 when there is none.
uint32_t bleOpenedAt(uint16_t handle);
// The Meshtastic app's link, once it writes or reads the mesh service: never counted as a Bitchat phone.
void bleAppLink(uint16_t handle);
// How many links the host stack holds; one always stays for the app (tests, and platforms that differ).
void bleStackLinks(size_t count);
// True once each time the Bitchat phones come to hold, or stop holding, all the links they may: the advertising
// changes with it (see bleAdvertise()).
bool bleShareChanged();
void bleConfigure(bool enabled, bool nativeWindow, bool economy);
// At most 11 characters: what is left of the scan response beside the Meshtastic service.
void bleName(const char *name);
bool bleAdvertise();
bool bleReceive(BleInput &output);
bool bleBroadcast(Bytes frame, uint16_t exclude = NO_LINK);
// To one phone only, when it is subscribed and settled.
bool bleSendTo(Bytes frame, uint16_t handle);
void blePoll();
size_t bleSubscribers();
size_t bleListeners();
size_t blePhones();
size_t bleConnections();
size_t bleDescribe(char *out, size_t size);
void bleServicesChanged();
void bleDropConnections();
uint32_t bleDrops();
// A link that settled and has not been told who the bridge is yet, else NO_LINK; bleWelcomed() marks it told
// (NO_LINK: all of them, after an announce to everyone).
uint16_t bleWelcome();
void bleWelcomed(uint16_t handle);
} // namespace bitchat
#endif
