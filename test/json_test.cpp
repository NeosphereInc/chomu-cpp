#include "test.hpp"

#include <string>

#include "../src/json.hpp"

using namespace chomu;

namespace {

/// Reads a copy of its own exact size, so that a sanitizer sees any read past
/// its end.
std::optional<Json> read(std::string_view json) {
  Bytes exact = slice(text(json), 0, json.size());
  return read_json({reinterpret_cast<const char*>(exact.data()), exact.size()});
}

std::optional<Bytes> base64(std::string_view encoded) {
  Bytes exact = slice(text(encoded), 0, encoded.size());
  return decode_base64({reinterpret_cast<const char*>(exact.data()), exact.size()});
}

std::optional<Bytes> hex(std::string_view encoded) {
  Bytes exact = slice(text(encoded), 0, encoded.size());
  return decode_hex({reinterpret_cast<const char*>(exact.data()), exact.size()});
}

void an_answer_reads_as_its_parts() {
  std::optional<Json> answer = read(R"( {"rooms":[{"id":"room-a","name":null,"players":1,"max_players":4}],
                                         "cursor":"a\"b", "more":false, "ok":true, "n":-12.5e1} )");
  assert(answer && answer->kind == Json::Kind::Object && answer->members.size() == 5);
  const Json& room = answer->find("rooms")->items.at(0);
  assert(*room.find_string("id") == "room-a" && room.find("name")->kind == Json::Kind::Null && !room.find_string("name"));
  assert(room.find("players")->number == 1 && room.find("max_players")->number == 4);
  assert(*answer->find_string("cursor") == "a\"b" && !answer->find("more")->boolean && answer->find("ok")->boolean);
  assert(answer->find("n")->number == -125 && !answer->find("absent") && !room.find("id")->find("x"));
  assert(read("0")->number == 0 && read("1e2")->number == 100 && read("[]")->items.empty() && read("{}"));
  assert(read("4294967295")->number == 4294967295.0 && read("0.5")->number == 0.5 && read("2E+1")->number == 20);
}

void escapes_become_utf8() {
  assert(read(R"("\"\\\/\b\f\n\r\t")")->string == "\"\\/\b\f\n\r\t");
  assert(read(R"("\u0041\u00e9\u20AC")")->string == "A\xC3\xA9\xE2\x82\xAC");
  assert(read(R"("\ud83d\ude00")")->string == "\xF0\x9F\x98\x80");
  assert(read(R"("\u0000")")->string == std::string(1, '\0'));
  // Half a pair, in either order, is no character.
  for (const char* bad : {R"("\ud83d")", R"("\ude00")", R"("\ud83d\u0041")", R"("\ud83dx")", R"("\ud83d\ud83d")"}) {
    assert(!read(bad));
  }
}

void bad_input_is_refused() {
  for (const char* bad : {"", " ", "nul", "nulll", "tru", "True", "01", "-", "1.", ".5", "1e", "+1", "0x1", "[1,]",
                          "[,1]", "[1 2]", "{\"a\"}", "{\"a\":}", "{a:1}", "{\"a\":1,}", "{,}", "\"a", "\"\\x\"",
                          "\"\\u12\"", "\"\\u12G4\"", "\"a\nb\"", "\"a\tb\"", "1 2", "[1]]", "{}{}", "'a'", "]"}) {
    assert(!read(bad));
  }
  for (int byte = 0; byte < 256; byte++) {
    char one = static_cast<char>(byte);
    assert(read({&one, 1}).has_value() == (byte >= '0' && byte <= '9'));
  }
}

void a_cut_answer_is_refused_at_every_byte() {
  const std::string whole = R"({"a":[1,-2.5e3,{"b":"x\u00e9\ud83d\ude00\n"}],"c":null,"d":true,"e":false,"f":""})";
  assert(read(whole));
  for (size_t size = 0; size < whole.size(); size++) assert(!read(whole.substr(0, size)));
}

void nesting_has_a_limit() {
  auto nested = [](size_t depth, const char* open, const char* close) {
    std::string json;
    for (size_t i = 0; i < depth; i++) json += open;
    json += "1";
    for (size_t i = 0; i < depth; i++) json += close;
    return json;
  };
  assert(read(nested(16, "[", "]")) && !read(nested(17, "[", "]")));
  assert(read(nested(16, "{\"a\":", "}")) && !read(nested(17, "{\"a\":", "}")));
  assert(!read(nested(1000000, "[", "]")) && !read(std::string(1000000, '[')) && !read(std::string(1000000, '{')));
}

void a_written_string_reads_back() {
  assert(json_string("pk_demo") == "\"pk_demo\"" && json_string("") == "\"\"");
  assert(json_string("a\"b\\c\n\x01") == R"("a\"b\\c\u000a\u0001")");
  std::string every;
  for (int byte = 0; byte < 128; byte++) every += static_cast<char>(byte);
  every += "\xC3\xA9\xF0\x9F\x98\x80";
  assert(read(json_string(every))->string == every);
}

void base64_and_hex_give_bytes() {
  assert(base64("")->empty() && *base64("AQID") == (Bytes{1, 2, 3}));
  assert(*base64("AQI=") == (Bytes{1, 2}) && *base64("AQ==") == (Bytes{1}));
  assert(*base64("+/+/") == (Bytes{0xfb, 0xff, 0xbf}) && *base64("AAAA/w==") == (Bytes{0, 0, 0, 0xff}));
  for (const char* bad : {"A", "AQ", "AQI", "AQ=I", "A===", "====", "=QID", "AQ==AQID", "AQI=AQID", "AQ-_", "AQI ",
                          "AQID\n"}) {
    assert(!base64(bad));
  }
  assert(hex("")->empty() && *hex("00ff7Fa0") == (Bytes{0, 0xff, 0x7f, 0xa0}));
  for (const char* bad : {"0", "0g", "g0", " 0", "0x00", "000"}) assert(!hex(bad));
}

}  // namespace

int main() {
  an_answer_reads_as_its_parts();
  escapes_become_utf8();
  bad_input_is_refused();
  a_cut_answer_is_refused_at_every_byte();
  nesting_has_a_limit();
  a_written_string_reads_back();
  base64_and_hex_give_bytes();
}
