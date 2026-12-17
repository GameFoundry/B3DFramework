//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Profiling/B3DProfilerGPU.h"

#if B3D_PROFILING_ENABLED
#include "B3DApplication.h"
#include "Debug/B3DTrace.h"
#include "Profiling/B3DProfilerCPU.h"
#include "Profiling/B3DRenderStats.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"

using namespace b3d;

GpuCommandBufferProfiler::GpuCommandBufferProfiler(render::GpuCommandBuffer& commandBuffer)
{
	Reset(commandBuffer);
}

GpuCommandBufferProfiler::~GpuCommandBufferProfiler()
{
	if(!mTimestampQueryPools.Empty()) // If it hasn't been cleared yet
		Clear();
}

void GpuCommandBufferProfiler::BeginSample(render::GpuCommandBuffer& commandBuffer, StringView name)
{
	if(!B3D_ENSURE(mCommandBufferId == (u64)&commandBuffer))
		return;
	if(mTimestampQueryPools.Empty())
		return;
	if(mSkippedSampleDepth > 0)
	{
		mSkippedSampleDepth++;
		return;
	}

	const RenderStatsData beginRenderStatistics = RenderStats::Instance().GetData();

	Timestamp beginTimestamp;
	if(!WriteTimestamp(commandBuffer, beginTimestamp))
	{
		mSkippedSampleDepth = 1;
		return;
	}

	auto sample = mSamplePool.Construct<Sample>();
	sample->Name = name;
	sample->BeginRenderStatistics = beginRenderStatistics;
	sample->BeginTimestamp = beginTimestamp;

	if(mActiveSampleChain.Empty())
		mRootSamples.Add(sample);
	else
	{
		Sample* parent = mActiveSampleChain.back();
		parent->Children.Add(sample);
	}

	mActiveSampleChain.Add(sample);
}

void GpuCommandBufferProfiler::EndSample(render::GpuCommandBuffer& commandBuffer)
{
	if(!B3D_ENSURE(mCommandBufferId == (u64)&commandBuffer))
		return;
	if(mTimestampQueryPools.Empty())
		return;
	if(mSkippedSampleDepth > 0)
	{
		mSkippedSampleDepth--;
		return;
	}

	if(!B3D_ENSURE(!mActiveSampleChain.Empty()))
		return;

	Sample* sample = mActiveSampleChain.back();
	sample->EndRenderStatistics = RenderStats::Instance().GetData();

	// Without a query, the sample reports no time
	if(!WriteTimestamp(commandBuffer, sample->EndTimestamp))
		sample->EndTimestamp = sample->BeginTimestamp;

	mActiveSampleChain.Pop();
}

bool GpuCommandBufferProfiler::WriteTimestamp(render::GpuCommandBuffer& commandBuffer, Timestamp& outTimestamp)
{
	// Query pools can only be reset outside of a render pass, so switching early leaves queries for the samples within the next one
	const u32 freeQueryCount = mTimestampQueryPools.Back()->GetPoolSize() - mAllocatedQueryCount;
	if(freeQueryCount < kRenderPassQueryCount && !commandBuffer.IsInRenderPass())
	{
		TShared<render::GpuQueryPool> queryPool = GetGpuProfiler().FindOrCreateQueryPool();

		// Without a new pool, the remaining queries of the current one are still used
		if(queryPool != nullptr)
		{
			commandBuffer.ResetQueries(queryPool);
			mTimestampQueryPools.Add(std::move(queryPool));
			mAllocatedQueryCount = 0;
		}
	}

	const render::GpuQueryId queryId = mTimestampQueryPools.Back()->AllocateQuery();
	if(!queryId.IsValid())
		return false;

	mAllocatedQueryCount++;

	outTimestamp.PoolIndex = (u32)mTimestampQueryPools.Size() - 1;
	outTimestamp.QueryId = queryId;
	commandBuffer.WriteTimestamp(queryId, mTimestampQueryPools.Back());

	return true;
}

