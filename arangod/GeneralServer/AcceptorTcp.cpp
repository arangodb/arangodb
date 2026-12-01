////////////////////////////////////////////////////////////////////////////////
/// DISCLAIMER
///
/// Copyright 2014-2024 ArangoDB GmbH, Cologne, Germany
/// Copyright 2004-2014 triAGENS GmbH, Cologne, Germany
///
/// Licensed under the Business Source License 1.1 (the "License");
/// you may not use this file except in compliance with the License.
/// You may obtain a copy of the License at
///
///     https://github.com/arangodb/arangodb/blob/devel/LICENSE
///
/// Unless required by applicable law or agreed to in writing, software
/// distributed under the License is distributed on an "AS IS" BASIS,
/// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
/// See the License for the specific language governing permissions and
/// limitations under the License.
///
/// Copyright holder is ArangoDB GmbH, Cologne, Germany
///
////////////////////////////////////////////////////////////////////////////////

#include "AcceptorTcp.h"

#include "Basics/Exceptions.h"
#include "Endpoint/ConnectionInfo.h"
#include "Endpoint/EndpointIp.h"
#include "GeneralServer/GeneralServer.h"
#include "GeneralServer/H2CommTask.h"
#include "GeneralServer/HttpCommTask.h"
#include "Logger/LogContext.h"
#include "Logger/LogMacros.h"
#include "Logger/LogSecurity.h"
#include "Logger/Logger.h"
#include "Logger/LoggerStream.h"

#include <absl/strings/str_cat.h>

using namespace arangodb;
using namespace arangodb::rest;

namespace {
std::string clientOf(asio_ns::ip::tcp::endpoint const& peer) {
  return absl::StrCat(peer.address().to_string(), ":", peer.port());
}

void logConnectionAccepted(Endpoint const& endpoint,
                           asio_ns::ip::tcp::endpoint const& peer) {
  LOG_SECURITY("853aa", DEBUG, arangodb::Logger::COMMUNICATION,
               LogSecurity::SessionManagement)
      << "connection from " << clientOf(peer) << " to endpoint '"
      << endpoint.specification() << "' accepted";
}
}  // namespace

