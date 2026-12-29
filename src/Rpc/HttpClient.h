// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#pragma once

#include <memory>

#include <chrono>

#include <HTTP/HttpRequest.h>
#include <HTTP/HttpResponse.h>
#include <System/TcpConnection.h>
#include <System/TcpStream.h>

#include "Serialization/SerializationTools.h"

namespace CryptoNote {

class ConnectException : public std::runtime_error  {
public:
  ConnectException(const std::string& whatArg);
};

// Reads "[http://][user:password@]host[:port]". The name and the password stay before the host, the port stays as it was if there is none.
bool parseNodeAddress(const std::string& text, std::string& address, uint16_t& port);

class HttpClient {
public:

  // The address may begin with "user:password@"
  HttpClient(System::Dispatcher& dispatcher, const std::string& address, uint16_t port);
  ~HttpClient();
  // Waits for the answer no longer than this
  void setTimeout(std::chrono::milliseconds timeout) { m_timeout = timeout; }
  void request(const HttpRequest& req, HttpResponse& res);
  
  bool isConnected() const;

private:
  void talk(const HttpRequest& req, HttpResponse& res);
  void connect();
  void disconnect();

  std::string m_address;
  std::string m_authorization;
  std::chrono::milliseconds m_timeout = std::chrono::minutes(1);
  const uint16_t m_port;

  bool m_connected = false;
  System::Dispatcher& m_dispatcher;
  System::TcpConnection m_connection;
  std::unique_ptr<System::TcpStreambuf> m_streamBuf;
};

// Throws if it is not 200
void checkStatus(const HttpResponse& response);

template <typename Request, typename Response>
void invokeJsonCommand(HttpClient& client, const std::string& url, const Request& req, Response& res) {
  HttpRequest hreq;
  HttpResponse hres;

  hreq.setUrl(url);
  hreq.setBody(storeToJson(req));
  client.request(hreq, hres);

  checkStatus(hres);

  if (!loadFromJson(res, hres.getBody())) {
    throw std::runtime_error("Failed to parse JSON response");
  }
}

template <typename Request, typename Response>
void invokeBinaryCommand(HttpClient& client, const std::string& url, const Request& req, Response& res) {
  HttpRequest hreq;
  HttpResponse hres;

  hreq.setUrl(url);
  hreq.setBody(storeToBinaryKeyValue(req));
  client.request(hreq, hres);
  checkStatus(hres);

  if (!loadFromBinaryKeyValue(res, hres.getBody())) {
    throw std::runtime_error("Failed to parse binary response");
  }
}

}