void GpuCommandBufferProfiler::CaptureTraceContext(const ProfilerString& name)
{
	if(!GetTrace().IsRecording())
		return;

	mRecordingTime = GetTraceTimestamp();
	mRecordingThread = GetTraceThreadId();
	mRecordingFrame = GetProfilerCPU().GetFrame();
	mScopeName = name;
}

bool GpuCommandBufferProfiler::TryResolve()
{
	for(const TShared<render::GpuQueryPool>& queryPool : mTimestampQueryPools)
	{
		if(!queryPool->TryResolve())
			return false;
	}

	if(mRecordingTime && GetTrace().IsRecording())
	{
		mCalibration = GetGpuProfiler().GetClockCalibration(mQueueType);
		if(mCalibration && mCalibration->ValidBits < 64)
		{
			// A stalled queue may take longer than half a counter period to resolve. Its wrap count is ambiguous.
			const double period = (double)(1ull << mCalibration->ValidBits) * mCalibration->NanosecondsPerTick;
			if((double)(GetTraceTimestamp() - mRecordingTime) >= period * 0.5)
				mCalibration.reset();
		}

		auto results = B3DMakeShared<GpuProfilerResults, ProfilerAllocatorTag>(GetResults());
		GetTrace().Record(TraceEvent(mRecordingTime, mRecordingThread, mRecordingFrame, GpuTraceSample(mScopeName, std::move(results))));
		mRecordingTime = 0;
	}

	return true;
}

void GpuCommandBufferProfiler::Clear()
{
	Function<void(Sample*)> fnFreeSample = [this, &fnFreeSample](Sample* sample)
	{
		for(Sample* child : sample->Children)
			fnFreeSample(child);

		mSamplePool.Destruct(sample);
	};

	for(const auto& sample : mRootSamples)
		fnFreeSample(sample);
	
	mActiveSampleChain.Clear();
	mRootSamples.Clear();
	mSkippedSampleDepth = 0;
	mCommandBufferId = 0;
	mCalibration.reset();
	mRecordingTime = 0;
	mRecordingThread = 0;
	mRecordingFrame = 0;
	mScopeName.clear();

	for(const TShared<render::GpuQueryPool>& queryPool : mTimestampQueryPools)
		GetGpuProfiler().ReleaseQueryPool(queryPool);

	mTimestampQueryPools.Clear();
	mAllocatedQueryCount = 0;
}

void GpuCommandBufferProfiler::Reset(render::GpuCommandBuffer& commandBuffer)
{
	mCommandBufferId = (u64)&commandBuffer;
	mQueueType = commandBuffer.GetQueueType();
	mSkippedSampleDepth = 0;

	TShared<render::GpuQueryPool> queryPool = GetGpuProfiler().FindOrCreateQueryPoolLocked();
	if(queryPool != nullptr)
	{
		commandBuffer.ResetQueries(queryPool);
		mTimestampQueryPools.Add(std::move(queryPool));
	}
}

