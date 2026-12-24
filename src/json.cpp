#include "json.hpp"

#include <cmath>
#include <cstdint>

namespace chomu {
namespace {

constexpr int kMaxDepth = 16;

/// 0 to 15, or -1 if the character is no hex digit.
int hex_value(char digit) {
  if (digit >= '0' && digit <= '9') return digit - '0';
  if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
  if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
  return -1;
}

/// Reads from the front of `rest`. Each `read_` returns false on bad JSON.
struct Reader {
  std::string_view rest;

  bool take(char wanted) {
    if (rest.empty() || rest.front() != wanted) return false;
    rest.remove_prefix(1);
    return true;
  }

  bool take(std::string_view wanted) {
    if (rest.substr(0, wanted.size()) != wanted) return false;
    rest.remove_prefix(wanted.size());
    return true;
  }

  void skip_space() {
    size_t at = rest.find_first_not_of(" \t\n\r");
    rest.remove_prefix(at == rest.npos ? rest.size() : at);
  }

  /// One or more digits. `value` may round, and counts how many it read.
  bool read_digits(double& value, int& count) {
    size_t before = rest.size();
    for (; !rest.empty() && rest.front() >= '0' && rest.front() <= '9'; rest.remove_prefix(1)) {
      value = value * 10 + (rest.front() - '0');
    }
    count = static_cast<int>(before - rest.size());
    return count > 0;
  }

  bool read_number(double& number) {
    bool negative = take('-');
    double value = 0, exponent = 0;
    int digits = 0, decimals = 0;
    bool leading_zero = !rest.empty() && rest.front() == '0';
    if (!read_digits(value, digits) || (leading_zero && digits > 1)) return false;
    if (take('.') && !read_digits(value, decimals)) return false;
    if (take('e') || take('E')) {
      bool down = take('-');
      if (!down) take('+');
      if (!read_digits(exponent, digits)) return false;
      if (down) exponent = -exponent;
    }
    number = value * std::pow(10.0, exponent - decimals);
    if (negative) number = -number;
    return true;
  }

  /// The four hex digits after "\u".
  bool read_unit(uint32_t& unit) {
    if (rest.size() < 4) return false;
    unit = 0;
    for (char digit : rest.substr(0, 4)) {
      int value = hex_value(digit);
      if (value < 0) return false;
      unit = unit * 16 + static_cast<uint32_t>(value);
    }
    rest.remove_prefix(4);
    return true;
  }

  /// A "\u" escape, as UTF-8. Characters past U+FFFF come as a pair of them.
  bool read_escaped_character(std::string& out) {
    uint32_t code = 0, low = 0;
    if (!read_unit(code)) return false;
    if (code >= 0xD800 && code < 0xDC00) {
      if (!take("\\u") || !read_unit(low) || low < 0xDC00 || low > 0xDFFF) return false;
      code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
    } else if (code >= 0xDC00 && code <= 0xDFFF) {
      return false;
    }
    if (code < 0x80) {
      out += static_cast<char>(code);
    } else if (code < 0x800) {
      out += static_cast<char>(0xC0 | (code >> 6));
    } else if (code < 0x10000) {
      out += static_cast<char>(0xE0 | (code >> 12));
    } else {
      out += static_cast<char>(0xF0 | (code >> 18));
      out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
    }
    if (code >= 0x800) out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
    if (code >= 0x80) out += static_cast<char>(0x80 | (code & 0x3F));
    return true;
  }

  bool read_string(std::string& out) {
    if (!take('"')) return false;
    for (;;) {
      if (rest.empty() || static_cast<unsigned char>(rest.front()) < 0x20) return false;
      char next = rest.front();
      rest.remove_prefix(1);
      if (next == '"') return true;
      if (next != '\\') {
        out += next;
        continue;
      }
      if (rest.empty()) return false;
      char escape = rest.front();
      rest.remove_prefix(1);
      constexpr std::string_view names = "\"\\/bfnrt", values = "\"\\/\b\f\n\r\t";
      if (size_t at = names.find(escape); at != names.npos) {
        out += values[at];
      } else if (escape != 'u' || !read_escaped_character(out)) {
        return false;
      }
    }
  }

