// EtherNet/IP I/O (implicit messaging), the adapter side: Forward Open of class 1 connections,
// the cyclic data on the I/O port, timeouts, Forward Close, faults and the Assembly object.
#include <doctest/doctest.h>

#include "byte_order.hpp"
#include "enip/cip.hpp"
#include "enip/io.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

const char* kServer = R"({
  tags: { Status: DINT, Speed: REAL, Out: "SINT[4]", Flags: "BOOL[32]" },
  assemblies: { 100: [Status, Speed], 150: Out, 101: 8, 102: Flags }
})";

const std::string kScanner = "10.0.0.5:2222";

// A session on the kit's main channel. Returns its handle.
std::uint32_t register_session(testing::ServerKit& kit) {
  enip::Encap e;
  e.command = enip::encap::register_session;
  e.data = {1, 0, 0, 0};
  Bytes reply = kit.exchange(enip::build_encap(e));
  REQUIRE(reply.size() >= enip::encap_header);
  return enip::parse_encap(reply).session;
}

struct Opened {
  enip::MrReply reply;
  std::vector<enip::CpfItem> items;  // after the data item
};

// Sends a (Large) Forward Open with a T->O sockaddr item for the scanner (10.0.0.5:2222).
Opened send_open(testing::ServerKit& kit, std::uint32_t session, const enip::ForwardOpen& fo, bool sockaddr = true) {
  enip::MrRequest mr;
  mr.service = fo.large ? enip::service::large_forward_open : enip::service::forward_open;
  mr.path = {0x20, 0x06, 0x24, 0x01};
  mr.data = enip::build_forward_open(fo);
  std::vector<enip::CpfItem> items = {{0x0000, {}}, {0x00B2, enip::build_mr_request(mr)}};
  if (sockaddr) items.push_back({0x8001, enip::sockaddr_data(0x0A000005, 2222)});
  enip::Encap e;
  e.command = enip::encap::send_rr_data;
  e.session = session;
  e.data = {0, 0, 0, 0, 0, 0};
  Bytes cpf = enip::build_cpf(items);
  e.data.insert(e.data.end(), cpf.begin(), cpf.end());
  Bytes answer = kit.exchange(enip::build_encap(e));
  REQUIRE(answer.size() >= enip::encap_header);
  auto reply_items = enip::parse_cpf(enip::parse_encap(answer).data, 6);
  REQUIRE(reply_items);
  REQUIRE(reply_items->size() >= 2);
  auto r = enip::parse_mr_reply((*reply_items)[1].data);
  REQUIRE(r);
  return {*r, std::vector<enip::CpfItem>(reply_items->begin() + 2, reply_items->end())};
}

enip::ForwardOpen owner(std::uint32_t out_point = 150, std::uint32_t in_point = 100) {
  enip::ForwardOpen fo;
  fo.tick = 0x0A;
  fo.timeout_ticks = 0x05;
  fo.t_o_id = 0x00ABCDEF;
  fo.serial = 0x1234;
  fo.vendor = 0x1337;
  fo.originator = 0x42;
  fo.multiplier = 0;  // timeout: 4 x RPI
  fo.o_t_rpi = fo.t_o_rpi = 10000;
  fo.o_t = {2 + 4 + 4, false, enip::ConnType::PointToPoint, 0};  // sequence, run/idle, SINT[4]
  fo.t_o = {2 + 8, false, enip::ConnType::PointToPoint, 0};      // sequence, DINT + REAL
  fo.trigger = 0x01;
  fo.path = {0x20, 0x04, 0x24, 0x01, 0x2C, static_cast<std::uint8_t>(out_point), 0x2C, static_cast<std::uint8_t>(in_point)};
  return fo;
}

// An O->T packet: sequence count, run/idle header, data.
Bytes o_t_packet(std::uint32_t id, std::uint32_t sequence, bool run, const Bytes& data) {
  enip::IoPacket p;
  p.id = id;
  p.sequence = sequence;
  put_le16(p.data, sequence);
  put_le32(p.data, run ? 1 : 0);
  p.data.insert(p.data.end(), data.begin(), data.end());
  return enip::build_io_packet(p);
}

