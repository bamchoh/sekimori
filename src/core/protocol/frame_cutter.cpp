#include "frame_cutter.hpp"

#include "../i18n.hpp"

namespace sekimori::protocol {

std::string FrameCutter::datagram_error(std::size_t size, std::size_t length) {
  if (length == 0) return tr("a datagram of {0} bytes is shorter than a frame", size);
  return tr("a datagram of {0} bytes holds a frame of {1} bytes", size, length);
}

}  // namespace sekimori::protocol
