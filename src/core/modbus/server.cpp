#include "server.hpp"

#include "../i18n.hpp"

namespace sekimori::modbus {

std::shared_ptr<Server> Server::create(asio::io_context& io, ServerOptions options, std::shared_ptr<protocol::Memory> store,
                                       std::shared_ptr<FaultInjector> faults) {
  protocol::ServerSettings s;
  s.memory = store ? std::move(store) : std::make_shared<protocol::Memory>(memory_areas());
  s.faults = faults ? std::move(faults) : std::make_shared<FaultInjector>();
  return std::make_shared<Server>(io, options, std::move(s));
}

void Server::on_attached(const SessionPtr& s) {
  s->framer.emplace(options_.mode, Framer::Side::Request);
  s->gap = std::make_shared<asio::steady_timer>(io());
}

void Server::on_closed(const SessionPtr& s) { s->gap->cancel(); }

void Server::cut(const SessionPtr& s, const Framer::Output& out) {
  for (auto& e : out.errors) error(s, e);
  for (auto& f : out.frames) on_frame(s, f);
}

void Server::on_data(const SessionPtr& s, const Bytes& data) {
  Framer::Output out;
  if (s->channel->is_datagram()) {
    s->framer->feed_datagram(data, out);
  } else {
    s->framer->feed(data, out);
  }
  cut(s, out);
  if (options_.mode == Mode::Rtu && s->framer->has_pending()) {
    // A frame of unknown length ends when the line goes quiet.
    std::weak_ptr<Server> weak = std::static_pointer_cast<Server>(shared_from_this());
    std::weak_ptr<SessionT> ws = s;
    s->gap->expires_after(std::chrono::milliseconds(options_.rtu_gap_ms));
    s->gap->async_wait([weak, ws](std::error_code ec) {
      auto self = weak.lock();
      auto s = ws.lock();
      if (ec || !self || !s) return;
      Framer::Output idle;
      s->framer->flush_idle(idle);
      self->cut(s, idle);
    });
  }
}

void Server::on_frame(const SessionPtr& s, const Bytes& frame) {
  std::string why;
  auto adu = parse_adu(options_.mode, frame, why);
  if (!adu) {
    error(s, tr("{0}, no response", why));
    return;
  }
  if (options_.mode == Mode::Tcp && adu->protocol_id != 0) {
    error(s, tr("protocol id is not 0, no response"));
    return;
  }
  if (adu->pdu.empty()) {
    error(s, tr("empty PDU, no response"));
    return;
  }
  bool broadcast = options_.mode != Mode::Tcp && adu->unit == 0;
  if (!broadcast && options_.unit && *options_.unit != adu->unit) {
    info(s, tr("unit {0} is not ours, no response", adu->unit));
    return;
  }
  Bytes response = process_request(memory(), adu->pdu);
  if (broadcast) return;  // Modbus over serial line: broadcasts are not answered
  respond(s, *adu, std::move(response));
}

void Server::respond(const SessionPtr& s, const Adu& request, Bytes pdu) {
  auto rule = select_fault(s, fault_request(request.pdu, request.unit));
  Adu response{request.transaction_id, 0, request.unit, std::move(pdu)};
  protocol::ResponseFaults faults;
  faults.exception = [&](std::uint32_t code) {
    response.pdu = {static_cast<std::uint8_t>(request.pdu[0] | 0x80), static_cast<std::uint8_t>(code)};
  };
  faults.wrong_transaction_id = [&] { response.transaction_id = static_cast<std::uint16_t>(response.transaction_id + 1); };
  faults.wrong_unit = [&] { response.unit = static_cast<std::uint8_t>(response.unit + 1); };
  faults.wrong_function = [&] {
    response.pdu[0] = static_cast<std::uint8_t>(((response.pdu[0] & 0x7F) % 0x7F) + 1) | (response.pdu[0] & 0x80);
  };
  faults.bad_checksum = [&](Bytes& out) {
    if (options_.mode == Mode::Rtu) {
      out.back() ^= 0xFF;  // the CRC
    } else if (options_.mode == Mode::Ascii) {
      // The LRC's last hex digit, changed to another digit.
      std::uint8_t& c = out[out.size() - 3];
      c = c == '0' ? '1' : '0';
    } else {
      out[5] = static_cast<std::uint8_t>(out[5] + 1);  // MBAP length one too long
    }
  };
  faults.edit(rule);
  Bytes bytes = build_adu(options_.mode, response);
  faults.finish(rule, bytes);
  reply(s, std::move(bytes), rule);
}

}  // namespace sekimori::modbus
