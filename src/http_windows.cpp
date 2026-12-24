// HTTP requests with WinHTTP, which is part of Windows.
#ifdef _WIN32
// This comes first, because it includes Windows in the way ngtcp2 needs it.
#include "platform.hpp"

#include <winhttp.h>

#include <atomic>
#include <cstdio>

namespace chomu {
namespace {

/// The longest answer to keep. The Chomu API's answers are far shorter.
constexpr size_t kMaxAnswer = 1024 * 1024;
constexpr ngtcp2_tstamp kTimeout = 15 * NGTCP2_SECONDS;

/// What a request and the threads of WinHTTP share. The threads write it until
/// `done` is set. Only then does the request read it.
struct Answer {
  /// The request's body, which WinHTTP reads while it sends.
  std::string sent;
  char chunk[16 * 1024];
  DWORD status = 0;
  std::string body;
  char failure[80] = "";
  std::atomic<bool> done{false};

  /// `code` is the error's number in WinHTTP, or 0 if it has none.
  void fail(const char* what, DWORD code) {
    if (code != 0) {
      std::snprintf(failure, sizeof(failure), "%s (WinHTTP error %lu)", what, code);
    } else {
      std::snprintf(failure, sizeof(failure), "%s", what);
    }
    done = true;
  }
};

/// WinHTTP calls this on its own threads, for one request at a time. The
/// context is the request's hold on its answer, until its handle closes.
void CALLBACK on_status(HINTERNET request, DWORD_PTR context, DWORD status, LPVOID information, DWORD size) {
  auto* held = reinterpret_cast<std::shared_ptr<Answer>*>(context);
  if (!held) return;
  Answer& answer = **held;
  BOOL going = TRUE;
  switch (status) {
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
      delete held;
      return;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
      answer.fail("the request failed", static_cast<WINHTTP_ASYNC_RESULT*>(information)->dwError);
      return;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
      going = WinHttpReceiveResponse(request, nullptr);
      break;
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: {
      DWORD length = sizeof(answer.status);
      going = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                  WINHTTP_HEADER_NAME_BY_INDEX, &answer.status, &length, WINHTTP_NO_HEADER_INDEX) &&
              WinHttpQueryDataAvailable(request, nullptr);
      break;
    }
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE: {
      DWORD waiting = *static_cast<DWORD*>(information);
      if (waiting == 0) {
        answer.done = true;
        return;
      }
      DWORD room = sizeof(answer.chunk);
      going = WinHttpReadData(request, answer.chunk, waiting < room ? waiting : room, nullptr);
      break;
    }
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
      if (size > kMaxAnswer - answer.body.size()) {
        answer.fail("the answer is too long", 0);
        return;
      }
      answer.body.append(answer.chunk, size);
      going = WinHttpQueryDataAvailable(request, nullptr);
      break;
  }
  if (!going) answer.fail("the request failed", GetLastError());
}

/// Runs every request and keeps connections to reuse. It lasts as long as the
/// program, because requests come and go.
HINTERNET session() {
  static const HINTERNET shared = [] {
    HINTERNET made = WinHttpOpen(nullptr, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    DWORD events = WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES;
    if (made && WinHttpSetStatusCallback(made, on_status, events, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
      WinHttpCloseHandle(made);
      made = nullptr;
    }
    // A thread of WinHTTP can still call `on_status` after the last request is
    // dropped. So this code stays loaded, also when it is in a library that
    // the program unloads.
    static const char here = 0;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       reinterpret_cast<LPCWSTR>(&here), &self);
    return made;
  }();
  return shared;
}

/// UTF-8 to the UTF-16 that Windows takes.
std::wstring widen(const std::string& text) {
  std::wstring wide(text.size(), L'\0');
  int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                                 static_cast<int>(wide.size()));
  wide.resize(static_cast<size_t>(size > 0 ? size : 0));
  return wide;
}

}  // namespace

struct HttpRequest::Transfer {
  std::shared_ptr<Answer> answer = std::make_shared<Answer>();
  HINTERNET connection = nullptr, request = nullptr;
  ngtcp2_tstamp deadline = now() + kTimeout;
  /// The request gave up waiting. Then it never reads the answer.
  bool late = false;
  const std::string no_body;

  ~Transfer() { drop(); }

  /// Closing the handles also stops what WinHTTP is doing for them.
  void drop() {
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    request = connection = nullptr;
  }

  bool start(const std::string& url, const std::vector<std::string>& headers) {
    std::wstring address = widen(url), lines;
    for (const std::string& header : headers) lines += widen(header) + L"\r\n";
    // WinHTTP takes only http and https addresses apart.
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!session() || !WinHttpCrackUrl(address.c_str(), 0, 0, &parts)) return false;
    if (!parts.lpszHostName || !parts.lpszUrlPath) return false;
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength + parts.dwExtraInfoLength);
    if (path.empty()) path = L"/";
    connection = WinHttpConnect(session(), host.c_str(), parts.nPort, 0);
    if (!connection) return false;
    request = WinHttpOpenRequest(connection, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!request) return false;
    auto* held = new std::shared_ptr<Answer>(answer);
    if (!WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &held, sizeof(held))) {
      delete held;
      return false;
    }
    // WinHTTP checks the server's certificate unless told otherwise.
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD size = static_cast<DWORD>(answer->sent.size());
    return WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off)) &&
           (lines.empty() ||
            WinHttpAddRequestHeaders(request, lines.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD)) &&
           WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, answer->sent.data(), size, size, 0);
  }

  /// The answer, once it is whole and the request still wants it.
  const Answer* finished() const { return !late && answer->done ? answer.get() : nullptr; }
};

HttpRequest::HttpRequest(const std::string& url, const std::vector<std::string>& headers, const std::string& body)
    : transfer_(new Transfer) {
  transfer_->answer->sent = body;
  // An error of an earlier call must not be named as the reason.
  SetLastError(0);
  // Until the request is sent, no thread of WinHTTP writes the answer.
  if (!transfer_->start(url, headers)) transfer_->answer->fail("the request could not start", GetLastError());
}

HttpRequest::~HttpRequest() = default;

bool HttpRequest::poll() {
  Transfer& transfer = *transfer_;
  if (!transfer.late && !transfer.answer->done && now() > transfer.deadline) {
    transfer.late = true;
    transfer.drop();
  }
  return transfer.late || transfer.answer->done;
}

int HttpRequest::status() const {
  const Answer* answer = transfer_->finished();
  return answer && !answer->failure[0] ? static_cast<int>(answer->status) : 0;
}

const std::string& HttpRequest::body() const {
  const Answer* answer = transfer_->finished();
  return answer ? answer->body : transfer_->no_body;
}

const char* HttpRequest::failure() const {
  if (transfer_->late) return "no answer within 15 seconds";
  const Answer* answer = transfer_->finished();
  return answer ? answer->failure : "";
}

}  // namespace chomu
#endif
