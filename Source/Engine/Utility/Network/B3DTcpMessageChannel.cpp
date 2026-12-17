//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Network/B3DTcpMessageChannel.h"

#if B3D_PLATFORM_WIN32
#	include <winsock2.h>
#	include <ws2tcpip.h>
#elif B3D_PLATFORM_LINUX || B3D_PLATFORM_ANDROID || B3D_PLATFORM_MACOS || B3D_PLATFORM_IOS
#	include <arpa/inet.h>
#	include <fcntl.h>
#	include <poll.h>
#	include <sys/socket.h>
#	include <unistd.h>
#endif

using namespace b3d;

TcpMessageChannel::~TcpMessageChannel()
{
	Disconnect();
}

#if B3D_PLATFORM_WIN32 || B3D_PLATFORM_LINUX || B3D_PLATFORM_ANDROID || B3D_PLATFORM_MACOS || B3D_PLATFORM_IOS
namespace
{
#if B3D_PLATFORM_WIN32
	using SocketHandle = SOCKET;
	using SocketLength = int;
#else
	using SocketHandle = int;
	using SocketLength = socklen_t;
#endif

	bool IsPending()
	{
#if B3D_PLATFORM_WIN32
		return WSAGetLastError() == WSAEWOULDBLOCK;
#else
		return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR;
#endif
	}

}

bool TcpMessageChannel::WaitForWrite(i32 milliseconds) const
{
	const SocketHandle handle = (SocketHandle)mSocket;
#if B3D_PLATFORM_WIN32
	WSAPOLLFD descriptor;
#else
	pollfd descriptor;
#endif
	descriptor.fd = handle;
	descriptor.events = POLLOUT;
	descriptor.revents = 0;
#if B3D_PLATFORM_WIN32
	return WSAPoll(&descriptor, 1, milliseconds) > 0 && (descriptor.revents & POLLOUT);
#else
	return poll(&descriptor, 1, milliseconds) > 0 && (descriptor.revents & POLLOUT);
#endif
}

bool TcpMessageChannel::Connect(const String& host, u16 port)
{
	Disconnect();
#if B3D_PLATFORM_WIN32
	WSADATA information;
	if(WSAStartup(MAKEWORD(2, 2), &information) != 0)
		return false;
#endif

	const SocketHandle handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	mSocket = (intptr_t)handle;
	if(!IsConnected())
	{
#if B3D_PLATFORM_WIN32
		WSACleanup();
#endif
		return false;
	}

#if B3D_PLATFORM_WIN32
	u_long nonBlocking = 1;
	bool ready = ioctlsocket(handle, FIONBIO, &nonBlocking) == 0;
#else
	bool ready = fcntl(handle, F_SETFL, O_NONBLOCK) == 0;
#	if B3D_PLATFORM_MACOS || B3D_PLATFORM_IOS
	int enabled = 1;
	ready = ready && setsockopt(handle, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) == 0;
#	endif
#endif
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	ready = ready && inet_pton(AF_INET, host.c_str(), &address.sin_addr) == 1;
	address.sin_port = htons(port);
	if(ready && connect(handle, (sockaddr*)&address, sizeof(address)) != 0)
	{
		int error = 0;
		SocketLength length = sizeof(error);
		ready = IsPending() && WaitForWrite(1000) && getsockopt(handle, SOL_SOCKET, SO_ERROR, (char*)&error, &length) == 0 && !error;
	}

	if(!ready)
		Disconnect();

	return ready;
}

void TcpMessageChannel::Disconnect()
{
	if(!IsConnected())
		return;

#if B3D_PLATFORM_WIN32
	closesocket((SocketHandle)mSocket);
	WSACleanup();
#else
	close((SocketHandle)mSocket);
#endif
	mSocket = -1;
	mInput.clear();
}

i32 TcpMessageChannel::Write(const char* data, i32 count)
{
#if B3D_PLATFORM_LINUX || B3D_PLATFORM_ANDROID
	constexpr int kFlags = MSG_NOSIGNAL;
#else
	constexpr int kFlags = 0;
#endif
	const auto sent = send((SocketHandle)mSocket, data, count, kFlags);
	return sent > 0 ? (i32)sent : (sent < 0 && IsPending() ? 0 : -1);
}

i32 TcpMessageChannel::Read(char* outData, i32 count)
{
	const auto received = recv((SocketHandle)mSocket, outData, count, 0);
	return received > 0 ? (i32)received : (received < 0 && IsPending() ? 0 : -1);
}
#endif

bool TcpMessageChannel::Send(StringView lines)
{
	if(!IsConnected() || lines.empty() || lines.back() != '\n')
		return false;

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
	size_t offset = 0;
	while(offset < lines.size())
	{
		const int count = (int)std::min<size_t>(lines.size() - offset, 65536);
		const auto sent = Write(lines.data() + offset, count);
		if(sent > 0)
			offset += sent;
		else
		{
			if(sent == 0 && std::chrono::steady_clock::now() < deadline && WaitForWrite(250))
				continue;

			Disconnect();
			return false;
		}
	}

	return true;
}

bool TcpMessageChannel::Receive(String& outLine)
{
	if(!IsConnected())
		return false;

	constexpr size_t kMaximumLength = 4096;
	for(;;)
	{
		const size_t end = mInput.find('\n');
		if(end != String::npos && end <= kMaximumLength)
		{
			outLine.assign(mInput.data(), end);
			mInput.erase(0, end + 1);
			return true;
		}

		if(mInput.size() > kMaximumLength)
		{
			Disconnect();
			return false;
		}

		char buffer[1024];
		const auto received = Read(buffer, sizeof(buffer));
		if(received <= 0)
		{
			if(received < 0)
				Disconnect();

			return false;
		}

		mInput.append(buffer, (size_t)received);
	}
}
