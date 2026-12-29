// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers

#pragma once

#include <cstdint>
#include <string>

namespace System
{
    class Dispatcher;

    class IpAddress;

    class TcpConnection;

    class TcpListener
    {
      public:
        TcpListener();

        TcpListener(Dispatcher &dispatcher, const IpAddress &address, uint16_t port);

        TcpListener(const TcpListener &) = delete;

        TcpListener(TcpListener &&other);

        ~TcpListener();

        TcpListener &operator=(const TcpListener &) = delete;

        TcpListener &operator=(TcpListener &&other);

        TcpConnection accept();

      private:
        Dispatcher *dispatcher;

        void *context;

        int listener;
    };

} // namespace System
