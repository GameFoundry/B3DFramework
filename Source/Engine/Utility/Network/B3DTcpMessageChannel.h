//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"

namespace b3d
{
	/**
	 * Duplex TCP connection to an IPv4 listener. Messages are newline terminated. Use on a single I/O thread.
	 * A timeout or protocol error closes the connection so a partial message cannot corrupt subsequent messages.
	 */
	class TcpMessageChannel
	{
	public:
		TcpMessageChannel() = default;
		B3D_EXPORT ~TcpMessageChannel();
		TcpMessageChannel(const TcpMessageChannel&) = delete;
		TcpMessageChannel& operator=(const TcpMessageChannel&) = delete;

		/** Opens a connection to a listener at numeric IPv4 address @p host. Returns false if unavailable or unsupported. */
		B3D_EXPORT bool Connect(const String& host, u16 port);

		/** Closes the connection and discards any incomplete input. */
		B3D_EXPORT void Disconnect();

		/** Sends one or more complete lines within a bounded time. Returns false on disconnection. */
		B3D_EXPORT bool Send(StringView lines);

		/** Returns the next complete line without its terminator, or false if none is available. Input lines are limited to 4096 bytes. */
		B3D_EXPORT bool Receive(String& outLine);

		/** Returns false after a failed transfer or a closed connection. */
		bool IsConnected() const { return mSocket != -1; }

	private:
		/** Returns bytes transferred, zero if pending, or a negative value on failure. */
		i32 Write(const char* data, i32 count);
		i32 Read(char* outData, i32 count);
		bool WaitForWrite(i32 milliseconds) const;

#if B3D_PLATFORM_PS5
		i32 mPoll = -1;
#endif
		intptr_t mSocket = -1;
		String mInput;
	};
} // namespace b3d
