// Stands in for the network in client_test.cpp. It defines `HttpRequest` and
// `Connection` in place of src/http_curl.cpp and src/connection.cpp, so the
// test decides each answer.
#pragma once

#include <algorithm>
#include <deque>
#include <map>
#include <memory>

#include "../src/connection.hpp"

namespace fake {

struct Request {
  std::string url, body;
  std::vector<std::string> headers;
  bool done = false, dropped = false;
  int status = 0;
  std::string answer;

  /// Status 0 is a request that never reached the API.
  void respond(int with_status, std::string with_answer = {}) {
    done = true;
    status = with_status;
    answer = std::move(with_answer);
  }
  bool has(const std::string& header) const {
    return std::find(headers.begin(), headers.end(), header) != headers.end();
  }
};

/// What a room's connection was given, and where the test says it is.
struct Link {
  chomu::Grant grant;
  chomu::State state = chomu::State::Joining;
  chomu::Close code = chomu::Close::Left;
  bool dropped = false;
  /// Events that the room sent, as channel and payload, and messages for it.
  std::vector<std::pair<uint8_t, chomu::Bytes>> sent;
  std::deque<std::pair<uint8_t, chomu::Bytes>> incoming;
  std::pair<uint8_t, chomu::Bytes> read;
};

/// The time that `now` gives, in nanoseconds.
inline uint64_t time = 0;

/// Every request and connection so far, in the order they started.
inline std::vector<std::shared_ptr<Request>> requests;
inline std::vector<std::shared_ptr<Link>> links;
inline std::map<const chomu::Connection*, std::shared_ptr<Link>> link_of;

}  // namespace fake

namespace chomu {

struct HttpRequest::Transfer {
  std::shared_ptr<fake::Request> request = std::make_shared<fake::Request>();
};

HttpRequest::HttpRequest(const std::string& url, const std::vector<std::string>& headers, const std::string& body)
    : transfer_(new Transfer) {
  transfer_->request->url = url;
  transfer_->request->headers = headers;
  transfer_->request->body = body;
  fake::requests.push_back(transfer_->request);
}
HttpRequest::~HttpRequest() { transfer_->request->dropped = true; }
bool HttpRequest::poll() { return transfer_->request->done; }
int HttpRequest::status() const { return transfer_->request->status; }
const std::string& HttpRequest::body() const { return transfer_->request->answer; }
const char* HttpRequest::failure() const { return "no route"; }

Connection::Connection(const Grant& grant) {
  fake::links.push_back(std::make_shared<fake::Link>());
  fake::links.back()->grant = grant;
  fake::link_of[this] = fake::links.back();
}
Connection::~Connection() {
  fake::link_of[this]->dropped = true;
  fake::link_of.erase(this);
}
State Connection::poll() {
  state_ = fake::link_of[this]->state;
  close_code_ = fake::link_of[this]->code;
  return state_;
}
bool Connection::next(Message& message) {
  fake::Link& link = *fake::link_of[this];
  if (link.incoming.empty()) return false;
  link.read = std::move(link.incoming.front());
  link.incoming.pop_front();
  message.channel = link.read.first;
  message.payload = {link.read.second.data(), link.read.second.size()};
  return true;
}
bool Connection::send(uint8_t channel, ByteView payload) {
  if (state_ == State::Joined) fake::link_of[this]->sent.push_back({channel, Bytes(payload.data, payload.data + payload.size)});
  return state_ == State::Joined;
}
bool Connection::next_input(Input&) { return false; }
bool Connection::send_input(uint32_t, ByteView) { return state_ == State::Joined; }
void Connection::close() { state_ = State::Closed; }

// The members of a connection that the fake one never uses.
UdpSocket::~UdpSocket() = default;
Tls::~Tls() = default;
std::string time_zone() { return "Test/Zone"; }
ngtcp2_tstamp now() { return fake::time; }

}  // namespace chomu
