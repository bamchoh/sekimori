#include <doctest/doctest.h>

#include <filesystem>
#include <random>

#include <nlohmann/json.hpp>

#include "http/api.hpp"

using namespace sekimori;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {
struct TempDir {
  TempDir() {
    path = fs::temp_directory_path() / ("sekimori-test-" + std::to_string(std::random_device{}()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  fs::path path;
};

http::Request req(const std::string& method, const std::string& path, const std::string& body = "") {
  http::Request r;
  r.method = method;
  r.path = path;
  r.body = body;
  return r;
}
}  // namespace

TEST_CASE("files are saved, listed, read and deleted inside the workspace") {
  TempDir dir;
  LogBuffer log;
  scenario::ServerHost host(log);
  http::Api api({dir.path, "<html></html>", "test"}, log, host);

  auto put = api.handle(req("PUT", "/api/files/scenarios/日本語.yaml", "name: x\n"));
  CHECK(put.status == 200);
  auto list = json::parse(api.handle(req("GET", "/api/files")).body);
  REQUIRE(list["files"].size() == 1);
  CHECK(list["files"][0]["path"] == "scenarios/日本語.yaml");
  auto got = api.handle(req("GET", "/api/files/scenarios/日本語.yaml"));
  CHECK(got.status == 200);
  CHECK(got.body == "name: x\n");
  CHECK(api.handle(req("DELETE", "/api/files/scenarios/日本語.yaml")).status == 200);
  CHECK(api.handle(req("GET", "/api/files/scenarios/日本語.yaml")).status == 404);
}

TEST_CASE("paths outside the workspace are refused") {
  TempDir dir;
  LogBuffer log;
  scenario::ServerHost host(log);
  http::Api api({dir.path, "", "test"}, log, host);
  CHECK(api.resolve("../x").empty());
  CHECK(api.resolve("a/../../x").empty());
  CHECK(api.resolve("/etc/passwd").empty());
  CHECK_FALSE(api.resolve("a/b.yaml").empty());
  CHECK(api.handle(req("PUT", "/api/files/../evil.yaml", "x")).status == 400);
}

TEST_CASE("run, validate and the live server through the API") {
  TempDir dir;
  LogBuffer log;
  scenario::ServerHost host(log);
  http::Api api({dir.path, "", "test"}, log, host);

  auto bad = json::parse(api.handle(req("POST", "/api/validate", "steps: 1")).body);
  CHECK(bad["ok"] == false);

  // A server file is checked as one, and running it says to start it instead.
  const char* server_file = "protocol: modbus-tcp\nlisten: { type: tcp, host: 0.0.0.0, port: 502 }\n";
  auto server_ok = json::parse(api.handle(req("POST", "/api/validate", server_file)).body);
  CHECK(server_ok["ok"] == true);
  CHECK(server_ok["kind"] == "server");
  CHECK(server_ok["listen"] == "tcp 0.0.0.0:502");
  auto server_bad = json::parse(api.handle(req("POST", "/api/validate", "listen: { type: tcp, port: 70000 }")).body);
  CHECK(server_bad["ok"] == false);
  auto run_server = api.handle(req("POST", "/api/run", server_file));
  CHECK(run_server.status == 400);
  CHECK(run_server.body.find("Start as server") != std::string::npos);

  auto run = api.handle(req("POST", "/api/run", R"(
target: { type: builtin }
steps:
  - request: { function: read_coils, address: 0, count: 2 }
    expect: { values: [0, 0] }
)"));
  CHECK(run.status == 200);
  CHECK(json::parse(run.body)["passed"] == true);

  auto start = api.handle(req("POST", "/api/server", "listen: { type: tcp, host: 127.0.0.1, port: 0 }\n"));
  REQUIRE(start.status == 200);
  CHECK(json::parse(start.body)["running"] == true);
  auto faults = api.handle(req("PUT", "/api/server/faults", "- { action: exception, exception_code: 6 }"));
  CHECK(json::parse(faults.body)["faults"][0]["exception_code"] == 6);

  auto put = api.handle(req("PUT", "/api/server/memory", R"({"area": "holding_registers", "address": 10, "values": [7, -1]})"));
  CHECK(put.status == 200);
  CHECK(api.handle(req("PUT", "/api/server/memory", R"({"area": "nope", "address": 0, "values": [1]})")).status == 400);
  CHECK(api.handle(req("PUT", "/api/server/memory", "not json")).status == 400);
  auto get = req("GET", "/api/server/memory");
  get.query = {{"area", "holding_registers"}, {"address", "10"}, {"count", "3"}};
  auto mem = json::parse(api.handle(get).body);
  CHECK(mem["values"] == json::array({7, 65535, 0}));
  get.query["count"] = "0";
  CHECK(api.handle(get).status == 400);

  // Restart: the same settings and the live faults; the values start again.
  auto restarted = api.handle(req("POST", "/api/server/restart"));
  REQUIRE(restarted.status == 200);
  auto rs = json::parse(restarted.body);
  CHECK(rs["running"] == true);
  CHECK(rs["faults"].size() == 1);
  CHECK(rs["faults"][0]["exception_code"] == 6);
  get.query["count"] = "1";
  CHECK(json::parse(api.handle(get).body)["values"] == json::array({0}));
  CHECK(json::parse(api.handle(req("DELETE", "/api/server")).body)["running"] == false);
  CHECK(api.handle(req("PUT", "/api/server/faults", "[]")).status == 409);
  CHECK(api.handle(req("POST", "/api/server/restart")).status == 409);
  CHECK(api.handle(req("GET", "/api/server/memory")).status == 409);

  auto entries = json::parse(api.handle(req("GET", "/api/log")).body)["entries"];
  CHECK(entries.size() > 0);
}

TEST_CASE("the UI's settings are kept in their file between starts") {
  TempDir dir;
  LogBuffer log;
  scenario::ServerHost host(log);
  fs::path file = dir.path / "app" / "ui-state.json";
  {
    http::Api api({dir.path / "ws", "", "test", file}, log, host);
    CHECK(json::parse(api.handle(req("GET", "/api/ui-state")).body) == json::object());
    CHECK(api.handle(req("PUT", "/api/ui-state", R"({"sekimori.lang":"en"})")).status == 200);
    CHECK(api.handle(req("PUT", "/api/ui-state", "[1]")).status == 400);
  }
  http::Api again({dir.path / "ws", "", "test", file}, log, host);
  auto got = json::parse(again.handle(req("GET", "/api/ui-state")).body);
  CHECK(got["sekimori.lang"] == "en");
}

TEST_CASE("the file list says which YAML files are server files and which are scenarios") {
  TempDir dir;
  LogBuffer log;
  scenario::ServerHost host(log);
  http::Api api({dir.path, "", "test"}, log, host);
  api.handle(req("PUT", "/api/files/a.yaml", "name: x\ntarget: {type: builtin}\nsteps: []\n"));
  api.handle(req("PUT", "/api/files/s.yaml", "protocol: modbus-tcp\nlisten: {type: tcp, port: 502}\n"));
  api.handle(req("PUT", "/api/files/n.txt", "hello"));
  auto list = json::parse(api.handle(req("GET", "/api/files")).body)["files"];
  REQUIRE(list.size() == 3);
  CHECK(list[0]["kind"] == "scenario");
  CHECK_FALSE(list[1].contains("kind"));
  CHECK(list[2]["kind"] == "server");
}
