//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Debug/B3DTraceWriter.h"

#if B3D_PROFILING_ENABLED
#include "Profiling/B3DProfilerGPU.h"
#include "FileSystem/B3DDataStream.h"
#include "Network/B3DTcpMessageChannel.h"
#include <charconv>

using namespace b3d;

namespace
{
	void AppendString(ProfilerString& outBuffer, StringView value)
	{
		static constexpr char kHex[] = "0123456789abcdef";
		outBuffer += '"';
		for(unsigned char character : value)
		{
			if(character < 32)
			{
				outBuffer += "\\u00";
				outBuffer += kHex[character >> 4];
				outBuffer += kHex[character & 15];
			}
			else
			{
				if(character == '"' || character == '\\')
					outBuffer += '\\';

				outBuffer += (char)character;
			}
		}

		outBuffer += '"';
	}

	void AppendNumber(ProfilerString& outBuffer, const char* field, u64 value)
	{
		outBuffer += field;
		char digits[24];
		const auto result = std::to_chars(digits, digits + sizeof(digits), value);
		outBuffer.append(digits, result.ptr);
	}

	void AppendGpuSamples(ProfilerString& outBuffer, const TArray<GpuProfilerSample>& samples)
	{
		outBuffer += '[';
		bool first = true;
		for(const GpuProfilerSample& sample : samples)
		{
			if(!first)
				outBuffer += ',';

			first = false;
			outBuffer += "{\"name\":";
			AppendString(outBuffer, sample.Name);
			if(sample.BeginNs && sample.EndNs)
			{
				AppendNumber(outBuffer, ",\"beginNs\":", *sample.BeginNs);
				AppendNumber(outBuffer, ",\"endNs\":", *sample.EndNs);
				AppendNumber(outBuffer, ",\"durationNs\":", *sample.EndNs - *sample.BeginNs);
			}
			else
				AppendNumber(outBuffer, ",\"durationNs\":", (u64)(sample.TimeMs * 1000000.0 + 0.5));

			AppendNumber(outBuffer, ",\"beginTicks\":", sample.BeginTicks);
			AppendNumber(outBuffer, ",\"endTicks\":", sample.EndTicks);
			AppendNumber(outBuffer, ",\"draws\":", sample.DrawCallCount);
			AppendNumber(outBuffer, ",\"dispatches\":", sample.ComputeCallCount);
			AppendNumber(outBuffer, ",\"vertices\":", sample.VerticesDrawn);
			AppendNumber(outBuffer, ",\"primitives\":", sample.PrimitivesDrawn);
			AppendNumber(outBuffer, ",\"renderTargetChanges\":", sample.RenderTargetChangesCount);
			AppendNumber(outBuffer, ",\"presents\":", sample.PresentCount);
			AppendNumber(outBuffer, ",\"clears\":", sample.ClearCount);
			AppendNumber(outBuffer, ",\"pipelineChanges\":", sample.PipelineStateChangeCount);
			AppendNumber(outBuffer, ",\"parameterBinds\":", sample.GpuParameterBindCount);
			AppendNumber(outBuffer, ",\"vertexBufferBinds\":", sample.VertexBufferBindCount);
			AppendNumber(outBuffer, ",\"indexBufferBinds\":", sample.IndexBufferBindCount);
			AppendNumber(outBuffer, ",\"writes\":", sample.ResourceWriteCount);
			AppendNumber(outBuffer, ",\"reads\":", sample.ResourceReadCount);
			AppendNumber(outBuffer, ",\"created\":", sample.ObjectsCreatedCount);
			AppendNumber(outBuffer, ",\"destroyed\":", sample.ObjectsDestroyedCount);
			outBuffer += ",\"children\":";
			AppendGpuSamples(outBuffer, sample.ChildSamples);
			outBuffer += '}';
		}

		outBuffer += ']';
	}
}

TraceWriter::TraceWriter(TShared<DataStream> stream, u16 port, String host)
	: mStream(std::move(stream)), mPort(port), mHost(std::move(host))
{ }

TraceWriter::~TraceWriter() = default;

void TraceWriter::Consume(TArrayView<const TraceEvent> events)
{
	if(mPort && !mChannel)
	{
		mChannel = B3DMakeUnique<TcpMessageChannel>();
		if(!mChannel->Connect(mHost, mPort))
			B3D_LOG(Warning, LogTrace, "Cannot connect to the trace receiver on {0}:{1}.", mHost, mPort);
	}

	if(events.IsEmpty() || (!mStream && (!mChannel || !mChannel->IsConnected())))
		return;

	mBuffer.clear();
	for(const TraceEvent& event : events)
	{
		AppendNumber(mBuffer, "{\"version\":1,\"timestampNs\":", event.Timestamp);
		AppendNumber(mBuffer, ",\"thread\":", event.ThreadId);
		AppendNumber(mBuffer, ",\"frame\":", event.Frame);
		if(const auto* sample = std::get_if<CpuTraceSample>(&event.Data))
		{
			mBuffer += ",\"type\":\"cpu\",\"name\":";
			AppendString(mBuffer, sample->Name);
			AppendNumber(mBuffer, ",\"depth\":", sample->Depth);
			AppendNumber(mBuffer, ",\"durationNs\":", sample->Duration);
			AppendNumber(mBuffer, ",\"allocations\":", sample->Allocations);
			AppendNumber(mBuffer, ",\"frees\":", sample->Frees);
			AppendNumber(mBuffer, ",\"counterTicks\":", sample->CounterTicks);
		}
		else if(const auto* gpu = std::get_if<GpuTraceSample>(&event.Data))
		{
			mBuffer += ",\"type\":\"gpu\",\"name\":";
			AppendString(mBuffer, gpu->Name);
			mBuffer += ",\"samples\":";
			AppendGpuSamples(mBuffer, gpu->Results->Samples);
		}
		else if(const auto* memory = std::get_if<MemoryTraceSample>(&event.Data))
		{
			mBuffer += ",\"type\":\"memory\"";
			AppendNumber(mBuffer, ",\"allocatorBytes\":", memory->AllocatorBytes);
			if(memory->ResidentBytes)
				AppendNumber(mBuffer, ",\"residentBytes\":", *memory->ResidentBytes);
			if(memory->GpuMemoryBytes)
				AppendNumber(mBuffer, ",\"gpuMemoryBytes\":", *memory->GpuMemoryBytes);
		}
		else if(const auto* entry = std::get_if<LogEntry>(&event.Data))
		{
			mBuffer += ",\"type\":\"log\",\"category\":";
			AppendString(mBuffer, entry->CategoryName);
			AppendNumber(mBuffer, ",\"verbosity\":", (u64)entry->Verbosity);
			AppendNumber(mBuffer, ",\"unixSeconds\":", entry->LocalTime);
			mBuffer += ",\"message\":";
			AppendString(mBuffer, entry->Message);
		}

		mBuffer += "}\n";
	}

	if(mStream && (mStream->Write(mBuffer.data(), mBuffer.size()) != mBuffer.size() || !mStream->Flush()))
	{
		mStream = nullptr;
		B3D_LOG(Error, LogTrace, "Trace file write failed. File capture stopped.");
	}

	if(mChannel && mChannel->IsConnected())
	{
		if(!mChannel->Send(mBuffer))
			B3D_LOG(Warning, LogTrace, "Trace receiver disconnected or stalled. Network capture stopped.");

		String line;
		for(u32 index = 0; index < 16 && mChannel->Receive(line); index++)
		{
			if(line == "ping")
				mChannel->Send("{\"version\":1,\"type\":\"pong\"}\n");
		}
	}
}
#endif // B3D_PROFILING_ENABLED
