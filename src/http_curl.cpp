// HTTP requests with libcurl, which macOS, iOS, Linux and Android have. On
// Xbox, XCurl has the same interface.
#include <curl/curl.h>

#include "platform.hpp"

namespace chomu {
namespace {

/// The longest answer to keep. The Chomu API's answers are far shorter.
constexpr size_t kMaxAnswer = 1024 * 1024;

/// Runs every request and keeps connections to reuse. It lasts as long as the
/// program, because requests come and go.
CURLM* runner() {
  static CURLM* const shared = (curl_global_init(CURL_GLOBAL_DEFAULT), curl_multi_init());
  return shared;
}

}  // namespace

struct HttpRequest::Transfer {
  CURL* easy = nullptr;
  curl_slist* headers = nullptr;
  bool done = false;
  long status = 0;
  std::string body;
  const char* failure = "";

  void finish(CURLcode result) {
    done = true;
    if (result == CURLE_OK) curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
    if (result != CURLE_OK || status == 0) failure = curl_easy_strerror(result);
  }
};

HttpRequest::HttpRequest(const std::string& url, const std::vector<std::string>& headers, const std::string& body)
    : transfer_(new Transfer) {
  Transfer& transfer = *transfer_;
  transfer.easy = curl_easy_init();
  if (!runner() || !transfer.easy) {
    transfer.finish(CURLE_FAILED_INIT);
    return;
  }
  // curl knows other protocols too, and an older one has no option for this.
  if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) {
    transfer.finish(CURLE_UNSUPPORTED_PROTOCOL);
    return;
  }
  for (const std::string& header : headers) transfer.headers = curl_slist_append(transfer.headers, header.c_str());

  CURL* easy = transfer.easy;
  curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
  curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
  curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, 15000L);
  // Without this, curl's timeouts use signals, which a library must not.
  curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(easy, CURLOPT_HTTPHEADER, transfer.headers);
  curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
  curl_easy_setopt(easy, CURLOPT_COPYPOSTFIELDS, body.c_str());
  curl_easy_setopt(easy, CURLOPT_PRIVATE, &transfer);
  curl_easy_setopt(easy, CURLOPT_WRITEDATA, &transfer);
  curl_write_callback keep = [](char* data, size_t, size_t size, void* self) {
    std::string& answer = static_cast<Transfer*>(self)->body;
    // Taking fewer bytes than came ends the request as failed.
    if (size > kMaxAnswer - answer.size()) return size_t{0};
    answer.append(data, size);
    return size;
  };
  curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, keep);
  if (curl_multi_add_handle(runner(), easy) != CURLM_OK) transfer.finish(CURLE_FAILED_INIT);
}

HttpRequest::~HttpRequest() {
  if (transfer_->easy) {
    curl_multi_remove_handle(runner(), transfer_->easy);
    curl_easy_cleanup(transfer_->easy);
  }
  curl_slist_free_all(transfer_->headers);
}

bool HttpRequest::poll() {
  if (transfer_->done) return true;
  int running = 0;
  curl_multi_perform(runner(), &running);
  // This may be the end of another request, which finds out at its own `poll`.
  int left = 0;
  while (CURLMsg* message = curl_multi_info_read(runner(), &left)) {
    if (message->msg != CURLMSG_DONE) continue;
    Transfer* finished = nullptr;
    curl_easy_getinfo(message->easy_handle, CURLINFO_PRIVATE, &finished);
    finished->finish(message->data.result);
  }
  return transfer_->done;
}

int HttpRequest::status() const { return transfer_->failure[0] ? 0 : static_cast<int>(transfer_->status); }
const std::string& HttpRequest::body() const { return transfer_->body; }
const char* HttpRequest::failure() const { return transfer_->failure; }

}  // namespace chomu
