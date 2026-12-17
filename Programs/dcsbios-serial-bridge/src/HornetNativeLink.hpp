#pragma once
/**
 * @file HornetNativeLink.hpp
 * @brief Transport-neutral v2 HELLO negotiation around LinkSession.
 */

#include "HornetNative.hpp"

#include <chrono>
#include <functional>
#include <string_view>
#include <vector>

namespace hornet_native {

/**
 * @brief Starts protocol v2 discovery and reports a link that never answers.
 *
 * Serial ownership remains with the bridge. The bridge supplies bytes through
 * feed(), forwards encoded bytes through session.write, and calls poll() from
 * its serial loop. If no v2 frame arrives within helloWindow, poll() returns
 * true once and calls onHelloTimeout, so the bridge can tell the operator the
 * board is not running Hornet.h firmware (or is still booting).
 */
class NativeLinkNegotiator {
public:
    static constexpr std::chrono::milliseconds kDefaultHelloWindow{2000};

    LinkSession session;
    std::function<void()> onHelloTimeout;
    std::chrono::milliseconds helloWindow = kDefaultHelloWindow;

    void start() {
        timeoutIssued_ = false;
        started_ = true;
        deadline_ = Clock::now() + helloWindow;
        session.start();
    }

    void feed(const uint8_t* data, size_t size) {
        session.feed(data, size);
    }

    bool v2Confirmed() const {
        return session.v2Confirmed();
    }

    bool poll() {
        if (!started_ || timeoutIssued_ || session.v2Confirmed()) return false;
        if (Clock::now() < deadline_) return false;
        timeoutIssued_ = true;
        if (onHelloTimeout) onHelloTimeout();
        return true;
    }

    void reset() {
        started_ = false;
        timeoutIssued_ = false;
        session.reset();
    }

private:
    using Clock = std::chrono::steady_clock;
    Clock::time_point deadline_{};
    bool started_ = false;
    bool timeoutIssued_ = false;
};

/**
 * @brief Composes exporter parsing, v2 serial framing, and state dispatch.
 *
 * This is the bridge-side runtime seam used by the Windows controller: UDP
 * datagrams update the catalogue, while serial bytes drive LinkSession.
 */
class NativeBridgeRuntime {
public:
    NativeLinkNegotiator link;
    CatalogState state;
    std::function<void(const DatagramHeader&, const std::vector<uint16_t>&)> onState;

    ParseResult ingestDatagram(std::string_view datagram) {
        DatagramHeader header;
        ParseStats stats;
        const ParseResult result = parseExporterDatagram(datagram, state, header, stats);
        if (result != ParseResult::Ok) return result;

        std::vector<uint16_t> dirty = state.takeDirty();
        if (link.session.takeFullStateDue()) dirty = state.allIds();
        link.session.sendState(state, dirty);
        if (onState) onState(header, dirty);
        return result;
    }

    void start() { link.start(); }
    void feedSerial(const uint8_t* data, size_t size) { link.feed(data, size); }
    bool poll() { return link.poll(); }
};

} // namespace hornet_native
