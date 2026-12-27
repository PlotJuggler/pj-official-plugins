#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Pure helpers that map dropped series names onto the four quaternion components.
/// No framework dependencies.
namespace quaternion_match {

/// Component slots, fixed across the plugin: x = 0, y = 1, z = 2, w = 3.
constexpr size_t kX = 0;
constexpr size_t kY = 1;
constexpr size_t kZ = 2;
constexpr size_t kW = 3;
constexpr std::string_view kLetters = "xyzw";

using Fields = std::array<std::string, 4>;

/// Component order of bare numeric names (`q/0` .. `q/3`): ROS stores x,y,z,w; PX4 and Eigen store w,x,y,z.
enum class IndexOrder { kXyzw, kWxyz };

[[nodiscard]] inline std::string_view toString(IndexOrder order) {
  return order == IndexOrder::kWxyz ? "wxyz" : "xyzw";
}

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

/// Where the component is written in a series name. Only the last path segment carries it, except that a trailing
/// `data` or `value` segment (std_msgs wrappers, Transform Editor outputs) is looked through, and so is a unit
/// annotation such as ` []` or ` [rad]` (CSV headers).
struct Component {
  std::optional<size_t> slot;   // x/y/z/w by letter
  std::optional<size_t> index;  // bare numeric index, before any 1-based shift
  size_t letter_pos = 0;        // position of the x/y/z/w letter in the full name, when `slot` is set
  size_t index_pos = 0;         // position and width of the index digits in the full name, when `index` is set
  size_t index_len = 0;
};

[[nodiscard]] inline bool isDigit(char c) {
  return std::isdigit(static_cast<unsigned char>(c)) != 0;
}

[[nodiscard]] inline std::optional<size_t> letterSlot(char c) {
  const auto pos = kLetters.find(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  return pos == std::string_view::npos ? std::nullopt : std::optional<size_t>(pos);
}

[[nodiscard]] inline bool isSeparator(char c) {
  return c == '_' || c == '.' || c == '-' || c == ' ';
}

[[nodiscard]] inline Component componentOf(std::string_view name) {
  Component out;
  size_t end = name.size();
  size_t begin = 0;
  // Pick the last path segment, skipping one trailing `data`/`value` wrapper.
  for (int pass = 0; pass < 2; ++pass) {
    const auto slash = name.rfind('/', end == 0 ? 0 : end - 1);
    begin = (slash == std::string_view::npos || slash >= end) ? 0 : slash + 1;
    std::string seg(name.substr(begin, end - begin));
    std::transform(
        seg.begin(), seg.end(), seg.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (pass == 0 && begin > 0 && (seg == "data" || seg == "value")) {
      end = begin - 1;
      continue;
    }
    break;
  }
  std::string_view seg = name.substr(begin, end - begin);

  // Drop a unit annotation: whitespace, then a bracket that does not hold a number.
  if (const auto open = seg.rfind('[');
      open != std::string_view::npos && open > 0 && seg.back() == ']' && seg[open - 1] == ' ') {
    const auto inner = seg.substr(open + 1, seg.size() - open - 2);
    if (inner.empty() || !std::all_of(inner.begin(), inner.end(), isDigit)) {
      seg = seg.substr(0, open);
      while (!seg.empty() && seg.back() == ' ') {
        seg.remove_suffix(1);
      }
    }
  }
  if (seg.empty()) {
    return out;
  }

  // Letter: `x`, `qx`, or a separator before it (`quat_x`, `orientation.x`, `q_RS_w`).
  if (const auto slot = letterSlot(seg.back())) {
    const size_t n = seg.size();
    const bool q_prefixed = n == 2 && (seg[0] == 'q' || seg[0] == 'Q');
    if (n == 1 || q_prefixed || isSeparator(seg[n - 2])) {
      out.slot = slot;
      out.letter_pos = begin + n - 1;
      return out;
    }
  }

  // Index: `0`, `q0`, `q[0]`, `q.00`, `q_3`, `orientation[2]`. One- or two-digit, and the stem must not itself end in
  // an index (`m[0][1]`, `m_1_2` are matrix cells, not quaternion components).
  std::string_view digits;
  std::string_view stem;
  if (seg.back() == ']') {
    const auto open = seg.rfind('[');
    if (open == std::string_view::npos) {
      return out;
    }
    digits = seg.substr(open + 1, seg.size() - open - 2);
    out.index_pos = begin + open + 1;
    stem = seg.substr(0, open);
  } else {
    size_t i = seg.size();
    while (i > 0 && isDigit(seg[i - 1])) {
      --i;
    }
    digits = seg.substr(i);
    out.index_pos = begin + i;
    stem = seg.substr(0, i);
    if (!stem.empty()) {
      const bool q_only = stem.size() == 1 && (stem[0] == 'q' || stem[0] == 'Q');
      if (!q_only && !isSeparator(stem.back())) {
        return out;
      }
      if (!q_only) {
        stem.remove_suffix(1);
      }
    }
  }
  if (digits.empty() || digits.size() > 2 || !std::all_of(digits.begin(), digits.end(), isDigit)) {
    return out;
  }
  if (!stem.empty() && (isDigit(stem.back()) || stem.back() == ']')) {
    return out;
  }
  out.index = static_cast<size_t>(std::stoul(std::string(digits)));
  out.index_len = digits.size();
  return out;
}

/// The x/y/z/w slot a series name carries, if any.
[[nodiscard]] inline std::optional<size_t> namedSlot(std::string_view name) {
  return componentOf(name).slot;
}

/// The four components next to a dropped x/y/z/w series: the same name with the component letter replaced, keeping
/// its case.
[[nodiscard]] inline std::optional<Fields> siblingsOf(std::string_view name) {
  const Component c = componentOf(name);
  if (!c.slot) {
    return std::nullopt;
  }
  const bool upper = std::isupper(static_cast<unsigned char>(name[c.letter_pos])) != 0;
  Fields out;
  for (size_t i = 0; i < out.size(); ++i) {
    std::string field(name);
    field[c.letter_pos] =
        upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(kLetters[i]))) : kLetters[i];
    out[i] = std::move(field);
  }
  return out;
}

/// The four elements of the array a dropped indexed series belongs to (`q.01` gives `q.00`..`q.03`), keeping the
/// index width. One candidate per base the dropped index fits, 0-based first: `q2` gives `q0..q3` and `q1..q4`, and
/// the caller keeps the one present in the data.
[[nodiscard]] inline std::vector<std::vector<std::string>> indexSiblingsOf(std::string_view name) {
  const Component c = componentOf(name);
  std::vector<std::vector<std::string>> out;
  if (!c.index) {
    return out;
  }
  for (size_t base = 0; base <= 1; ++base) {
    if (*c.index < base || *c.index > base + 3) {
      continue;
    }
    std::vector<std::string> names;
    for (size_t k = base; k < base + 4; ++k) {
      std::string digits = std::to_string(k);
      digits.insert(0, c.index_len > digits.size() ? c.index_len - digits.size() : 0, '0');
      names.push_back(
          std::string(name.substr(0, c.index_pos)) + digits + std::string(name.substr(c.index_pos + c.index_len)));
    }
    out.push_back(std::move(names));
  }
  return out;
}

/// Slot a bare index lands in under `order` (0..3).
[[nodiscard]] inline size_t slotForIndex(size_t index, IndexOrder order) {
  return order == IndexOrder::kXyzw ? index : (index + 3) % 4;
}

/// Natural order: digit runs compare by value, so `q10` follows `q9`.
[[nodiscard]] inline bool naturalLess(std::string_view a, std::string_view b) {
  size_t i = 0;
  size_t j = 0;
  while (i < a.size() && j < b.size()) {
    if (isDigit(a[i]) && isDigit(b[j])) {
      size_t ei = i;
      size_t ej = j;
      while (ei < a.size() && isDigit(a[ei])) {
        ++ei;
      }
      while (ej < b.size() && isDigit(b[ej])) {
        ++ej;
      }
      auto na = a.substr(i, ei - i);
      auto nb = b.substr(j, ej - j);
      while (na.size() > 1 && na[0] == '0') {
        na.remove_prefix(1);
      }
      while (nb.size() > 1 && nb[0] == '0') {
        nb.remove_prefix(1);
      }
      if (na.size() != nb.size()) {
        return na.size() < nb.size();
      }
      if (na != nb) {
        return na < nb;
      }
      i = ei;
      j = ej;
    } else {
      if (a[i] != b[j]) {
        return a[i] < b[j];
      }
      ++i;
      ++j;
    }
  }
  return a.size() - i < b.size() - j;
}

/// Maps several dropped series at once.
/// - All named x/y/z/w: each lands on its letter, whatever the drop order.
/// - All bare indices: they land by `order` (1..4 is read as 0..3 when there is no 0).
/// - Otherwise the series fill the components in natural name order (the host delivers a drop sorted as plain
///   strings), following `order` and starting at `start_slot` (the field dropped on, if any).
/// Rejected: more than four series, and two series whose names claim the same component.
[[nodiscard]] inline MatchResult matchDropped(
    const std::vector<std::string>& items, IndexOrder order, std::optional<size_t> start_slot = std::nullopt) {
  MatchResult result;
  if (items.empty()) {
    result.error = "Nothing was dropped.";
    return result;
  }
  if (items.size() > result.fields.size()) {
    result.error = "A quaternion has 4 components, but " + std::to_string(items.size()) + " series were dropped.";
    return result;
  }

  std::vector<Component> comps;
  for (const auto& item : items) {
    comps.push_back(componentOf(item));
  }
  const bool all_named = std::all_of(comps.begin(), comps.end(), [](const Component& c) { return c.slot.has_value(); });
  const bool all_indexed =
      std::all_of(comps.begin(), comps.end(), [](const Component& c) { return c.index.has_value(); });

  if (all_named || all_indexed) {
    std::vector<size_t> slots;
    if (all_named) {
      for (const auto& c : comps) {
        slots.push_back(*c.slot);
      }
    } else {
      const bool has_zero = std::any_of(comps.begin(), comps.end(), [](const Component& c) { return *c.index == 0; });
      const bool has_four = std::any_of(comps.begin(), comps.end(), [](const Component& c) { return *c.index == 4; });
      const size_t shift = (!has_zero && has_four) ? 1 : 0;
      for (const auto& c : comps) {
        if (*c.index < shift || *c.index - shift > 3) {
          slots.clear();
          break;
        }
        slots.push_back(slotForIndex(*c.index - shift, order));
      }
    }
    if (!slots.empty()) {
      result.by = all_named ? MatchBy::kName : MatchBy::kIndex;
      for (size_t i = 0; i < items.size(); ++i) {
        auto& field = result.fields[slots[i]];
        if (!field.empty()) {
          result.error = "'" + field + "' and '" + items[i] + "' both name component " +
                         static_cast<char>(std::toupper(static_cast<unsigned char>(kLetters[slots[i]]))) + ".";
          return result;
        }
        field = items[i];
      }
      return result;
    }
  }

  result.by = MatchBy::kPosition;
  std::vector<std::string> sorted = items;
  std::sort(sorted.begin(), sorted.end(), naturalLess);
  // Position p of the order's sequence holds slot slotForIndex(p); start at the position of `start_slot`.
  size_t first = 0;
  if (start_slot && sorted.size() < result.fields.size()) {
    while (slotForIndex(first, order) != *start_slot) {
      ++first;
    }
  }
  for (size_t i = 0; i < sorted.size(); ++i) {
    result.fields[slotForIndex((first + i) % 4, order)] = sorted[i];
  }
  return result;
}

/// Output prefix for a set of input series: their longest common path (whole `/` segments) plus `rpy/`.
[[nodiscard]] inline std::string outputPrefixFor(const Fields& fields) {
  std::optional<std::string_view> common;
  for (const auto& f : fields) {
    if (f.empty()) {
      continue;
    }
    const std::string_view parent =
        std::string_view(f).substr(0, f.rfind('/') == std::string::npos ? 0 : f.rfind('/') + 1);
    if (!common) {
      common = parent;
      continue;
    }
    size_t n = 0;
    while (n < common->size() && n < parent.size() && (*common)[n] == parent[n]) {
      ++n;
    }
    const auto slash = common->substr(0, n).rfind('/');
    common = slash == std::string_view::npos ? std::string_view{} : common->substr(0, slash + 1);
  }
  return std::string(common.value_or(std::string_view{})) + "rpy/";
}

}  // namespace quaternion_match
