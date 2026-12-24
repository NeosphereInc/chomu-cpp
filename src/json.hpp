// JSON for the Chomu API: a reader for its answers, a writer for requests,
// and the two ways an answer holds bytes as text.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bytes.hpp"

namespace chomu {

struct Json {
  enum class Kind { Null, Bool, Number, String, Array, Object };

  Kind kind = Kind::Null;
  bool boolean = false;
  double number = 0;
  std::string string;
  std::vector<Json> items;
  /// An object's members, in the order they were written.
  std::vector<std::pair<std::string, Json>> members;

  /// The member with this name, or null if this is no object or has none.
  const Json* find(std::string_view name) const;

  /// The string member with this name, or null.
  const std::string* find_string(std::string_view name) const;
};

/// Reads one JSON value that is all of `text`. Empty if the text is not JSON,
/// or nests arrays and objects more than 16 deep.
std::optional<Json> read_json(std::string_view text);

/// Writes a string in quotes, with its escapes.
std::string json_string(std::string_view text);

/// Reads Base64 with its padding. Empty if the text is anything else.
std::optional<Bytes> decode_base64(std::string_view text);

/// Reads pairs of hex digits. Empty if the text is anything else.
std::optional<Bytes> decode_hex(std::string_view text);

}  // namespace chomu