std::uint16_t ext(const enip::MrReply& r) { return r.extended.empty() ? 0 : r.extended[0]; }

}  // namespace

TEST_CASE("EtherNet/IP I/O frames") {
  for (bool large : {false, true}) {
    auto fo = owner();
    fo.large = large;
    fo.o_t.variable = true;
    fo.t_o.type = enip::ConnType::Multicast;
    auto back = enip::parse_forward_open(enip::build_forward_open(fo), large);
    REQUIRE(back);
    CHECK(back->o_t_rpi == 10000);
    CHECK(back->t_o_rpi == 10000);
    CHECK(back->o_t.size == 10);
    CHECK(back->o_t.variable);
    CHECK(back->o_t.type == enip::ConnType::PointToPoint);
    CHECK(back->t_o.type == enip::ConnType::Multicast);
    CHECK(back->transport_class() == 1);
    CHECK(back->path == fo.path);
  }
  // Rockwell's 16-bit parameters: 0x4806 = point to point, fixed, scheduled priority, 6 bytes.
  auto p = enip::parse_net_params(0x4806, false);
  CHECK(p.type == enip::ConnType::PointToPoint);
  CHECK(p.size == 6);
  CHECK(p.priority == 2);
  CHECK(enip::parse_net_params(0x2810, false).type == enip::ConnType::Multicast);

  auto path = enip::parse_connection_path(*parse_hex("34 04 00 00 00 00 00 00 00 00 20 04 24 97 2C 96 2C 64"));
  REQUIRE(path);
  CHECK(path->class_id == 4u);
  CHECK(path->config == 0x97u);
  CHECK(path->points == std::vector<std::uint32_t>{0x96, 0x64});
  path = enip::parse_connection_path(*parse_hex("20 04 24 01 24 96 24 64"));  // points as instances
  REQUIRE(path);
  CHECK(path->points == std::vector<std::uint32_t>{0x96, 0x64});
  path = enip::parse_connection_path(*parse_hex("20 04 25 00 E8 03 80 02 01 02 03 04 2D 00 96 00 2C 64"));
  REQUIRE(path);
  CHECK(path->config == 1000u);
  CHECK(to_hex(path->config_data) == "01 02 03 04");
  CHECK(path->points == std::vector<std::uint32_t>{0x96, 0x64});
  CHECK_FALSE(enip::parse_connection_path(*parse_hex("20 04 77 00")));

  enip::IoPacket io{0x11223344, 7, {1, 0, 0xAA}};
  Bytes b = enip::build_io_packet(io);
  CHECK(to_hex(b) == "02 00 02 80 08 00 44 33 22 11 07 00 00 00 B1 00 03 00 01 00 AA");
  auto back = enip::parse_io_packet(b);
  REQUIRE(back);
  CHECK(back->id == 0x11223344);
  CHECK(back->sequence == 7);
  CHECK(back->data == io.data);
  CHECK_FALSE(enip::parse_io_packet(*parse_hex("01 00 B1 00 00 00")));

  CHECK(to_hex(enip::sockaddr_data(0xEFC00100, 2222)) == "00 02 08 AE EF C0 01 00 00 00 00 00 00 00 00 00");
  CHECK(enip::ip_text(0xEFC00100) == "239.192.1.0");
}

