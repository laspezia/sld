// The door of the node for wallets and miners: the address of a node, the password, requests from foreign pages.
#include "check.h"
#include "check_log.h"

#include <chrono>
#include <string>
#include <utility>

#include "Common/StringTools.h"
#include "HTTP/HttpRequest.h"
#include "HTTP/HttpResponse.h"
#include "Rpc/HttpClient.h"
#include "Rpc/HttpServer.h"
#include "System/Dispatcher.h"
#include "System/IpAddress.h"
#include "System/TcpListener.h"

using namespace CryptoNote;

namespace {

constexpr uint16_t PORT = 45733;

class Echo : public HttpServer {
public:
  using HttpServer::HttpServer;

private:
  void processRequest(const HttpRequest& request, HttpResponse& response) override {
    response.setBody(request.getUrl() + " " + request.getBody());
  }
};

HttpResponse ask(System::Dispatcher& dispatcher, const std::string& address, const std::string& origin = std::string()) {
  HttpRequest request;
  request.setUrl("/echo");
  request.setBody("text");
  if (!origin.empty()) {
    request.addHeader("Origin", origin);
  }
  HttpResponse response;
  HttpClient(dispatcher, address, PORT).request(request, response);
  return response;
}

}  // namespace

TEST("the address of a node is understood in every form") {
  struct Case {
    const char* text;
    const char* host;
    uint16_t port;
  };
  for (const Case& c : {Case{"node.example:5", "node.example", 5}, Case{"http://node.example:5/", "node.example", 5}, Case{"localhost", "localhost", 7},
                        Case{"me:my:pass@word@10.0.0.1:5", "me:my:pass@word@10.0.0.1", 5}, Case{"http://me:pw@[2001:db8::1]:5", "me:pw@2001:db8::1", 5},
                        Case{"me:pw@node.example", "me:pw@node.example", 7}}) {
    std::string host;
    uint16_t port = 7;
    CHECK(parseNodeAddress(c.text, host, port));
    CHECK(host == c.host && port == c.port);
  }
  for (const char* text : {"", "http://", "node:", "node:0", "node:70000", "node:5x", "me:pw@", "2001:db8::1", "node/path"}) {
    std::string host;
    uint16_t port = 7;
    CHECK(!parseNodeAddress(text, host, port));
  }
}

TEST("base64 there and back") {
  for (const auto& [text, code] : {std::pair<std::string, std::string>{"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foob", "Zm9vYg=="},
                                   {"\xFF\xFE\x80", "//6A"}}) {
    CHECK(Common::base64Encode(text) == code);
    CHECK(Common::base64Decode(code) == text);
  }
}

TEST("two programs do not serve at one port") {
  System::Dispatcher dispatcher;
  Echo first(dispatcher, check::log());
  first.start("127.0.0.1", PORT);
  for (const char* where : {"127.0.0.1", "0.0.0.0"}) {
    std::string said;
    try {
      Echo(dispatcher, check::log()).start(where, PORT);
    } catch (const std::exception& e) {
      said = e.what();
    }
    CHECK(said.find(std::to_string(PORT)) != std::string::npos && said.find("rpc-bind-port") != std::string::npos);
  }
  CHECK(ask(dispatcher, "127.0.0.1").getStatus() == HttpResponse::STATUS_200);
  first.stop();
}

TEST("only those who know the password come in") {
  System::Dispatcher dispatcher;
  Echo server(dispatcher, check::log());
  server.start("127.0.0.1", PORT, "me", "p\xC3\xA4ss:w@rd");
  CHECK(ask(dispatcher, "127.0.0.1").getStatus() == HttpResponse::STATUS_401);
  CHECK(ask(dispatcher, "me:wrong@127.0.0.1").getStatus() == HttpResponse::STATUS_401);
  const HttpResponse answer = ask(dispatcher, "me:p\xC3\xA4ss:w@rd@127.0.0.1");
  CHECK(answer.getStatus() == HttpResponse::STATUS_200 && answer.getBody() == "/echo text");
  server.stop();
}

TEST("a page of a foreign site is refused") {
  System::Dispatcher dispatcher;
  Echo server(dispatcher, check::log());
  server.start("127.0.0.1", PORT);
  CHECK(ask(dispatcher, "127.0.0.1").getStatus() == HttpResponse::STATUS_200);
  CHECK(ask(dispatcher, "127.0.0.1", "http://evil.example").getStatus() != HttpResponse::STATUS_200);
  server.stop();
}

TEST("a node that does not answer is not waited for forever") {
  System::Dispatcher dispatcher;
  System::TcpListener silent(dispatcher, *System::IpAddress::parse("127.0.0.1"), PORT);
  HttpClient client(dispatcher, "127.0.0.1", PORT);
  client.setTimeout(std::chrono::milliseconds(200));
  HttpRequest request;
  request.setUrl("/getinfo");
  HttpResponse response;
  const auto started = std::chrono::steady_clock::now();
  CHECK(check::throws([&] { client.request(request, response); }));
  const auto passed = std::chrono::steady_clock::now() - started;
  CHECK(passed >= std::chrono::milliseconds(150) && passed < std::chrono::seconds(10));
}

int main() { return check::run(); }
