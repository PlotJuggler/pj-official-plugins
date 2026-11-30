#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

/// Pure helpers that read quaternion component names.
/// No framework dependencies.
namespace quaternion_match {

/// Component slots, fixed across the plugin: x = 0, y = 1, z = 2, w = 3.
constexpr size_t kX = 0;
constexpr size_t kY = 1;
constexpr size_t kZ = 2;
constexpr size_t kW = 3;

using Fields = std::array<std::string, 4>;

[[nodiscard]] inline std::string_view prefixOf(std::string_view name) {
  const auto slash = name.rfind('/');
  return slash == std::string_view::npos ? std::string_view{} : name.substr(0, slash + 1);
}

[[nodiscard]] inline std::string_view suffixOf(std::string_view name) {
  const auto slash = name.rfind('/');
  return slash == std::string_view::npos ? name : name.substr(slash + 1);
}

[[nodiscard]] inline std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(
      out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

/// `x`, `y`, `z`, `w`, optionally `q`-prefixed, any case.
[[nodiscard]] inline std::optional<size_t> namedSlot(std::string_view suffix) {
  std::string s = lower(suffix);
  if (s.size() == 2 && s[0] == 'q') {
    s.erase(0, 1);
  }
  if (s.size() != 1) {
    return std::nullopt;
  }
  switch (s[0]) {
    case 'x':
      return kX;
    case 'y':
      return kY;
    case 'z':
      return kZ;
    case 'w':
      return kW;
    default:
      return std::nullopt;
  }
}

/// The four components next to a dropped `x/y/z/w` (or `qx/..`) series, in the dropped name's style.
[[nodiscard]] inline std::optional<Fields> siblingsOf(std::string_view name) {
  const std::string_view suffix = suffixOf(name);
  if (!namedSlot(suffix)) {
    return std::nullopt;
  }
  const bool has_q = suffix.size() == 2;
  const bool upper = std::isupper(static_cast<unsigned char>(suffix.back())) != 0;
  Fields out;
  constexpr std::array<char, 4> kLetters = {'x', 'y', 'z', 'w'};
  for (size_t i = 0; i < out.size(); ++i) {
    std::string field(prefixOf(name));
    if (has_q) {
      field += suffix[0];
    }
    const char letter = kLetters[i];
    field += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(letter))) : letter;
    out[i] = std::move(field);
  }
  return out;
}

}  // namespace quaternion_match
