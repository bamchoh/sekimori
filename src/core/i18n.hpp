#pragma once
// Messages in English or Japanese.
//
// Messages are written in English with {0}, {1}, ... for the parts that change:
//   tr("values [{0}], expected [{1}]", got, want)
// The English text is the key into the Japanese catalog (i18n_ja.cpp). A message
// that is not in the catalog stays English.
//
// The language is per thread when a Scope sets it (the HTTP API does, per request),
// otherwise the process default.
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace sekimori::i18n {

enum class Lang { En, Ja };

Lang current();
void set_default(Lang lang);
Lang default_lang();
const char* code(Lang lang);  // "en", "ja"

// "ja", "ja-JP", "en-US,en;q=0.9", ... (the first language we know wins)
std::optional<Lang> parse(std::string_view text);
// From SEKIMORI_LANG, then the system's language.
Lang from_environment();

class Scope {
 public:
  explicit Scope(Lang lang);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  std::optional<Lang> previous_;
};

// The template in the current language, with {n} replaced by args[n].
std::string format(std::string_view en, const std::vector<std::string>& args);
// The Japanese template for an English one, or nullptr (for tests).
const char* japanese(std::string_view en);

inline std::string arg(const std::string& s) { return s; }
inline std::string arg(std::string_view s) { return std::string(s); }
inline std::string arg(const char* s) { return s; }
template <class T, class = std::enable_if_t<std::is_arithmetic_v<T>>>
std::string arg(T v) {
  if constexpr (std::is_same_v<T, bool>) {
    return v ? "true" : "false";
  } else if constexpr (std::is_floating_point_v<T>) {
    return std::to_string(static_cast<long long>(v));
  } else if constexpr (sizeof(T) == 1) {
    return std::to_string(static_cast<int>(v));
  } else {
    return std::to_string(v);
  }
}

}  // namespace sekimori::i18n

namespace sekimori {

template <class... Args>
std::string tr(std::string_view en, const Args&... args) {
  return i18n::format(en, {i18n::arg(args)...});
}

}  // namespace sekimori
