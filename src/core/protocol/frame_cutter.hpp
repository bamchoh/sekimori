#pragma once
// Cuts a byte stream (TCP, serial) into frames, for protocols whose frame says its own length
// (a length field: Modbus TCP's MBAP, FINS/TCP, SLMP, EtherNet/IP). The protocol only measures
// the first frame in the buffer; the cutter keeps the bytes between calls.
//
// A datagram (UDP) is one frame by itself: feed_datagram checks the measure agrees.
//
//   protocol::FrameCutter cutter([](const Bytes& b) {
//     if (b.size() < 2) return protocol::Measured::need_more();
//     return protocol::Measured::frame(2 + get_be16(b, 0));
//   });
//   std::vector<Bytes> frames;
//   std::string error;
//   if (!cutter.feed(data, frames, error)) { /* not this protocol: the buffer was dropped */ }
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "../bytes.hpp"

namespace sekimori::protocol {

// What a protocol says about the first frame in a buffer.
struct Measured {
  std::size_t length = 0;  // the whole frame's length; 0 = more bytes are needed to tell
  std::string error;       // not a frame of this protocol (then length is ignored)

  static Measured need_more() { return {}; }
  static Measured frame(std::size_t length) { return {length, {}}; }
  static Measured bad(std::string error) { return {0, std::move(error)}; }
};

using MeasureFrame = std::function<Measured(const Bytes& buffer)>;

// The measure for frames that end with a byte instead of saying their length: text lines up to
// CR, STX ... ETX [checksum], ENQ ... EOT. It is a MeasureFrame itself:
//
//   FrameCutter lines(Delimited("\r", 1024));                                      // Host Link
//   FrameCutter stx(Delimited("\x03", 512).starts("\x02").trailer(1).restart());  // STX..ETX BCC
//
// Bytes before a start byte are cut off as a frame of their own: the protocol discards (and logs)
// a frame that does not begin with one. Longer than max without an end: not this protocol.
class Delimited {
 public:
  // ends: any of these bytes ends a frame.
  Delimited(std::string ends, std::size_t max) : ends_(std::move(ends)), max_(max) {}
  // n bytes after the end byte belong to the frame (a checksum).
  Delimited& trailer(std::size_t n) {
    trailer_ = n;
    return *this;
  }
  // An LF right after a CR end byte belongs to the frame (CR LF), if it has already come.
  Delimited& lf_after_cr() {
    lf_after_cr_ = true;
    return *this;
  }
  // A frame begins with one of these bytes (without: with any byte).
  Delimited& starts(std::string bytes) {
    starts_ = std::move(bytes);
    return *this;
  }
  // A start byte before the end begins a new frame: the one before was cut short.
  Delimited& restart() {
    restart_ = true;
    return *this;
  }

  Measured operator()(const Bytes& buffer) const;

 private:
  std::string ends_;
  std::size_t max_;
  std::size_t trailer_ = 0;
  bool lf_after_cr_ = false;
  std::string starts_;
  bool restart_ = false;
};

class FrameCutter {
 public:
  explicit FrameCutter(MeasureFrame measure) : measure_(std::move(measure)) {}

  // Appends data and cuts every whole frame into frames. On an error, the buffered bytes are
  // dropped (they cannot be resynchronised) and false is returned with the error.
  bool feed(const Bytes& data, std::vector<Bytes>& frames, std::string& error) {
    buffer_.insert(buffer_.end(), data.begin(), data.end());
    while (!buffer_.empty()) {
      Measured m = measure_(buffer_);
      if (!m.error.empty()) {
        error = std::move(m.error);
        buffer_.clear();
        return false;
      }
      if (m.length == 0 || m.length > buffer_.size()) break;
      frames.emplace_back(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(m.length));
      buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(m.length));
    }
    return true;
  }

  // A datagram must be exactly one frame. Returns false (with the error) otherwise.
  bool check_datagram(const Bytes& data, std::string& error) const {
    Measured m = measure_(data);
    if (!m.error.empty()) {
      error = std::move(m.error);
      return false;
    }
    if (m.length != data.size()) {
      error = datagram_error(data.size(), m.length);
      return false;
    }
    return true;
  }

  // Forget a partial frame (a client does this after a timeout).
  void reset() { buffer_.clear(); }
  std::size_t buffered() const { return buffer_.size(); }

 private:
  static std::string datagram_error(std::size_t size, std::size_t length);

  MeasureFrame measure_;
  Bytes buffer_;
};

}  // namespace sekimori::protocol