TEST_CASE("EtherNet/IP I/O: an exclusive owner connection") {
  testing::ServerKit kit("enip", kServer);
  kit.memory_set("Status", 0, 0x01020304);
  kit.memory_set("Speed", 0, 1.5);
  auto session = register_session(kit);
  auto opened = send_open(kit, session, owner());
  REQUIRE(opened.reply.general == 0);
  std::uint32_t o_t = get_le32(opened.reply.data, 0);
  CHECK(get_le32(opened.reply.data, 4) == 0x00ABCDEF);  // point to point T->O: the scanner's id
  CHECK(get_le16(opened.reply.data, 8) == 0x1234);
  CHECK(get_le32(opened.reply.data, 16) == 10000);  // APIs
  CHECK(get_le32(opened.reply.data, 20) == 10000);
  CHECK(opened.items.empty());
  CHECK(kit.logged(LogKind::Info, "I/O connection opened"));

  // T->O: every RPI, to the address in the request's sockaddr item.
  kit.peer_datagrams(kScanner);
  kit.run_for(60);
  auto sent = kit.peer_datagrams(kScanner);
  REQUIRE(sent.size() >= 3);
  CHECK(sent.size() <= 9);
  auto first = enip::parse_io_packet(sent[0]);
  auto second = enip::parse_io_packet(sent[1]);
  REQUIRE(first);
  REQUIRE(second);
  CHECK(first->id == 0x00ABCDEF);
  CHECK(second->sequence == first->sequence + 1);
  CHECK(get_le16(second->data, 0) == static_cast<std::uint16_t>(get_le16(first->data, 0) + 1));
  CHECK(to_hex(Bytes(first->data.begin() + 2, first->data.end())) == "04 03 02 01 00 00 C0 3F");
  // A cyclic packet is not logged byte by byte.
  for (const auto& e : kit.log()) CHECK_FALSE((e.kind == LogKind::Tx && e.peer.find("10.0.0.5") != std::string::npos));

  // O->T in run mode writes the output assembly; idle keeps it.
  kit.peer_send(kScanner, o_t_packet(o_t, 1, true, {1, 2, 3, 0xFF}));
  CHECK(kit.memory_get("Out", 0) == 1);
  CHECK(kit.memory_get("Out", 3) == -1);
  kit.peer_send(kScanner, o_t_packet(o_t, 2, false, {9, 9, 9, 9}));
  CHECK(kit.memory_get("Out", 0) == 1);
  CHECK(kit.logged(LogKind::Info, "idle"));
  // An old sequence number is ignored.
  kit.peer_send(kScanner, o_t_packet(o_t, 1, true, {7, 7, 7, 7}));
  CHECK(kit.memory_get("Out", 0) == 1);
  kit.peer_send(kScanner, o_t_packet(o_t, 3, true, {5, 6, 7, 8}));
  CHECK(kit.memory_get("Out", 3) == 8);

  // A second owner of assembly 150 is refused; the same serial is a duplicate.
  auto other = owner();
  other.serial = 0x2000;
  auto r = send_open(kit, session, other);
  CHECK(r.reply.general == 0x01);
  CHECK(ext(r.reply) == 0x0106);
  r = send_open(kit, session, owner());
  CHECK(ext(r.reply) == 0x0100);

  // No O->T for 4 x RPI: the connection times out and T->O stops.
  kit.run_for(80);
  CHECK(kit.logged(LogKind::Error, "timed out"));
  kit.run_for(5);  // a packet still on its way
  kit.peer_datagrams(kScanner);
  kit.run_for(40);
  CHECK(kit.peer_datagrams(kScanner).empty());
  // The owner is gone: assembly 150 can be opened again.
  r = send_open(kit, session, other);
  CHECK(r.reply.general == 0);
}

