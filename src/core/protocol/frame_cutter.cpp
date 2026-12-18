#include "frame_cutter.hpp"

#include "../i18n.hpp"

namespace sekimori::protocol {

std::string FrameCutter::datagram_error(std::size_t size, std::size_t length) {
  if (length == 0) return tr("a datagram of {0} bytes is shorter than a frame", size);
  return tr("a datagram of {0} bytes holds a frame of {1} bytes", size, length);
}

Measured Delimited::operator()(const Bytes& b) const {
  if (b.empty()) return Measured::need_more();
  auto in = [](const std::string& set, std::uint8_t c) { return set.find(static_cast<char>(c)) != std::string::npos; };
  if (!starts_.empty() && !in(starts_, b[0])) {
    std::size_t k = 1;
    while (k < b.size() && !in(starts_, b[k])) ++k;
    return Measured::frame(k);
  }
  for (std::size_t i = starts_.empty() ? 0 : 1; i < b.size(); ++i) {
    if (restart_ && in(starts_, b[i])) return Measured::frame(i);
    if (!in(ends_, b[i])) continue;
    std::size_t n = i + 1;
    if (lf_after_cr_ && b[i] == '\r' && n < b.size() && b[n] == '\n') ++n;
    n += trailer_;
    return n <= b.size() ? Measured::frame(n) : Measured::need_more();
  }
  if (b.size() > max_) return Measured::bad(tr("a frame of {0} bytes without an end; discarded", b.size()));
  return Measured::need_more();
}

}  // namespace sekimori::protocol
