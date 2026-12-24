// Helpers for the tests. Include this first: it keeps `assert` on.
#pragma once

#undef NDEBUG
#include <cassert>
#include <initializer_list>
#include <string_view>

#include "../src/bytes.hpp"

inline chomu::Bytes text(std::string_view text) { return {text.begin(), text.end()}; }

inline chomu::Bytes join(std::initializer_list<chomu::Bytes> parts) {
  chomu::Bytes out;
  for (const chomu::Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
  return out;
}

/// A copy of bytes [from, to) of its own exact size, so that a sanitizer sees
/// any read past its end.
inline chomu::Bytes slice(const chomu::Bytes& bytes, size_t from, size_t to) {
  chomu::Bytes out(bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.begin() + static_cast<std::ptrdiff_t>(to));
  out.shrink_to_fit();
  return out;
}

inline chomu::Bytes copy(chomu::ByteView view) { return {view.data, view.data + view.size}; }
