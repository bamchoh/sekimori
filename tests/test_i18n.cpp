#include <doctest/doctest.h>

#include <thread>

#include "http/websocket.hpp"
#include "i18n.hpp"
#include "scenario/scenario.hpp"

using namespace sekimori;

TEST_CASE("templates are filled in and translated") {
  CHECK(tr("values [{0}], expected [{1}]", "1, 2", 3) == "values [1, 2], expected [3]");
  {
    i18n::Scope ja(i18n::Lang::Ja);
    CHECK(tr("values [{0}], expected [{1}]", "1, 2", 3) == "値が [1, 2] です（[3] のはず）");
    CHECK(tr("not in the catalog {0}", 1) == "not in the catalog 1");
  }
  CHECK(tr("{1}{0}{9}", "a", "b") == "ba");
  CHECK(tr("{x} {}") == "{x} {}");
  CHECK(tr("{0}", static_cast<std::uint8_t>(7)) == "7");
}

TEST_CASE("the language is per thread under a Scope") {
  i18n::Scope ja(i18n::Lang::Ja);
  std::string other;
  std::thread([&] { other = tr("cancelled"); }).join();
  CHECK(tr("cancelled") == "取り消しました");
  CHECK(other == "cancelled");
}

TEST_CASE("language names") {
  CHECK(i18n::parse("ja") == i18n::Lang::Ja);
  CHECK(i18n::parse("ja-JP,en;q=0.8") == i18n::Lang::Ja);
  CHECK(i18n::parse("fr-FR, en-US;q=0.9, ja;q=0.8") == i18n::Lang::En);
  CHECK_FALSE(i18n::parse("fr"));
}

TEST_CASE("scenario errors come in Japanese") {
  i18n::Scope ja(i18n::Lang::Ja);
  try {
    scenario::parse_scenario("target: { type: builtin }\nsteps:\n  - request: { function: nope }\n");
    FAIL("no error");
  } catch (const scenario::ConfigError& e) {
    CHECK(std::string(e.what()) == "3 行目: 知らないファンクション「nope」です");
  }
}

TEST_CASE("WebSocket handshake key (RFC 6455 example)") {
  CHECK(http::websocket_accept("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
  CHECK(http::base64("") == "");
  CHECK(http::base64("f") == "Zg==");
  CHECK(http::base64("fo") == "Zm8=");
  CHECK(http::base64("foo") == "Zm9v");
}