TEST_CASE("EtherNet/IP I/O: Forward Close, sizes and connection points") {
  testing::ServerKit kit("enip", kServer);
  auto session = register_session(kit);
  auto fo = owner();
  fo.o_t_rpi = 1000000;  // a long watchdog
  REQUIRE(send_open(kit, session, fo).reply.general == 0);
  kit.run_for(30);
  CHECK_FALSE(kit.peer_datagrams(kScanner).empty());

  enip::MrRequest close;
  close.service = enip::service::forward_close;
  close.path = {0x20, 0x06, 0x24, 0x01};
  close.data = {0x0A, 0x05};
  put_le16(close.data, 0x1234);
  put_le16(close.data, 0x1337);
  put_le32(close.data, 0x42);
  close.data.insert(close.data.end(), {0x02, 0x00, 0x20, 0x04, 0x24, 0x01});
  enip::Encap e;
  e.command = enip::encap::send_rr_data;
  e.session = session;
  e.data = {0, 0, 0, 0, 0, 0};
  Bytes cpf = enip::build_cpf({{0x0000, {}}, {0x00B2, enip::build_mr_request(close)}});
  e.data.insert(e.data.end(), cpf.begin(), cpf.end());
  CHECK_FALSE(kit.exchange(enip::build_encap(e)).empty());
  CHECK(kit.logged(LogKind::Info, "closed by Forward Close"));
  kit.peer_datagrams(kScanner);
  kit.run_for(30);
  CHECK(kit.peer_datagrams(kScanner).empty());

  auto bad = owner();
  bad.o_t.size = 9;
  auto r = send_open(kit, session, bad);
  CHECK(ext(r.reply) == 0x0109);
  REQUIRE(r.reply.extended.size() == 2);
  CHECK(r.reply.extended[1] == 10);  // the size that fits
  bad = owner();
  bad.t_o.size = 99;
  CHECK(ext(send_open(kit, session, bad).reply) == 0x0109);
  CHECK(ext(send_open(kit, session, owner(150, 77)).reply) == 0x0117);
  CHECK(ext(send_open(kit, session, owner(77, 100)).reply) == 0x0117);
  bad = owner();
  bad.t_o_rpi = 100;
  CHECK(ext(send_open(kit, session, bad).reply) == 0x0111);
  CHECK(kit.logged(LogKind::Error, "Forward Open refused"));

  // A byte-count assembly is a SINT tag; a BOOL array is its DWORDs.
  auto bytes = owner(150, 101);
  bytes.t_o.size = 2 + 8;
  CHECK(send_open(kit, session, bytes).reply.general == 0);
}

TEST_CASE("EtherNet/IP I/O: input only, multicast and listen only") {
  testing::ServerKit kit("enip", kServer);
  kit.memory_set("Flags", 3, 1);
  auto session = register_session(kit);
  // Listen only first: no connection sends assembly 102 yet.
  auto listen = owner(199, 102);
  listen.serial = 3;
  listen.o_t.size = 0;
  listen.t_o = {2 + 4, false, enip::ConnType::Multicast, 0};
  CHECK(ext(send_open(kit, session, listen).reply) == 0x0119);

  auto input = owner(198, 102);
  input.serial = 2;
  input.o_t.size = 0;  // heartbeat
  input.t_o = {2 + 4, false, enip::ConnType::Multicast, 0};
  input.o_t_rpi = 1000000;
  auto r = send_open(kit, session, input);
  REQUIRE(r.reply.general == 0);
  std::uint32_t t_o = get_le32(r.reply.data, 4);
  REQUIRE(r.items.size() == 1);
  CHECK(r.items[0].type == 0x8001);
  std::uint32_t ip = 0;
  std::uint16_t port = 0;
  REQUIRE(enip::parse_sockaddr(r.items[0].data, ip, port));
  CHECK(enip::ip_text(ip) == "239.192.1.0");
  CHECK(port == 2222);

  // Listen only now shares the stream (same T->O id).
  listen.o_t_rpi = 1000000;
  r = send_open(kit, session, listen);
  REQUIRE(r.reply.general == 0);
  CHECK(get_le32(r.reply.data, 4) == t_o);
  // Another RPI cannot share it.
  auto other = input;
  other.serial = 4;
  other.t_o_rpi = 20000;
  CHECK(ext(send_open(kit, session, other).reply) == 0x0111);

  kit.run_for(40);
  auto sent = kit.peer_datagrams("239.192.1.0:2222");
  REQUIRE(sent.size() >= 2);
  auto p = enip::parse_io_packet(sent.back());
  REQUIRE(p);
  CHECK(p->id == t_o);
  CHECK(to_hex(p->data).substr(6) == "08 00 00 00");  // Flags[3] in the first DWORD
  CHECK(kit.peers().size() == 1);
}