  /// The items of an array or the members of an object, after its bracket.
  bool read_list(Json& list, char end, int depth) {
    skip_space();
    if (take(end)) return true;
    do {
      skip_space();
      Json* item = nullptr;
      if (list.kind == Json::Kind::Object) {
        std::string name;
        if (!read_string(name)) return false;
        skip_space();
        if (!take(':')) return false;
        item = &list.members.emplace_back(std::move(name), Json()).second;
      } else {
        item = &list.items.emplace_back();
      }
      if (!read_value(*item, depth)) return false;
      skip_space();
    } while (take(','));
    return take(end);
  }

  bool read_value(Json& value, int depth) {
    skip_space();
    if (rest.empty()) return false;
    switch (rest.front()) {
      case 'n':
        return take("null");
      case 't':
      case 'f':
        value.kind = Json::Kind::Bool;
        value.boolean = rest.front() == 't';
        return take(value.boolean ? "true" : "false");
      case '"':
        value.kind = Json::Kind::String;
        return read_string(value.string);
      case '[':
      case '{':
        if (depth == kMaxDepth) return false;
        value.kind = rest.front() == '[' ? Json::Kind::Array : Json::Kind::Object;
        rest.remove_prefix(1);
        return read_list(value, value.kind == Json::Kind::Array ? ']' : '}', depth + 1);
      default:
        value.kind = Json::Kind::Number;
        return read_number(value.number);
    }
  }
};

}  // namespace

const Json* Json::find(std::string_view name) const {
  for (const auto& member : members) {
    if (member.first == name) return &member.second;
  }
  return nullptr;
}

const std::string* Json::find_string(std::string_view name) const {
  const Json* member = find(name);
  return member && member->kind == Kind::String ? &member->string : nullptr;
}

std::optional<Json> read_json(std::string_view text) {
  Reader reader{text};
  std::optional<Json> value(std::in_place);
  if (!reader.read_value(*value, 0)) return std::nullopt;
  reader.skip_space();
  if (!reader.rest.empty()) return std::nullopt;
  return value;
}

std::string json_string(std::string_view text) {
  constexpr std::string_view hex = "0123456789abcdef";
  std::string out = "\"";
  for (char next : text) {
    unsigned char byte = static_cast<unsigned char>(next);
    if (next == '"' || next == '\\') {
      out += '\\';
      out += next;
    } else if (byte < 0x20) {
      out += "\\u00";
      out += hex[byte >> 4];
      out += hex[byte & 15];
    } else {
      out += next;
    }
  }
  return out + '"';
}

std::optional<Bytes> decode_base64(std::string_view text) {
  constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (text.size() % 4 != 0) return std::nullopt;
  Bytes out;
  for (size_t at = 0; at < text.size(); at += 4) {
    // Only the last group may end in one or two "=".
    size_t padding = at + 4 < text.size() ? 0 : (text[at + 3] == '=') + (text[at + 2] == '=' && text[at + 3] == '=');
    uint32_t group = 0;
    for (size_t i = 0; i < 4; i++) {
      size_t value = i < 4 - padding ? alphabet.find(text[at + i]) : 0;
      if (value == alphabet.npos) return std::nullopt;
      group = group << 6 | static_cast<uint32_t>(value);
    }
    for (size_t i = 0; i < 3 - padding; i++) out.push_back(static_cast<uint8_t>(group >> (16 - 8 * i)));
  }
  return out;
}

std::optional<Bytes> decode_hex(std::string_view text) {
  if (text.size() % 2 != 0) return std::nullopt;
  Bytes out;
  for (size_t at = 0; at < text.size(); at += 2) {
    int high = hex_value(text[at]), low = hex_value(text[at + 1]);
    if (high < 0 || low < 0) return std::nullopt;
    out.push_back(static_cast<uint8_t>(high << 4 | low));
  }
  return out;
}

}  // namespace chomu
