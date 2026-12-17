#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "i18n.hpp"

int main(int argc, char** argv) {
  // Tests compare English messages unless they set a language themselves.
  sekimori::i18n::set_default(sekimori::i18n::Lang::En);
  doctest::Context context(argc, argv);
  return context.run();
}
