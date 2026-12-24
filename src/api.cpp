#include "api.hpp"

#include <algorithm>
#include <utility>

namespace chomu {
namespace {

constexpr std::string_view kGameUnavailable = "This game is unavailable. Check the game link or try again later.";
constexpr std::string_view kRoomUnavailable = "This room is unavailable. Create or join another room.";
constexpr std::string_view kInvalid = "Invalid response from Chomu.";

/// "A room in this game can have at most 8 players.", with any number.
bool is_room_size(std::string_view detail) {
  constexpr std::string_view start = "A room in this game can have at most ", end = " players.";
  if (detail.size() <= start.size() + end.size() || detail.substr(0, start.size()) != start ||
      detail.substr(detail.size() - end.size()) != end) {
    return false;
  }
  std::string_view number = detail.substr(start.size(), detail.size() - start.size() - end.size());
  return std::all_of(number.begin(), number.end(), [](char digit) { return digit >= '0' && digit <= '9'; });
}

/// True for the sentences the API writes for players. A game may show these.
/// Any other text of a refusal stays out of the SDK's answers.
bool is_public(int status, std::string_view detail) {
  switch (status) {
    case 403:
      return detail == kGameUnavailable;
    case 404:
      return detail == kRoomUnavailable || detail == kGameUnavailable;
    case 422:
      return is_room_size(detail);
    case 429:
      return detail == "Too many new players. Try again later." ||
             detail == "Too many wrong codes. Try again in a minute.";
    case 503:
      return detail == "Unable to connect to this game. Try again later.";
    default:
      return false;
  }
}

/// A token goes into a header line, so it has printable characters only, and
/// not more than a server takes.
bool is_token(const std::string& token) {
  return !token.empty() && token.size() <= 4096 &&
         std::all_of(token.begin(), token.end(), [](char next) { return next > ' ' && next <= '~'; });
}

Answer failed(std::string_view text) {
  Answer answer;
  answer.failure = answer.message = text;
  return answer;
}

Answer read_answer(const HttpRequest& request) {
  Answer answer;
  answer.status = request.status();
  if (answer.status == 0) {
    answer.message = "Could not reach Chomu.";
    answer.failure = std::string("Could not reach Chomu: ") + request.failure();
  } else if (answer.status < 200 || answer.status > 299) {
    answer.failure = answer.message = "Chomu request failed (HTTP " + std::to_string(answer.status) + ").";
    std::optional<Json> body = read_json(request.body());
    const std::string* detail = body ? body->find_string("detail") : nullptr;
    if (detail && is_public(answer.status, *detail)) answer.message = *detail;
    answer.room_unavailable = answer.message == kRoomUnavailable;
  } else if (answer.status != 204) {
    std::optional<Json> body = read_json(request.body());
    if (body) {
      answer.body = std::move(*body);
    } else {
      answer.failure = answer.message = kInvalid;
    }
  }
  return answer;
}

std::unique_ptr<HttpRequest> post(const std::string& url, const std::string& path, const std::string& body,
                                  std::vector<std::string> headers) {
  headers.push_back("content-type: application/json");
  headers.push_back("product: chomu");
  return std::make_unique<HttpRequest>(url + "/chomu/" + path, headers, body);
}

}  // namespace

Api::Api(std::string url, std::string project_key, std::string player_token)
    : url_(std::move(url)), project_key_(std::move(project_key)) {
  if (is_token(player_token)) token_ = std::move(player_token);
}

void Api::want_token() {
  if (!token_.empty() || new_player_) return;
  if (project_key_.empty()) {
    refusal_ = failed("A project key is required.");
    refusals_++;
    return;
  }
  new_player_ = post(url_, "player", "{\"project_key\":" + json_string(project_key_) + "}", {});
}

void Api::replace_token(const std::string& refused) {
  if (token_ == refused) token_.clear();
  want_token();
}

void Api::poll() {
  if (!new_player_ || !new_player_->poll()) return;
  Answer answer = read_answer(*new_player_);
  new_player_.reset();
  const std::string* token = answer.body.find_string("token");
  if (token && is_token(*token)) {
    token_ = *token;
    return;
  }
  refusal_ = answer.failure.empty() ? failed(kInvalid) : std::move(answer);
  refusals_++;
}

Call::Call(std::shared_ptr<Api> api, std::string path, std::string body, std::vector<std::string> headers)
    : api_(std::move(api)), path_(std::move(path)), body_(std::move(body)), headers_(std::move(headers)) {
  refusals_ = api_->refusals_;
  api_->want_token();
  send();
}

/// Sends the request once the player token is here. False while it waits.
bool Call::send() {
  Api& api = *api_;
  api.poll();
  if (api.token_.empty()) {
    if (api.refusals_ == refusals_) return false;
    answer_ = api.refusal_;
    return done_ = true;
  }
  token_ = api.token_;
  std::vector<std::string> headers = headers_;
  headers.push_back("authorization: Bearer " + token_);
  request_ = post(api.url_, path_, body_, std::move(headers));
  return true;
}

bool Call::poll() {
  if (done_) return true;
  if (!request_ && (!send() || done_)) return done_;
  if (!request_->poll()) return false;
  if (request_->status() == 401 && !replaced_token_) {
    replaced_token_ = true;
    request_.reset();
    refusals_ = api_->refusals_;
    api_->replace_token(token_);
    return false;
  }
  answer_ = read_answer(*request_);
  request_.reset();
  return done_ = true;
}

}  // namespace chomu