namespace arangodb {
namespace rest {

template<SocketType T>
void AcceptorTcp<T>::open() {
  asio_ns::ip::tcp::resolver resolver(_ctx.io_context);

  std::string hostname = _endpoint->host();
  int portNumber = _endpoint->port();

  asio_ns::ip::tcp::endpoint asioEndpoint;
  asio_ns::error_code ec;
  auto address = asio_ns::ip::make_address(hostname, ec);
  if (!ec) {
    asioEndpoint = asio_ns::ip::tcp::endpoint(address, portNumber);
  } else {  // we need to resolve the string containing the ip
    asio_ns::ip::tcp protocol{asio_ns::ip::tcp::v4()};
    if (_endpoint->domain() == AF_INET6) {
      protocol = asio_ns::ip::tcp::v6();
    } else if (_endpoint->domain() != AF_INET) {
      THROW_ARANGO_EXCEPTION(TRI_ERROR_IP_ADDRESS_INVALID);
    }
    auto const results =
        resolver.resolve(protocol, hostname, std::to_string(portNumber), ec);
    if (ec) {
      LOG_TOPIC("383bc", ERR, Logger::COMMUNICATION)
          << "unable to to resolve endpoint ' " << _endpoint->specification()
          << "': " << ec.message();
      throw std::runtime_error(ec.message());
    }
    if (results.empty()) {
      LOG_TOPIC("05077", ERR, Logger::COMMUNICATION)
          << "unable to to resolve endpoint: endpoint is default constructed";
    } else {
      asioEndpoint = results.begin()->endpoint();
    }
  }
  _acceptor.open(asioEndpoint.protocol());

  _acceptor.set_option(asio_ns::ip::tcp::acceptor::reuse_address(
      ((EndpointIp*)_endpoint)->reuseAddress()));

  _acceptor.bind(asioEndpoint, ec);
  if (ec) {
    LOG_TOPIC("874fa", ERR, Logger::COMMUNICATION)
        << "unable to bind to endpoint '" << _endpoint->specification()
        << "': " << ec.message();
    throw std::runtime_error(ec.message());
  }

  TRI_ASSERT(_endpoint->listenBacklog() > 8);
  _acceptor.listen(_endpoint->listenBacklog(), ec);
  if (ec) {
    LOG_TOPIC("c487e", ERR, Logger::COMMUNICATION)
        << "unable to listen to endpoint '" << _endpoint->specification()
        << ": " << ec.message();
    throw std::runtime_error(ec.message());
  }
  _open = true;

  LOG_TOPIC("853a9", DEBUG, arangodb::Logger::COMMUNICATION)
      << "successfully opened acceptor TCP";

  asyncAccept();
}

template<SocketType T>
void AcceptorTcp<T>::close() {
  if (_open) {
    _open = false;  // make sure the _open flag is `false` before we
                    // cancel/close the acceptor, since otherwise the
                    // handleError method will restart async_accept.
    _ctx.io_context.wrap([this]() { _acceptor.close(); });
  }
}

template<SocketType T>
void AcceptorTcp<T>::cancel() {
  _ctx.io_context.wrap([this]() { _acceptor.cancel(); });
}

template<>
void AcceptorTcp<SocketType::Tcp>::asyncAccept() {
  TRI_ASSERT(_endpoint->encryption() == Endpoint::EncryptionType::NONE);

  auto asioSocket =
      std::make_shared<AsioSocket<SocketType::Tcp>>(_server.selectIoContext());
  auto& socket = asioSocket->socket;
  auto& peer = asioSocket->peer;
  auto handler = [self_ptr = weak_from_this(),
                  asioSocket](asio_ns::error_code const& ec) mutable {
    if (auto self = self_ptr.lock(); self != nullptr) {
      if (ec) {
        self->handleError(ec);
        return;
      }

      // set the endpoint
      ConnectionInfo info;
      info.endpoint = self->_endpoint->specification();
      info.endpointType = self->_endpoint->domainType();
      info.encryptionType = self->_endpoint->encryption();
      info.serverAddress = self->_endpoint->host();
      info.serverPort = self->_endpoint->port();

      info.clientAddress = asioSocket->peer.address().to_string();
      info.clientPort = asioSocket->peer.port();

      logConnectionAccepted(*self->_endpoint, asioSocket->peer);

      auto commTask = std::make_shared<HttpCommTask<SocketType::Tcp>>(
          self->_server, std::move(info), std::move(asioSocket));
      self->_server.registerTask(std::move(commTask));
      self->asyncAccept();
    }
  };

  // cppcheck-suppress accessMoved
  _acceptor.async_accept(socket, peer, withLogContext(std::move(handler)));
}

template<>
void AcceptorTcp<SocketType::Tcp>::performHandshake(
    std::shared_ptr<AsioSocket<SocketType::Tcp>> proto) {
  TRI_ASSERT(false);  // MSVC requires the implementation to exist
}

namespace {
bool tls_h2_negotiated(SSL* ssl) {
  const unsigned char* next_proto = nullptr;
  unsigned int next_proto_len = 0;

  SSL_get0_alpn_selected(ssl, &next_proto, &next_proto_len);

  // allowed value is "h2"
  // http://www.iana.org/assignments/tls-extensiontype-values/tls-extensiontype-values.xhtml
  if (next_proto != nullptr && next_proto_len == 2 &&
      memcmp(next_proto, "h2", 2) == 0) {
    return true;
  }
  return false;
}
}  // namespace

template<>
void AcceptorTcp<SocketType::Ssl>::performHandshake(
    std::shared_ptr<AsioSocket<SocketType::Ssl>> proto) {
  // io_context is single-threaded, no sync needed
  proto->timer.expires_after(std::chrono::seconds(60));
  proto->timer.async_wait(
      [weak_ptr = std::weak_ptr<AsioSocket<SocketType::Ssl>>(proto)](
          asio_ns::error_code const& ec) {
        if (ec) {  // canceled
          return;
        }
        if (auto ptr = weak_ptr.lock(); ptr != nullptr) {
          ptr->shutdown([](asio_ns::error_code const&) {});  // ignore error
        }
      });

  auto cb = [self_ptr = weak_from_this(),
             proto](asio_ns::error_code const& ec) mutable {
    proto->timer.cancel();
    if (auto self = self_ptr.lock(); self != nullptr) {
      if (ec) {
        LOG_SECURITY("4c6b4", DEBUG, arangodb::Logger::COMMUNICATION,
                     LogSecurity::SessionManagement)
            << "connection from " << clientOf(proto->peer) << " to endpoint '"
            << self->_endpoint->specification()
            << "' terminated abnormally because of TLS handshake error: '"
            << ec.message() << "'";
        proto.reset();  // ungraceful shutdown
        return;
      }

      // set the endpoint
      ConnectionInfo info;
      info.endpoint = self->_endpoint->specification();
      info.endpointType = self->_endpoint->domainType();
      info.encryptionType = self->_endpoint->encryption();
      info.serverAddress = self->_endpoint->host();
      info.serverPort = self->_endpoint->port();

      info.clientAddress = proto->peer.address().to_string();
      info.clientPort = proto->peer.port();

      std::shared_ptr<CommTask> task;
      if (tls_h2_negotiated(proto->socket.native_handle())) {
        task = std::make_shared<H2CommTask<SocketType::Ssl>>(
            self->_server, std::move(info), std::move(proto));
      } else {
        task = std::make_shared<HttpCommTask<SocketType::Ssl>>(
            self->_server, std::move(info), std::move(proto));
      }

      self->_server.registerTask(std::move(task));
    }
  };
  proto->handshake(withLogContext(std::move(cb)));
}

template<>
void AcceptorTcp<SocketType::Ssl>::asyncAccept() {
  TRI_ASSERT(_endpoint->encryption() == Endpoint::EncryptionType::SSL);

  // select the io context for this socket
  auto& ctx = _server.selectIoContext();

  auto asioSocket =
      std::make_shared<AsioSocket<SocketType::Ssl>>(ctx, _server.sslContexts());
  auto& socket = asioSocket->socket.lowest_layer();
  auto& peer = asioSocket->peer;
  auto handler = [self_ptr = weak_from_this(),
                  asioSocket](asio_ns::error_code const& ec) mutable {
    if (auto self = self_ptr.lock(); self != nullptr) {
      if (ec) {
        self->handleError(ec);
        return;
      }

      logConnectionAccepted(*self->_endpoint, asioSocket->peer);
      self->performHandshake(std::move(asioSocket));
      self->asyncAccept();
    }
  };

  // cppcheck-suppress accessMoved
  _acceptor.async_accept(socket, peer, withLogContext(std::move(handler)));
}
}  // namespace rest
}  // namespace arangodb

template class arangodb::rest::AcceptorTcp<SocketType::Tcp>;
template class arangodb::rest::AcceptorTcp<SocketType::Ssl>;