void GpuCommandBufferProfiler::ConvertToResultSample(const Sample& sample, GpuProfilerSample& reportSample)
{
	const TShared<GpuDevice>& device = GetApplication().GetPrimaryGpuDevice();
	const u64 beginTimestamp = mTimestampQueryPools[sample.BeginTimestamp.PoolIndex]->GetQueryResult(sample.BeginTimestamp.QueryId);
	const u64 endTimestamp = mTimestampQueryPools[sample.EndTimestamp.PoolIndex]->GetQueryResult(sample.EndTimestamp.QueryId);

	reportSample.BeginTicks = beginTimestamp;
	reportSample.EndTicks = endTimestamp;
	if(mCalibration)
	{
		const auto begin = mCalibration->ToCpuTime(beginTimestamp);
		const auto end = mCalibration->ToCpuTime(endTimestamp);
		if(begin && end && *end >= *begin)
		{
			reportSample.BeginNs = begin;
			reportSample.EndNs = end;
		}
	}
	reportSample.Name.assign(sample.Name.data(), sample.Name.size());
	if(reportSample.BeginNs)
		reportSample.TimeMs = (float)((double)(*reportSample.EndNs - *reportSample.BeginNs) / 1000000.0);
	else
		reportSample.TimeMs = endTimestamp >= beginTimestamp ? device->ConvertTimestampToMilliseconds(endTimestamp - beginTimestamp) : 0.0f;
	reportSample.SamplesDrawn = 0;

	const auto fnGetDelta = [&sample](RenderStatistic statistic)
	{
		const u32 statisticIndex = (u32)statistic;
		return (u32)(sample.EndRenderStatistics.Values[statisticIndex] - sample.BeginRenderStatistics.Values[statisticIndex]);
	};

	reportSample.ComputeCallCount = fnGetDelta(RenderStatistic::ComputeCallCount);
	reportSample.DrawCallCount = fnGetDelta(RenderStatistic::DrawCallCount);
	reportSample.RenderTargetChangesCount = fnGetDelta(RenderStatistic::RenderTargetChangeCount);
	reportSample.PresentCount = fnGetDelta(RenderStatistic::PresentCount);
	reportSample.ClearCount = fnGetDelta(RenderStatistic::ClearCount);

	reportSample.VerticesDrawn = fnGetDelta(RenderStatistic::VertexCount);
	reportSample.PrimitivesDrawn = fnGetDelta(RenderStatistic::PrimitiveCount);

	reportSample.PipelineStateChangeCount = fnGetDelta(RenderStatistic::PipelineStateChangeCount);

	reportSample.GpuParameterBindCount = fnGetDelta(RenderStatistic::GpuParameterBindCount);
	reportSample.VertexBufferBindCount = fnGetDelta(RenderStatistic::VertexBufferBindCount);
	reportSample.IndexBufferBindCount = fnGetDelta(RenderStatistic::IndexBufferBindCount);

	reportSample.ResourceWriteCount = fnGetDelta(RenderStatistic::ResourceWriteCount);
	reportSample.ResourceReadCount = fnGetDelta(RenderStatistic::ResourceReadCount);

	reportSample.ObjectsCreatedCount = fnGetDelta(RenderStatistic::ObjectsCreatedCount);
	reportSample.ObjectsDestroyedCount = fnGetDelta(RenderStatistic::ObjectsDestroyedCount);

	reportSample.ChildSamples.Reserve(sample.Children.Size());
	for(auto& entry : sample.Children)
	{
		reportSample.ChildSamples.Add(GpuProfilerSample());
		ConvertToResultSample(*entry, reportSample.ChildSamples.Back());
	}
}

GpuProfilerResults GpuCommandBufferProfiler::GetResults()
{
	GpuProfilerResults output;

	output.Samples.Reserve(mRootSamples.Size());
	for(auto& sample : mRootSamples)
	{
		output.Samples.Add(GpuProfilerSample());
		ConvertToResultSample(*sample, output.Samples.Back());
	}

	return output;
}

GpuProfiler::~GpuProfiler()
{
	Lock lock(mMutex);

	B3D_ASSERT(mFreeTimestampQueryPools.Empty() && "GpuProfiler shutting down but query pools were not released. They must be released on the render thread before shutdown.");
	B3D_ASSERT(mUnresolvedProfilerData.empty() && "GpuProfiler shutting down but unresolved profiler data was not released.");
	B3D_ASSERT(mResolvedProfilerData.empty() && "GpuProfiler shutting down but resolved profiler data was not released.");

	mFreeCommandBufferProfilers.Clear();
}

void GpuProfiler::Clear()
{
	Lock lock(mMutex);

	for(QueueClock& clock : mQueueClocks)
		clock = QueueClock();

	// Clear command buffer profilers first (they will release their query pools)
	for(auto& entry : mUnresolvedProfilerData)
	{
		for(auto& profiler : entry.second.Queued)
			profiler->Clear();
	}
	mUnresolvedProfilerData.clear();

	for(auto& entry : mResolvedProfilerData)
		entry.second.LastResolved->Clear();
	mResolvedProfilerData.clear();

	for(auto& profiler : mDiscardedProfilers)
		profiler->Clear();
	
	mDiscardedProfilers.Clear();

	for(auto& profiler : mFreeCommandBufferProfilers)
		profiler->Clear();

	// Now clear the query pools
	mFreeTimestampQueryPools.Clear();
}

