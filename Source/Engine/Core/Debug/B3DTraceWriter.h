//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Debug/B3DTrace.h"

#if B3D_PROFILING_ENABLED
namespace b3d
{
	class TcpMessageChannel;

	/**
	 * Writes versioned UTF-8 JSON Lines. File and network outputs can be used together. A failed destination is
	 * disabled independently. The file remains owned by the supplied stream and is flushed after each batch.
	 */
	class TraceWriter final : public ITraceConsumer
	{
	public:
		/**
		 * @param stream	Writable stream, or null to disable file output.
		 * @param port		TCP port of a listening receiver, or zero to disable network output.
		 * @param host		Numeric IPv4 address of the receiver. Use a trusted network, as traces are sent in plain text.
		 */
		B3D_EXPORT TraceWriter(TShared<DataStream> stream, u16 port, String host = "127.0.0.1");
		B3D_EXPORT ~TraceWriter() override;

		B3D_EXPORT void Consume(TArrayView<const TraceEvent> events) override;

	private:
		TShared<DataStream> mStream;
		u16 mPort;
		String mHost;
		TUnique<TcpMessageChannel> mChannel;
		ProfilerString mBuffer;
	};
} // namespace b3d
#endif // B3D_PROFILING_ENABLED
