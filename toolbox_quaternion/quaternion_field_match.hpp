#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Pure helpers that map dropped series names onto the four quaternion components.
/// No framework dependencies.
namespace quaternion_match {

/// Component slots, fixed across the plugin: x = 0, y = 1, z = 2, w = 3.
constexpr size_t kX = 0;
constexpr size_t kY = 1;
constexpr size_t kZ = 2;
constexpr size_t kW = 3;

using Fields = std::array<std::string, 4>;

/// Component order of bare numeric names (`q/0` .. `q/3`): ROS stores x,y,z,w; PX4 and Eigen store w,x,y,z.
enum class IndexOrder { kXyzw, kWxyz };

/// How a drop was matched. kIndex and kPosition depend on IndexOrder, kName does not.
enum class MatchBy { kName, kIndex, kPosition };

struct MatchResult {
  Fields fields;  // entries left empty were not supplied by the drop
  MatchBy by = MatchBy::kName;
  std::string error;  // non-empty when the drop was rejected

  [[nodiscard]] bool ok() const {
    return error.empty();
  }
};

[[nodiscard]] inline std::string_view prefixOf(std::string_view name) {
  const auto slash = name.rfind('/');
  return slash == std::string_view::npos ? std::string_view{} : name.substr(0, slash + 1);
}

[[nodiscard]] inline std::string_view suffixOf(std::string_view name) {
  const auto slash = name.rfind('/');
  return slash == std::string_view::npos ? name : name.substr(slash + 1);
}

/// Component token of a field's last path segment: `q.00` and `q/00` both give `00`.
[[nodiscard]] inline std::string_view componentOf(std::string_view suffix) {
  const auto dot = suffix.rfind('.');
  return dot == std::string_view::npos ? suffix : suffix.substr(dot + 1);
}

[[nodiscard]] inline std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(
      out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

/// `x`, `y`, `z`, `w`, optionally `q`-prefixed, any case.
[[nodiscard]] inline std::optional<size_t> namedSlot(std::string_view suffix) {
  std::string s = lower(componentOf(suffix));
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

/// `0`, `00`, `[1]`, `q2`, `q_3`, `q[0]`, `q.00`: a component index with the decoration stripped.
[[nodiscard]] inline std::optional<size_t> numericIndex(std::string_view suffix) {
  std::string s = lower(componentOf(suffix));
  if (!s.empty() && s[0] == 'q') {
    s.erase(0, 1);
  }
  s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == '_' || c == '[' || c == ']'; }), s.end());
  if (s.empty() || s.size() > 2 ||
      !std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
    return std::nullopt;
  }
  return static_cast<size_t>(std::stoul(s));
}

/// The four components next to a dropped `x/y/z/w` (or `qx/..`) series, in the dropped name's style. The component is
/// the last segment after `/` or `.`.
[[nodiscard]] inline std::optional<Fields> siblingsOf(std::string_view name) {
  const auto cut = name.find_last_of("/.");
  const std::string_view head = cut == std::string_view::npos ? std::string_view{} : name.substr(0, cut + 1);
  const std::string_view token = cut == std::string_view::npos ? name : name.substr(cut + 1);
  if (!namedSlot(token)) {
    return std::nullopt;
  }
  const bool has_q = token.size() == 2;
  const bool upper = std::isupper(static_cast<unsigned char>(token.back())) != 0;
  Fields out;
  constexpr std::array<char, 4> kLetters = {'x', 'y', 'z', 'w'};
  for (size_t i = 0; i < out.size(); ++i) {
    std::string field(head);
    if (has_q) {
      field += token[0];
    }
    const char letter = kLetters[i];
    field += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(letter))) : letter;
    out[i] = std::move(field);
  }
  return out;
}

/// Slot a bare index lands in under `order` (0..3).
[[nodiscard]] inline size_t slotForIndex(size_t index, IndexOrder order) {
  return order == IndexOrder::kXyzw ? index : (index + 3) % 4;
}

/// Matches by x/y/z/w name, or by bare index; nullopt when the names do not give a unique answer.
[[nodiscard]] inline std::optional<MatchResult> matchByComponent(
    const std::vector<std::string>& items, IndexOrder order) {
  std::vector<std::optional<size_t>> named;
  std::vector<std::optional<size_t>> indexed;
  for (const auto& item : items) {
    const std::string_view suffix = suffixOf(item);
    named.push_back(namedSlot(suffix));
    indexed.push_back(numericIndex(suffix));
  }

  const auto has_value = [](const std::optional<size_t>& v) { return v.has_value(); };
  const bool all_named = std::all_of(named.begin(), named.end(), has_value);
  const bool all_indexed = std::all_of(indexed.begin(), indexed.end(), has_value);
  if (!all_named && !all_indexed) {
    return std::nullopt;
  }

  std::vector<size_t> slots;
  if (all_named) {
    for (const auto& n : named) {
      slots.push_back(*n);
    }
  } else {
    // 1..4 is read as 0..3 when there is no 0.
    const bool has_zero = std::any_of(indexed.begin(), indexed.end(), [](const auto& v) { return *v == 0; });
    const bool has_four = std::any_of(indexed.begin(), indexed.end(), [](const auto& v) { return *v == 4; });
    const size_t shift = (!has_zero && has_four) ? 1 : 0;
    for (const auto& idx : indexed) {
      if (*idx < shift || *idx - shift > 3) {
        return std::nullopt;
      }
      slots.push_back(slotForIndex(*idx - shift, order));
    }
  }

  MatchResult result;
  result.by = all_named ? MatchBy::kName : MatchBy::kIndex;
  for (size_t i = 0; i < items.size(); ++i) {
    if (!result.fields[slots[i]].empty()) {
      return std::nullopt;  // two series claim the same component
    }
    result.fields[slots[i]] = items[i];
  }
  return result;
}

/// Maps several dropped series at once. Components named x/y/z/w land by name whatever the drop order; bare indices
/// land by `order`. When the names give no unique answer the series fill the components in drop order, starting from
/// the first component of `order`. Only more than four series are rejected.
[[nodiscard]] inline MatchResult matchDropped(const std::vector<std::string>& items, IndexOrder order) {
  MatchResult result;
  if (items.empty()) {
    result.error = "Nothing was dropped.";
    return result;
  }
  if (items.size() > result.fields.size()) {
    result.error = "A quaternion has 4 components, but " + std::to_string(items.size()) + " series were dropped.";
    return result;
  }

  if (auto by_component = matchByComponent(items, order)) {
    return *by_component;
  }

  result.by = MatchBy::kPosition;
  for (size_t i = 0; i < items.size(); ++i) {
    result.fields[slotForIndex(i, order)] = items[i];
  }
  return result;
}

}  // namespace quaternion_match