void GpuProfiler::Update()
{
	Lock lock(mMutex); // Note: Potentially expensive mutex as it could be held for long

	for(auto& entry : mUnresolvedProfilerData)
		ResolveQueuedProfilers(entry.first, entry.second);

	RecycleDiscardedProfilers();
}

void GpuProfiler::ResolveQueuedProfilers(const ProfilerString& name, UnresolvedCommandBufferProfilerData& profilerData)
{
	// Note: mMutex must be locked here
	bool previousEntryWasResolved = false;
	for(u32 reverseIndex = 0; reverseIndex < profilerData.Queued.Size();)
	{
		const u32 index = (u32)profilerData.Queued.Size() - 1 - reverseIndex;
		TShared<GpuCommandBufferProfiler>& unresolvedCommandBufferProfiler = profilerData.Queued[index];
		if(previousEntryWasResolved)
		{
			mDiscardedProfilers.Add(unresolvedCommandBufferProfiler);
			profilerData.Queued.Erase(profilerData.Queued.Begin() + index);

			continue;
		}

		if(unresolvedCommandBufferProfiler->TryResolve())
		{
			TShared<GpuCommandBufferProfiler>& latest = mResolvedProfilerData[name].LastResolved;
			if(latest)
			{
				latest->Clear();
				mFreeCommandBufferProfilers.Add(std::move(latest));
			}

			latest = unresolvedCommandBufferProfiler;
			profilerData.Queued.Erase(profilerData.Queued.Begin() + index);

			previousEntryWasResolved = true;
			continue;
		}

		reverseIndex++;
	}
}

void GpuProfiler::RecycleDiscardedProfilers()
{
	// Note: mMutex must be locked here
	for(u32 index = 0; index < (u32)mDiscardedProfilers.Size();)
	{
		const TShared<GpuCommandBufferProfiler>& profiler = mDiscardedProfilers[index];
		if(!profiler->TryResolve())
		{
			index++;
			continue;
		}

		profiler->Clear();
		mFreeCommandBufferProfilers.Add(profiler);
		mDiscardedProfilers.Erase(mDiscardedProfilers.Begin() + index);
	}
}

TShared<GpuCommandBufferProfiler> GpuProfiler::CreateCommandBufferProfiler(render::GpuCommandBuffer& commandBuffer)
{
	Lock lock(mMutex);

	if(!mFreeCommandBufferProfilers.Empty())
	{
		TShared<GpuCommandBufferProfiler> commandBufferProfiler = mFreeCommandBufferProfilers.Back();
		mFreeCommandBufferProfilers.Pop();

		commandBufferProfiler->Reset(commandBuffer);
		return commandBufferProfiler;
	}

	return B3DMakeShared<GpuCommandBufferProfiler>(commandBuffer);
}

void GpuProfiler::ResolveProfileWhenReady(const ProfilerString& name, const TShared<GpuCommandBufferProfiler>& profiler)
{
	Lock lock(mMutex);

	if(profiler->IsEmpty())
	{
		profiler->Clear();
		mFreeCommandBufferProfilers.Add(profiler);

		return;
	}

	profiler->CaptureTraceContext(name);

	UnresolvedCommandBufferProfilerData& profilerData = mUnresolvedProfilerData[name];

	// Without frames passing, such as during start-up or in unit tests, Update() would not free the profilers queued earlier
	ResolveQueuedProfilers(name, profilerData);

	if(profilerData.Queued.Size() == kMaxQueuedEntries)
	{
		mDiscardedProfilers.Add(profilerData.Queued[0]);
		profilerData.Queued.Erase(profilerData.Queued.Begin());
	}

	profilerData.Queued.Add(profiler);
}

