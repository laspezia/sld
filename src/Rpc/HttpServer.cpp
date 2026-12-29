// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "HttpServer.h"
#include <boost/scope_exit.hpp>

#include <HTTP/HttpParser.h>
#include <System/InterruptedException.h>
#include <System/TcpStream.h>
#include <System/IpAddress.h>
#include <System/Timer.h>

using namespace Logging;

namespace {
std::string base64Encode(const std::string& data) {
  static const char* encodingTable = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const size_t resultSize = 4 * ((data.size() + 2) / 3);
  std::string result;
  result.reserve(resultSize);

  for (size_t i = 0; i < data.size(); i += 3) {
    size_t a = static_cast<size_t>(data[i]);
    size_t b = i + 1 < data.size() ? static_cast<size_t>(data[i + 1]) : 0;
    size_t c = i + 2 < data.size() ? static_cast<size_t>(data[i + 2]) : 0;

    result.push_back(encodingTable[a >> 2]);
    result.push_back(encodingTable[((a & 0x3) << 4) | (b >> 4)]);
    if (i + 1 < data.size()) {
      result.push_back(encodingTable[((b & 0xF) << 2) | (c >> 6)]);
      if (i + 2 < data.size()) {
        result.push_back(encodingTable[c & 0x3F]);
      }
    }
  }

  while (result.size() != resultSize) {
    result.push_back('=');
  }

  return result;
}

const size_t MAX_CONNECTIONS = 200;

void fillUnauthorizedResponse(CryptoNote::HttpResponse& response) {
  response.setStatus(CryptoNote::HttpResponse::STATUS_401);
  response.addHeader("WWW-Authenticate", "Basic realm=\"RPC\"");
  response.addHeader("Content-Type", "text/plain");
  response.setBody("Authorization required");
}

}

namespace CryptoNote {

HttpServer::HttpServer(System::Dispatcher& dispatcher, Logging::ILogger& log)
  : m_dispatcher(dispatcher), workingContextGroup(dispatcher), logger(log, "HttpServer") {

}

void HttpServer::start(const std::string& address, uint16_t port, const std::string& user, const std::string& password) {
  const auto ip = System::IpAddress::parse(address);
  if (!ip) {
    throw std::runtime_error("Wrong address for RPC: " + address);
  }
  m_listener = System::TcpListener(m_dispatcher, *ip, port);
  workingContextGroup.spawn(std::bind(&HttpServer::acceptLoop, this));

  if (!user.empty() || !password.empty()) {
    m_credentials = base64Encode(user + ":" + password);
  }
}

void HttpServer::stop() {
  workingContextGroup.interrupt();
  workingContextGroup.wait();
}

void HttpServer::acceptLoop() {
  try {
    System::TcpConnection connection;
    bool accepted = false;

    while (!accepted) {
      try {
        connection = m_listener.accept();
        accepted = true;
      } catch (System::InterruptedException&) {
        throw;
      } catch (std::exception&) {
        System::Timer(m_dispatcher).sleep(std::chrono::milliseconds(200));  // try again, but not in a tight loop
      }
    }

    m_connections.insert(&connection);
    BOOST_SCOPE_EXIT_ALL(this, &connection) { 
      m_connections.erase(&connection); };

    auto addr = connection.getPeerAddressAndPort();

    logger(DEBUGGING) << "Incoming connection from " << System::endpointToString(addr.first, addr.second);

    workingContextGroup.spawn(std::bind(&HttpServer::acceptLoop, this));

    System::TcpStreambuf streambuf(connection);
    std::iostream stream(&streambuf);
    HttpParser parser;

    if (m_connections.size() > MAX_CONNECTIONS) {
      logger(WARNING) << "Too many connections, closing " << System::endpointToString(addr.first, addr.second);
      return;
    }

    for (;;) {
      HttpRequest req;
      HttpResponse resp;
      parser.receiveRequest(stream, req);

      // Any page opened in a browser can send a request to 127.0.0.1. Without this check it could stop the node or make it
      // mine for somebody else.
      const auto origin = req.getHeaders().find("origin");
      const bool isAllowed = origin == req.getHeaders().end() || m_allowedOrigin == "*" || origin->second == m_allowedOrigin;
      if (isAllowed && !m_allowedOrigin.empty()) {
        resp.addHeader("Access-Control-Allow-Origin", m_allowedOrigin);
      }

      if (!isAllowed) {
        logger(WARNING) << "A page of " << origin->second << " is refused, see rpc-allow-origin";
        resp.setStatus(HttpResponse::STATUS_403);
        resp.setBody("This site is not allowed");
      } else if (authenticate(req)) {
        processRequest(req, resp);
      } else {
        logger(WARNING) << "Authorization required " << System::endpointToString(addr.first, addr.second);
        fillUnauthorizedResponse(resp);
      }

      stream << resp;
      stream.flush();

      if (stream.peek() == std::iostream::traits_type::eof()) {
        break;
      }
    }

    logger(DEBUGGING) << "Closing connection from " << System::endpointToString(addr.first, addr.second) << " total=" << m_connections.size();

  } catch (System::InterruptedException&) {
  } catch (std::exception& e) {
    logger(DEBUGGING) << "Connection error: " << e.what();
  }
}

bool HttpServer::authenticate(const HttpRequest& request) const {
  if (!m_credentials.empty()) {
    auto headerIt = request.getHeaders().find("authorization");
    if (headerIt == request.getHeaders().end()) {
      return false;
    }

    if (headerIt->second.substr(0, 6) != "Basic ") {
      return false;
    }

    if (headerIt->second.substr(6) != m_credentials) {
      return false;
    }
  }

  return true;
}

}
