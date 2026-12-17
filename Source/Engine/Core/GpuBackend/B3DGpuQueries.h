//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include <chrono>

namespace b3d
{
#if B3D_PROFILING_ENABLED
	/** A simultaneous reading of a GPU timestamp counter and the CPU trace clock. */
	struct B3D_EXPORT GpuClockCalibration
	{
		/** Take the second reading as soon as the baseline is long enough to limit sampling noise. */
		static constexpr u64 kMinRateSampleIntervalNs = std::chrono::nanoseconds(std::chrono::milliseconds(10)).count();

		/** Limit driver calls to once a second in steady state while tracking changes in the relative clock rate. */
		static constexpr u64 kMaxRefreshIntervalNs = std::chrono::nanoseconds(std::chrono::seconds(1)).count();

		GpuClockCalibration(u64 gpuTicks, u64 cpuTimeNs, double nanosecondsPerTick, u32 validBits = 64)
			: GpuTicks(gpuTicks), CpuTimeNs(cpuTimeNs), NanosecondsPerTick(nanosecondsPerTick), ValidBits(validBits) { }

		/** Maps a query within half a counter period of the reading to the time domain of GetTraceTimestamp(). */
		TOptional<u64> ToCpuTime(u64 ticks) const;

		/** Returns true if the two readings provided a usable rate and replaced the nominal tick period. */
		bool UpdateRate(const GpuClockCalibration& previous);

		u64 GpuTicks;
		u64 CpuTimeNs;
		double NanosecondsPerTick;
		u32 ValidBits;
		bool IsFixed = false; /**< The two clocks have a fixed ratio and the calibration remains valid for the device lifetime. */
	};
#endif

	namespace render
	{
		/** @addtogroup GpuBackend
		 *  @{
		 */

		/** Types of supported GPU queries. */
		enum class GpuQueryType
		{
			Timestamp,
			Occlusion,
			PipelineStatistics,

			/**
			 * Size in bytes of an acceleration structure after compaction. Requires a device that supports acceleration structures. See
			 * GpuCommandBuffer::WriteAccelerationStructureQueries().
			 */
			AccelerationStructureCompactedSize,

			/**
			 * Size in bytes of the serialized data of an acceleration structure, header included. Requires
			 * GpuRayTracingCapabilities::SupportsSerialization. See GpuCommandBuffer::WriteAccelerationStructureQueries().
			 */
			AccelerationStructureSerializedSize
		};

		/** Flags that may be used to control individual queries. */
		enum class GpuQueryFlag
		{
			None,
			PreciseOcclusion		= 1 << 0, /**< If set, occlusion queries will report exact drawn sample count, rather than just a binary value if anything was drawn. */
		};

		using GpuQueryFlags = Flags<GpuQueryFlag>;
		B3D_FLAGS_OPERATORS(GpuQueryFlag)

		/** Types of data that can be captured by the pipeline statistics query. */
		enum class GpuPipelineStatisticsQueryBit
		{
			None									= 0,
			VertexCount								= 1 << 0, /**< Number of vertices processed by input assembly stage. */
			PrimitiveCount							= 1 << 1, /**< Number of primitives processed by input assembly stage. */
			VertexShaderInvocationCount				= 1 << 2, /**< Number of vertex shader invocations. */
			FragmentShaderInvocationCount			= 1 << 3, /**< Number of fragment shader invocations. */
			ComputeShaderInvocationCount			= 1 << 4, /**< Number of compute shader invocations. */
			ClippingInvocationCount					= 1 << 5, /**< Number of primitives that were processed by the clipping stage. */
			ClippingGeneratedPrimitiveCount			= 1 << 6, /**< Number of primitives output by the clipping stage. */
		};

		using GpuPipelineStatisticsQueryBits = Flags<GpuPipelineStatisticsQueryBit>;
		B3D_FLAGS_OPERATORS(GpuPipelineStatisticsQueryBit)

		/** Uniquely identifies a GPU query allocated from a particular pool. */
		struct GpuQueryId
		{
			GpuQueryId() = default;
			GpuQueryId(u32 id)
				: Id(id)
			{ }

			bool IsValid() const { return Id != ~0u; }

			u32 Id = ~0u;
		};

		/** Descriptor structure used for initialization of a GpuQueryPool. */
		struct GpuQueryPoolCreateInformation
		{
			/** Type of queries that the pool will allocate. */
			GpuQueryType Type = GpuQueryType::Timestamp;

			/** Number of queries stored by the pool. This should be the maximum number of queries of this type you plan to allocate. */
			u32 PoolSize = 2048;

			/** Determine which elements of the pipeline statistics query to enable. At least one bit must be set if this is a pipeline statistics query bit. */
			GpuPipelineStatisticsQueryBits PipelineStatisticsQueryBits = GpuPipelineStatisticsQueryBit::None; 
		};

		/** Pool used for allocating GPU queries of a particular type. Note a pool must be reset on a command buffer before first use. */
		class B3D_EXPORT GpuQueryPool
		{
		public:
			GpuQueryPool(const GpuQueryPoolCreateInformation& createInformation);
			virtual ~GpuQueryPool() = default;

			/** Retrieves the type of query managed by the pool. */
			GpuQueryType GetQueryType() const { return mQueryType; }

			/** Returns the maximum number of queries to allocate by this pool. */
			u32 GetPoolSize() const { return mPoolSize; }

			/** Attempts to allocate a new query. Returns an invalid ID if all queries in the pool have been exhausted. */
			virtual GpuQueryId AllocateQuery() = 0;

			/**
			 * Attempts to retrieve the query information from the GPU.
			 *
			 * @param	wait	If true, the caller will block until the information is available on the GPU.
			 * @return			Return true if the query is ready and results can be retrieved, or false if results are not ready yet.
			 */
			virtual bool TryResolve(bool wait = false) = 0;

			/**
			 * Returns the result of the query with the provided index. Caller must ensure that TryEnsure() has been called previously,
			 * and it has returned true.
			 *
			 * @param	queryId			ID of the query to get the result for.
			 * @param	elementIndex	If query has multiple elements, index of the element. Timer and occlusion queries have only one
			 *							element, while pipeline statistic queries have an element for each enabled statistic bit.
			 */
			virtual u64 GetQueryResult(GpuQueryId queryId, u32 elementIndex = 0) = 0;

		protected:
			GpuQueryType mQueryType;
			u32 mPoolSize = 0;
			u32 mElementsPerQuery = 1;
		};
		/** @} */
	} // namespace render
} // namespace b3d