TEST_CASE("EtherNet/IP I/O faults and the Assembly object") {
  testing::ServerKit kit("enip", kServer);
  auto session = register_session(kit);
  kit.faults("[ { function: io, unit: 100, action: no_response, skip: 1, count: 3 } ]");
  auto fo = owner();
  fo.o_t_rpi = 1000000;
  REQUIRE(send_open(kit, session, fo).reply.general == 0);
  kit.run_for(55);
  auto sent = kit.peer_datagrams(kScanner);
  REQUIRE(sent.size() >= 2);
  auto a = enip::parse_io_packet(sent[0]);
  auto b = enip::parse_io_packet(sent[1]);
  CHECK(b->sequence == a->sequence + 4);  // three packets were not sent
  CHECK(kit.logged(LogKind::Fault, "no_response"));

  kit.faults("[ { function: io, action: wrong_transaction_id, count: 1 } ]");
  kit.peer_datagrams(kScanner);
  kit.run_for(25);
  sent = kit.peer_datagrams(kScanner);
  // One packet (count: 1) goes with another id. A packet sent before the rule may still arrive first.
  int wrong = 0;
  for (const auto& d : sent) wrong += enip::parse_io_packet(d)->id == 0x00ABCDEF + 1 ? 1 : 0;
  CHECK(wrong == 1);

  kit.faults("[ { function: io, action: disconnect } ]");
  kit.run_for(25);
  CHECK(kit.logged(LogKind::Info, "closed by a fault rule"));
  kit.run_for(5);  // a packet still on its way
  kit.peer_datagrams(kScanner);
  kit.run_for(25);
  CHECK(kit.peer_datagrams(kScanner).empty());
  kit.faults("[]");

  // Get / Set Attribute Single on the Assembly object (class 4).
  auto explicit_request = [&](const enip::MrRequest& mr) {
    enip::Encap e;
    e.command = enip::encap::send_rr_data;
    e.session = session;
    e.data = {0, 0, 0, 0, 0, 0};
    Bytes cpf = enip::build_cpf({{0x0000, {}}, {0x00B2, enip::build_mr_request(mr)}});
    e.data.insert(e.data.end(), cpf.begin(), cpf.end());
    auto items = enip::parse_cpf(enip::parse_encap(kit.exchange(enip::build_encap(e))).data, 6);
    REQUIRE(items);
    return *enip::parse_mr_reply((*items)[1].data);
  };
  enip::MrRequest set{enip::service::set_attribute_single, enip::logical_path(4, 150, 3), {1, 2, 3, 4}};
  CHECK(explicit_request(set).general == 0);
  CHECK(kit.memory_get("Out", 2) == 3);
  set.data = {1};
  CHECK(explicit_request(set).general == 0x13);
  kit.memory_set("Status", 0, 5);
  auto got = explicit_request({enip::service::get_attribute_single, enip::logical_path(4, 100, 3), {}});
  CHECK(to_hex(got.data) == "05 00 00 00 00 00 00 00");
  got = explicit_request({enip::service::get_attribute_single, enip::logical_path(4, 100, 4), {}});
  CHECK(to_hex(got.data) == "08 00");
  CHECK(explicit_request({enip::service::get_attribute_single, enip::logical_path(4, 5, 3), {}}).general == 0x05);
}

TEST_CASE("EtherNet/IP I/O config is checked") {
  auto parse = [](const std::string& yaml) { protocol::find("enip")->parse_server_options(YAML::Load(yaml)); };
  CHECK_NOTHROW(parse("{ tags: { A: DINT }, assemblies: { 100: A }, io: { port: 2223, run_idle: false } }"));
  CHECK_THROWS(parse("{ assemblies: { 100: Missing } }"));
  CHECK_THROWS(parse("{ assemblies: { 198: 4 } }"));
  CHECK_THROWS(parse("{ assemblies: { 100: [] } }"));
  CHECK_THROWS(parse("{ io: { multicast: 10.0.0.1 } }"));
  CHECK_THROWS(parse("{ io: { speed: 1 } }"));
  const auto* p = protocol::find("enip");
  auto with = p->parse_server_options(YAML::Load("{ assemblies: { 101: 4 } }"));
  auto extra = p->extra_listeners(*with);
  REQUIRE(extra.size() == 2);  // UDP discovery, then I/O
  CHECK(extra[1].type == "udp");
  CHECK(extra[1].port == 2222);
  CHECK(p->extra_listeners(*p->parse_server_options(YAML::Load("{ tags: { A: INT } }"))).size() == 1);
  CHECK(p->parse_function("io") == enip::kIoFunction);
}
