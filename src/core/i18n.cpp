#include "i18n.hpp"

#include <atomic>
#include <cctype>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#endif

namespace sekimori::i18n {

namespace {
std::atomic<Lang> g_default{Lang::En};
thread_local std::optional<Lang> t_lang;
}  // namespace

Lang current() { return t_lang ? *t_lang : g_default.load(); }
void set_default(Lang lang) { g_default = lang; }
Lang default_lang() { return g_default.load(); }
const char* code(Lang lang) { return lang == Lang::Ja ? "ja" : "en"; }

std::optional<Lang> parse(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ' ' || text[i] == ',')) ++i;
    std::size_t start = i;
    while (i < text.size() && text[i] != ',') ++i;
    std::string_view item = text.substr(start, i - start);
    auto semi = item.find(';');
    if (semi != std::string_view::npos) item = item.substr(0, semi);
    std::string lower;
    for (char c : item) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    if (lower.rfind("ja", 0) == 0) return Lang::Ja;
    if (lower.rfind("en", 0) == 0) return Lang::En;
  }
  return std::nullopt;
}

Lang from_environment() {
  if (const char* env = std::getenv("SEKIMORI_LANG")) {
    if (auto l = parse(env)) return *l;
  }
#ifdef _WIN32
  if (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE) return Lang::Ja;
#else
  for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
    if (const char* env = std::getenv(name); env && *env) {
      return std::string_view(env).rfind("ja", 0) == 0 ? Lang::Ja : Lang::En;
    }
  }
#endif
  return Lang::En;
}

Scope::Scope(Lang lang) : previous_(t_lang) { t_lang = lang; }
Scope::~Scope() { t_lang = previous_; }

std::string format(std::string_view en, const std::vector<std::string>& args) {
  std::string_view tmpl = en;
  if (current() == Lang::Ja) {
    if (const char* ja = japanese(en)) tmpl = ja;
  }
  std::string out;
  out.reserve(tmpl.size() + 16);
  for (std::size_t i = 0; i < tmpl.size(); ++i) {
    if (tmpl[i] == '{' && i + 2 < tmpl.size() + 1) {
      std::size_t close = tmpl.find('}', i);
      if (close != std::string_view::npos && close > i + 1) {
        bool digits = true;
        std::size_t n = 0;
        for (std::size_t k = i + 1; k < close; ++k) {
          if (!std::isdigit(static_cast<unsigned char>(tmpl[k]))) {
            digits = false;
            break;
          }
          n = n * 10 + static_cast<std::size_t>(tmpl[k] - '0');
        }
        if (digits) {
          if (n < args.size()) out += args[n];
          i = close;
          continue;
        }
      }
    }
    out.push_back(tmpl[i]);
  }
  return out;
}

}  // namespace sekimori::i18n
