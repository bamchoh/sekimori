#pragma once
// Two channels joined in memory: what one sends, the other receives.
// For tests and for running a scenario against the built-in server without a port.
#include <utility>

#include <asio.hpp>

#include "channel.hpp"

namespace sekimori::transport {

// datagram: deliver each send as one on_data (like UDP); otherwise a byte stream.
std::pair<ChannelPtr, ChannelPtr> make_loopback_pair(asio::io_context& io, bool datagram = false);

}  // namespace sekimori::transport
