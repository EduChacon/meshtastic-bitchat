#pragma once

#include "BridgeCodec.h"
#include "mesh/Throttle.h"
#include <algorithm>
#include <array>
#include <cstring>

namespace bitchat
{

template <typename T, size_t Capacity> class BoundedQueue
{
  public:
    bool push(const T &value)
    {
        if (count == Capacity)
            return false;
        entries[(head + count) % Capacity] = value;
        ++count;
        return true;
    }
    T *front() { return count ? &entries[head] : nullptr; }
    void pop()
    {
        if (count) {
            head = (head + 1) % Capacity;
            --count;
        }
    }
    size_t size() const { return count; }
    void clear() { head = count = 0; }

  private:
    std::array<T, Capacity> entries{};
    size_t head = 0;
    size_t count = 0;
};

class RateGate
{
  public:
    bool admit(uint32_t now, uint32_t interval)
    {
        if (used && Throttle::isWithinTimespanMsAt(last, interval, now))
            return false;
        used = true;
        last = now;
        return true;
    }

  private:
    uint32_t last = 0;
    bool used = false;
};

// Token bucket: a short burst, then one admission per refill interval.
class RateBucket
{
  public:
    bool admit(uint32_t now, uint8_t burst, uint32_t refillMs)
    {
        const uint32_t gained = used ? (now - last) / refillMs : burst;
        if (gained) {
            tokens = uint8_t(std::min<uint32_t>(burst, tokens + gained));
            last = (used && tokens < burst) ? last + gained * refillMs : now;
            used = true;
        }
        if (!tokens)
            return false;
        --tokens;
        return true;
    }
    // Whether admit() would take one now, without taking it.
    bool available(uint32_t now, uint8_t burst, uint32_t refillMs) const
    {
        return tokens || (used ? (now - last) / refillMs > 0 : burst > 0);
    }

  private:
    uint32_t last = 0;
    uint8_t tokens = 0;
    bool used = false;
};

// A frame stays known for twice the freshness window and a little more: one stamped two minutes ahead of the clock
// is still refused as a copy when it comes back after the cache would otherwise have forgotten it.
constexpr uint32_t DEDUP_MS = uint32_t(2 * FRESHNESS_MS + 10000);

template <size_t Capacity> class DedupCache
{
  public:
    // The start of the digest is enough to tell frames apart, and twice as many fit in the same room.
    static constexpr size_t KEY = 11;
    bool contains(const Digest &digest, uint32_t now, uint32_t lifetime) const
    {
        for (const auto &entry : entries)
            if (entry.used && std::equal(entry.key.begin(), entry.key.end(), digest.begin()) &&
                Throttle::isWithinTimespanMsAt(entry.at, lifetime, now))
                return true;
        return false;
    }
    // Never refuses: entries are written in time order, so the next place is the oldest one, expired or not. A flood
    // must not stop the bridge; the limits per link and per sender keep it from pushing others out early.
    Result insert(const Digest &digest, uint32_t now, uint32_t lifetime)
    {
        if (contains(digest, now, lifetime))
            return Result::Duplicate;
        auto &entry = entries[next];
        std::copy_n(digest.begin(), KEY, entry.key.begin());
        entry.at = now;
        entry.used = true;
        next = (next + 1) % Capacity;
        return Result::Ok;
    }

  private:
    struct Entry {
        std::array<uint8_t, KEY> key{};
        bool used = false;
        uint32_t at = 0;
    };
    std::array<Entry, Capacity> entries{};
    size_t next = 0;
};

struct Peer {
    PeerId id{};
    Announcement announcement{};
    uint32_t seenAt = 0;
    bool used = false;
    // When it last announced itself on this radio's Bluetooth side, relayed by phones or not (not through the
    // tunnel); 0 never.
    uint32_t localAt = 0;
    // When it last announced itself directly, on its own Bluetooth link to this radio (TTL 7); 0 never. Only this
    // keeps its place before relayed ones: a relayed announce can come from anyone.
    uint32_t directAt = 0;
    // The same time, kept when it gives its place on the link number away (see PeerTable::announce): until
    // DIRECT_MS from it, its keys are its own.
    uint32_t heldAt = 0;
    // The Bluetooth link it last announced itself on directly.
    uint16_t link = 0xffff;
    // When it last announced itself directly on that link (not cleared after minutes, as a phone connected all
    // along keeps it; only after a day, so the time cannot come round again).
    uint32_t linkAt = 0;
    // It wrote to a LoRa node through this bridge lately (a conversation holds it): its place is not given to
    // another, so that a name meant for it is still told from the names that look like it.
    bool wrote = false;
    RateGate traffic;
    // Frames that are not signed only name their sender: they get a smaller share of their own, one for each
    // Bluetooth place they come through (the last one for the tunnel). Frames that name a phone from another link
    // spend that link's share, never the one the phone's own frames use.
    std::array<RateBucket, 4> claims;
    RateBucket lora;
    RateGate presence;
};

class PeerTable
{
  public:
    static constexpr size_t CAPACITY = 24;
    static constexpr uint32_t STALE_MS = 300000;
    // A phone heard directly in this time keeps its keys against an announce that does not come over its link.
    static constexpr uint32_t DIRECT_MS = 180000;
    // Identities that count as direct on one link: its phone, and the next one that takes the link number over.
    static constexpr size_t LINK_IDENTITIES = 2;
    // Identities direct on one link number within DIRECT_MS, over all the connections that had it.
    static constexpr size_t LINK_RECENT = 4;
    // `link`: the Bluetooth link a phone announced itself on directly, else NO_LINK (LoRa, relayed by phones). At
    // most LINK_IDENTITIES count as direct on one link; the others are kept as if relayed. `openedAt`: millis() when
    // the connection now on that link opened (0: unknown); identities announced on it before then are not counted.
    Result announce(Crypto &crypto, Bytes frame, uint64_t nowUtc, uint32_t now, Peer *&peer, uint16_t link = 0xffff,
                    uint32_t openedAt = 0);
    Result authenticate(Crypto &crypto, Bytes frame, uint64_t nowUtc, uint32_t now, Peer *&peer, uint16_t link = 0xffff,
                        uint32_t openedAt = 0);
    Peer *find(const PeerId &id);
    size_t size() const;
    bool nicknameShared(const Peer &peer) const;
    // The peer kept in slot `index` (0 to CAPACITY - 1), if any.
    Peer *slot(size_t index) { return index < entries.size() && entries[index].used ? &entries[index] : nullptr; }

  private:
    std::array<Peer, CAPACITY> entries{};
};

class BleReassembly
{
  public:
    Result accept(const Packet &fragment, uint32_t now, Frame &output);
    void expire(uint32_t now);
    static constexpr size_t CAPACITY = 3;
    static constexpr size_t MAX_FRAGMENTS = 32;

    bool empty() const
    {
        return std::none_of(entries.begin(), entries.end(), [](const auto &entry) { return entry.used; });
    }

  private:
    struct Assembly {
        PeerId sender{};
        PeerId id{};
        uint64_t timestamp = 0;
        uint32_t started = 0;
        uint16_t count = 0;
        uint8_t originalType = 0;
        uint8_t minimumTtl = 0;
        bool used = false;
        std::array<uint16_t, MAX_FRAGMENTS> sizes{};
        std::array<uint16_t, MAX_FRAGMENTS> offsets{};
        std::array<uint8_t, MAX_FRAME> bytes{};
        size_t occupied = 0;
    };
    std::array<Assembly, CAPACITY> entries{};
};

} // namespace bitchat
