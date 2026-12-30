// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "RpcServerConfig.h"
#include "Common/CommandLine.h"
#include "CryptoNoteConfig.h"

namespace CryptoNote {

  namespace {

    const std::string DEFAULT_RPC_IP = "127.0.0.1";
    const uint16_t DEFAULT_RPC_PORT = RPC_DEFAULT_PORT;

    const command_line::arg_descriptor<std::string> arg_rpc_bind_ip = { "rpc-bind-ip", "Address to serve wallets and other programs at", DEFAULT_RPC_IP };
    const command_line::arg_descriptor<uint16_t> arg_rpc_bind_port = { "rpc-bind-port", "Port for wallets and other programs", DEFAULT_RPC_PORT };
    const command_line::arg_descriptor<bool> arg_public_node {"public", "Prevent insecure commands at public nodes", false};
    const command_line::arg_descriptor<std::string> arg_rpc_user = { "rpc-user", "Name to ask from those who use RPC", "" };
    const command_line::arg_descriptor<std::string> arg_rpc_password = { "rpc-password", "Password to ask from those who use RPC. A wallet sends it: --daemon-address name:password@host:port", "" };
    const command_line::arg_descriptor<std::string> arg_rpc_allow_origin = { "rpc-allow-origin", "Site whose pages may use RPC from a browser, * for any. Any for a public node, none otherwise", "" };
  }


  RpcServerConfig::RpcServerConfig() : bindIp(DEFAULT_RPC_IP), bindPort(DEFAULT_RPC_PORT) {
  }

  std::string RpcServerConfig::getBindAddress() const {
    return bindIp + ":" + std::to_string(bindPort);
  }
  
void RpcServerConfig::initOptions(Common::ProgramOptions::options_description& desc) {
	command_line::add_arg(desc, arg_rpc_bind_ip);
	command_line::add_arg(desc, arg_rpc_bind_port);
//$$$$
	command_line::add_arg(desc, arg_public_node);
	command_line::add_arg(desc, arg_rpc_user);
	command_line::add_arg(desc, arg_rpc_password);
	command_line::add_arg(desc, arg_rpc_allow_origin);
//$$$$	
}
//$$$$
void RpcServerConfig::init(const Common::ProgramOptions::variables_map& vm)  {
	bindIp = command_line::get_arg(vm, arg_rpc_bind_ip);
	bindPort = command_line::get_arg(vm, arg_rpc_bind_port);
	is_public_node = command_line::get_arg(vm, arg_public_node);
	user = command_line::get_arg(vm, arg_rpc_user);
	password = command_line::get_arg(vm, arg_rpc_password);
	allowedOrigin = command_line::get_arg(vm, arg_rpc_allow_origin);
	if (allowedOrigin.empty() && is_public_node) {
		allowedOrigin = "*";
	}
}
//$$$$
}
