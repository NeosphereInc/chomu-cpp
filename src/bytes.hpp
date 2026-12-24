// Byte buffers that the message and handshake code share.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace chomu {

using Bytes = std::vector<uint8_t>;

/// Bytes that something else owns.
struct ByteView {
  const uint8_t* data = nullptr;
  size_t size = 0;

  ByteView() = default;
  ByteView(const uint8_t* bytes, size_t count) : data(bytes), size(count) {}
  ByteView(const Bytes& bytes) : data(bytes.data()), size(bytes.size()) {}

  /// Moves the first `count` bytes into `front`. With fewer than that, it
  /// returns false and changes nothing. Parsers read only through this.
  bool take(uint64_t count, ByteView& front) {
    if (count > size) return false;
    front = {data, static_cast<size_t>(count)};
    data += front.size;
    size -= front.size;
    return true;
  }
};

/// Bytes that have arrived on a stream and are not read yet.
class ReadBuffer {
 public:
  /// Drops what was read and appends `bytes`. Earlier views become invalid.
  void add(ByteView bytes) {
    bytes_.erase(bytes_.begin(), bytes_.begin() + static_cast<std::ptrdiff_t>(read_));
    read_ = 0;
    bytes_.insert(bytes_.end(), bytes.data, bytes.data + bytes.size);
  }

  ByteView unread() const { return {bytes_.data() + read_, bytes_.size() - read_}; }

  /// Marks everything before `rest`, the end of an `unread` view, as read.
  void keep(ByteView rest) { read_ = bytes_.size() - rest.size; }

 private:
  Bytes bytes_;
  size_t read_ = 0;
};

/// What a parser found in the bytes so far.
enum class Read {
  Done,
  /// The bytes end too early. Add more and try again.
  More,
  /// The bytes break the protocol. Close the connection.
  Bad,
};

}  // namespace chomu
