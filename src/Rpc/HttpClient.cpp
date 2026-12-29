// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "HttpClient.h"

#include <HTTP/HttpParser.h>
#include <System/Context.h>
#include <System/IpAddress.h>
#include <System/Resolver.h>
#include <System/TcpConnector.h>
#include <System/Timer.h>

#include "Common/StringTools.h"

namespace CryptoNote {

bool parseNodeAddress(const std::string& text, std::string& address, uint16_t& port) {
  std::string rest = text.substr(text.starts_with("http://") ? 7 : 0);
  if (!rest.empty() && rest.back() == '/') {
    rest.pop_back();
  }

  const size_t end = rest.rfind('@');
  const std::string user = end == std::string::npos ? std::string() : rest.substr(0, end + 1);
  rest.erase(0, user.size());

  std::string host = rest;
  if (const auto node = System::parseHostAndPort(rest)) {
    host = node->host;
    port = node->port;
  } else if (rest.empty() || rest.find_first_of(":/[]") != std::string::npos) {
    return false;
  }
  address = user + host;
  return true;
}

void checkStatus(const HttpResponse& response) {
  if (response.getStatus() == HttpResponse::STATUS_401) {
    throw std::runtime_error("The node asks for a name and a password: put them before its address, user:password@host:port");
  }
  if (response.getStatus() != HttpResponse::STATUS_200) {
    throw std::runtime_error("HTTP status: " + std::to_string(response.getStatus()));
  }
}

HttpClient::HttpClient(System::Dispatcher& dispatcher, const std::string& address, uint16_t port) :
  m_dispatcher(dispatcher), m_address(address), m_port(port) {
  const size_t end = address.rfind('@');
  if (end != std::string::npos) {
    m_address = address.substr(end + 1);
    m_authorization = "Basic " + Common::base64Encode(address.substr(0, end));
  }
}

HttpClient::~HttpClient() {
  if (m_connected) {
    disconnect();
  }
}

void HttpClient::request(const HttpRequest& req, HttpResponse& res) {
  // A node that has hung, or a connection that has died silently, used to keep the wallet waiting forever
  bool isLate = false;
  System::Context<> exchange(m_dispatcher, [&] { talk(req, res); });
  System::Context<> watchdog(m_dispatcher, [&] {
    System::Timer(m_dispatcher).sleep(m_timeout);
    isLate = true;
    exchange.interrupt();
  });
  try {
    exchange.get();
  } catch (const std::exception&) {
    if (isLate) {
      throw ConnectException("The node " + m_address + " does not answer");
    }
    throw;
  }
}

void HttpClient::talk(const HttpRequest& req, HttpResponse& res) {
  if (!m_connected) {
    connect();
  }

  try {
    std::iostream stream(m_streamBuf.get());
    HttpParser parser;
    if (m_authorization.empty()) {
      stream << req;
    } else {
      HttpRequest signedRequest = req;
      signedRequest.addHeader("Authorization", m_authorization);
      stream << signedRequest;
    }
    stream.flush();
    parser.receiveResponse(stream, res);
  } catch (const std::exception &) {
    disconnect();
    throw;
  }
}

void HttpClient::connect() {
  try {
    const std::vector<System::IpAddress> addresses = System::resolve(m_address);
    for (size_t i = 0;; ++i) {
      try {
        m_connection = System::TcpConnector(m_dispatcher).connect(addresses[i], m_port);
        break;
      } catch (const std::runtime_error&) {
        if (i + 1 == addresses.size()) {
          throw;
        }
      }
    }
    m_streamBuf.reset(new System::TcpStreambuf(m_connection));
    m_connected = true;
  } catch (const std::exception& e) {
    throw ConnectException(e.what());
  }
}

bool HttpClient::isConnected() const {
  return m_connected;
}

void HttpClient::disconnect() {
  m_streamBuf.reset();
  try {
    m_connection.write(nullptr, 0); //Socket shutdown.
  } catch (std::exception&) {
    //Ignoring possible exception.
  }

  try {
    m_connection = System::TcpConnection();
  } catch (std::exception&) {
    //Ignoring possible exception.
  }

  m_connected = false;
}

ConnectException::ConnectException(const std::string& whatArg) : std::runtime_error(whatArg.c_str()) {
}

}