TOptional<GpuProfilerResults> GpuProfiler::GetResults(const ProfilerString& name)
{
	Lock lock(mMutex);

	if(auto found = mResolvedProfilerData.find(name); found != mResolvedProfilerData.end())
	{
		ResolvedCommandBufferProfilerData resolvedProfilerData = std::move(found->second);
		TShared<GpuCommandBufferProfiler> profiler = resolvedProfilerData.LastResolved;
		GpuProfilerResults results = resolvedProfilerData.LastResolved->GetResults();

		mResolvedProfilerData.erase(found);

		profiler->Clear();
		mFreeCommandBufferProfilers.Add(std::move(profiler));

		return results;
	}
	
	return std::nullopt;
}

TOptional<GpuClockCalibration> GpuProfiler::GetClockCalibration(GpuQueueType queueType)
{
	QueueClock& clock = mQueueClocks[queueType];
	if(clock.Calibration && clock.Calibration->IsFixed)
		return clock.Calibration;

	const u64 now = GetTraceTimestamp();
	if(now >= clock.NextRefreshNs)
	{
		u64 intervalNs = GpuClockCalibration::kMinRateSampleIntervalNs;
		auto reading = GetApplication().GetPrimaryGpuDevice()->GetClockCalibration(queueType);
		if(reading && clock.Calibration)
		{
			if(reading->CpuTimeNs == clock.Calibration->CpuTimeNs)
				reading = clock.Calibration;
			else if(reading->UpdateRate(*clock.Calibration))
			{
				// Double the interval gradually. Extrapolating the first short measurement over a full second
				// would amplify even a few microseconds of driver timing noise.
				const u64 baselineNs = reading->CpuTimeNs - clock.Calibration->CpuTimeNs;
				intervalNs = std::min(baselineNs * 2, GpuClockCalibration::kMaxRefreshIntervalNs);
			}
		}

		clock.Calibration = reading;
		if(clock.Calibration && clock.Calibration->ValidBits < 64)
		{
			// Leave room for one missed refresh before the half-period limit makes the wrap count ambiguous.
			constexpr double kMaxRefreshFractionOfWrapPeriod = 0.25;
			const double periodNs = (double)(1ull << clock.Calibration->ValidBits) * clock.Calibration->NanosecondsPerTick;
			intervalNs = (u64)std::min((double)intervalNs, periodNs * kMaxRefreshFractionOfWrapPeriod);
		}

		clock.NextRefreshNs = now + intervalNs;
	}

	return clock.Calibration;
}

TShared<render::GpuQueryPool> GpuProfiler::FindOrCreateQueryPool()
{
	Lock lock(mMutex);
	return FindOrCreateQueryPoolLocked();
}

TShared<render::GpuQueryPool> GpuProfiler::FindOrCreateQueryPoolLocked()
{
	// Note: mMutex must be locked here
	const TShared<GpuDevice>& gpuDevice = GetApplication().GetPrimaryGpuDevice();
	if(gpuDevice == nullptr || !gpuDevice->GetCapabilities().HasCapability(RSC_TIMER_QUERIES))
		return nullptr;

	// Profilers can be discarded without frames passing, such as during start-up, which would otherwise not reuse their pools
	if(mFreeTimestampQueryPools.Empty())
		RecycleDiscardedProfilers();

	if(!mFreeTimestampQueryPools.Empty())
	{
		TShared<render::GpuQueryPool> queryPool = mFreeTimestampQueryPools.back();
		mFreeTimestampQueryPools.Pop();

		return queryPool;
	}

	render::GpuQueryPoolCreateInformation createInformation;
	createInformation.Type = render::GpuQueryType::Timestamp;
	createInformation.PoolSize = kQueryPoolSize;

	return gpuDevice->CreateQueryPool(createInformation);
}

void GpuProfiler::ReleaseQueryPool(const TShared<render::GpuQueryPool>& queryPool)
{
	// Note: mMutex must be locked here

	mFreeTimestampQueryPools.Add(queryPool);
}

namespace b3d
{
GpuProfiler& GetGpuProfiler()
{
	return GpuProfiler::Instance();
}
} // namespace b3d
#endif // B3D_PROFILING_ENABLED
