// The Chomu API as one player: the player token and the requests made with
// it. `Client` and `Room` in client.hpp use this. A game does not.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "json.hpp"
#include "platform.hpp"

namespace chomu {

/// How a request to the Chomu API ended.
struct Answer {
  /// The HTTP status, or 0 if no answer arrived.
  int status = 0;
  /// What a successful request answered. Null for status 204, which has no body.
  Json body;
  /// Both are empty after a successful request. `failure` is for a log.
  /// `message` is a sentence that a game can show to its player.
  std::string failure, message;
  /// The room has ended, so the API has no ticket for it.
  bool room_unavailable = false;
};

/// One game's player. The first request gets a new player token, unless the
/// game saved one.
class Api {
 public:
  Api(std::string url, std::string project_key, std::string player_token);

  /// Empty until the first request has an answer.
  const std::string& player_token() const { return token_; }

 private:
  friend class Call;

  /// Asks for a new player token if there is none, and none is on its way.
  void want_token();
  /// Asks for a new player token in place of one that the API refused, unless
  /// another call already has.
  void replace_token(const std::string& refused);
  void poll();

  std::string url_, project_key_, token_;
  std::unique_ptr<HttpRequest> new_player_;
  /// How many token requests have failed, and how the last one did. Every call
  /// that waited for it ends with this answer.
  size_t refusals_ = 0;
  Answer refusal_;
};

/// One request as the player. It waits for the player token first. If the API
/// refuses the token, such as one that expired, it tries once more with a new
/// player token.
class Call {
 public:
  /// `path` is "ticket" or "rooms", and `body` is JSON.
  Call(std::shared_ptr<Api> api, std::string path, std::string body, std::vector<std::string> headers = {});

  /// Sends and receives what is due, without waiting. True once `answer` is
  /// there.
  bool poll();
  const Answer& answer() const { return answer_; }

 private:
  bool send();

  std::shared_ptr<Api> api_;
  std::string path_, body_;
  std::vector<std::string> headers_;
  /// Absent while the call waits for the player token.
  std::unique_ptr<HttpRequest> request_;
  /// The token that `request_` carries.
  std::string token_;
  bool replaced_token_ = false;
  /// `Api::refusals_` when the wait for the token began.
  size_t refusals_ = 0;
  bool done_ = false;
  Answer answer_;
};

}  // namespace chomu
