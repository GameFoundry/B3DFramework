//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12BarrierUtility.h"

using namespace b3d;
using namespace b3d::render;

namespace
{
	/** Returns synchronization scopes accepted by at least one access bit in @p access. */
	D3D12_BARRIER_SYNC GetAccessCompatibleSyncs(D3D12_BARRIER_ACCESS access)
	{
		if(access == D3D12_BARRIER_ACCESS_COMMON || access == D3D12_BARRIER_ACCESS_NO_ACCESS)
			return (D3D12_BARRIER_SYNC)UINT64_MAX;

		D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_ALL;
		if((access & D3D12_BARRIER_ACCESS_VERTEX_BUFFER) != 0)
			sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_ALL_SHADING;

		// The enhanced barriers spec doesn't list ray tracing for constant buffers, but the debug layer accepts it
		if((access & D3D12_BARRIER_ACCESS_CONSTANT_BUFFER) != 0)
			sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RAYTRACING | D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_ALL_SHADING;

		if((access & D3D12_BARRIER_ACCESS_INDEX_BUFFER) != 0)
			sync |= D3D12_BARRIER_SYNC_INDEX_INPUT | D3D12_BARRIER_SYNC_DRAW;

		if((access & D3D12_BARRIER_ACCESS_RENDER_TARGET) != 0)
			sync |= D3D12_BARRIER_SYNC_RENDER_TARGET | D3D12_BARRIER_SYNC_DRAW;

		// Acceleration structure builds access their scratch memory as unordered access
		if((access & D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) != 0)
			sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RAYTRACING | D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW |
				D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_NON_PIXEL_SHADING;

		if((access & (D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE)) != 0)
			sync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL | D3D12_BARRIER_SYNC_DRAW;

		// Acceleration structure builds read their inputs as shader resources
		if((access & D3D12_BARRIER_ACCESS_SHADER_RESOURCE) != 0)
			sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RAYTRACING | D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_ALL_SHADING | D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
				D3D12_BARRIER_SYNC_NON_PIXEL_SHADING;

		if((access & D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT) != 0)
			sync |= D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;

		// Rays traced in compute and ray tracing shaders, and builds reading bottom level structures, read acceleration structures. The debug layer
		// rejects vertex and pixel shading with structure reads.
		if((access & D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ) != 0)
			sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_RAYTRACING | D3D12_BARRIER_SYNC_ALL_SHADING |
				D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE |
				D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO;

		if((access & D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE) != 0)
			sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE;

		if((access & (D3D12_BARRIER_ACCESS_COPY_SOURCE | D3D12_BARRIER_ACCESS_COPY_DEST)) != 0)
			sync |= D3D12_BARRIER_SYNC_COPY;

		if((access & (D3D12_BARRIER_ACCESS_RESOLVE_SOURCE | D3D12_BARRIER_ACCESS_RESOLVE_DEST)) != 0)
			sync |= D3D12_BARRIER_SYNC_RESOLVE;

		return sync;
	}

	template<class T>
	bool ContainsOnly(T value, T mask)
	{
		return ((UINT64)value & ~(UINT64)mask) == 0;
	}

	bool IsDirectQueueLayout(D3D12_BARRIER_LAYOUT layout)
	{
		return layout >= D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COMMON && layout <= D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST;
	}

	bool IsComputeQueueLayout(D3D12_BARRIER_LAYOUT layout)
	{
		return layout >= D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COMMON && layout <= D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST;
	}

	D3D12_BARRIER_LAYOUT GetQueueSpecificLayout(GpuQueueType queueType, D3D12_BARRIER_LAYOUT directLayout, D3D12_BARRIER_LAYOUT computeLayout, D3D12_BARRIER_LAYOUT fallbackLayout)
	{
		if(queueType == GQT_GRAPHICS)
			return directLayout;

		if(queueType == GQT_COMPUTE)
			return computeLayout;

		return fallbackLayout;
	}

	bool IsLayoutSupportedOnQueue(D3D12_BARRIER_LAYOUT layout, GpuQueueType queueType)
	{
		if(IsDirectQueueLayout(layout))
			return queueType == GQT_GRAPHICS;

		if(IsComputeQueueLayout(layout))
			return queueType == GQT_COMPUTE;

		if(layout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE)
			return queueType == GQT_GRAPHICS || queueType == GQT_COMPUTE;

		if(queueType == GQT_TRANSFER)
			return layout == D3D12_BARRIER_LAYOUT_COMMON;

		if(queueType == GQT_GRAPHICS)
			return true;

		return layout == D3D12_BARRIER_LAYOUT_UNDEFINED || layout == D3D12_BARRIER_LAYOUT_COMMON ||
			layout == D3D12_BARRIER_LAYOUT_COPY_SOURCE || layout == D3D12_BARRIER_LAYOUT_COPY_DEST ||
			layout == D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS || layout == D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
	}
}

D3D12_BARRIER_SYNC D3D12BarrierUtility::GetStageSync(GpuStageFlags stages)
{
	if(stages.IsSet(GpuStageFlag::All))
		return D3D12_BARRIER_SYNC_ALL;

	D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_NONE;

	if(stages.IsSet(GpuStageFlag::DrawIndirect))
		sync |= D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;
	if(stages.IsSet(GpuStageFlag::VertexInputAttributes))
		sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING;
	if(stages.IsSet(GpuStageFlag::VertexInputIndices))
		sync |= D3D12_BARRIER_SYNC_INDEX_INPUT;
	if(stages.IsSetAny(GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::VertexShaderUniform | GpuStageFlag::VertexShaderAccelerationStructure))
		sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING;
	if(stages.IsSetAny(GpuStageFlag::FragmentShaderNonUniform | GpuStageFlag::FragmentShaderUniform | GpuStageFlag::FragmentShaderAccelerationStructure))
		sync |= D3D12_BARRIER_SYNC_PIXEL_SHADING;
	if(stages.IsSetAny(GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::ComputeShaderUniform | GpuStageFlag::ComputeShaderAccelerationStructure))
		sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
	if(stages.IsSetAny(GpuStageFlag::RayTracingShaderNonUniform | GpuStageFlag::RayTracingShaderUniform | GpuStageFlag::RayTracingShaderAccelerationStructure))
		sync |= D3D12_BARRIER_SYNC_RAYTRACING;
	if(stages.IsSetAny(GpuStageFlag::AccelerationStructureBuild | GpuStageFlag::AccelerationStructureBuildInput))
		sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
	if(stages.IsSet(GpuStageFlag::AccelerationStructureCopy))
		sync |= D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO;
	if(stages.IsSetAny(GpuStageFlag::EarlyFragmentTests | GpuStageFlag::LateFragmentTests))
		sync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL;
	if(stages.IsSet(GpuStageFlag::ColorAttachment))
		sync |= D3D12_BARRIER_SYNC_RENDER_TARGET;
	if(stages.IsSet(GpuStageFlag::Transfer))
		sync |= D3D12_BARRIER_SYNC_COPY;
	if(stages.IsSet(GpuStageFlag::Resolve))
		sync |= D3D12_BARRIER_SYNC_RESOLVE;

	// The host stage maps to no work. Fences order the CPU against the GPU, and a command list's writes are visible to the CPU once
	// its fence completes.
	return sync;
}

GpuStageFlags D3D12BarrierUtility::RemoveUnsupportedStages(GpuStageFlags stages, GpuStageFlags supportedStages)
{
	if(stages.IsSetAll(supportedStages))
		return GpuStageFlag::All;

	return stages & supportedStages;
}

D3D12BarrierScope D3D12BarrierUtility::GetBufferScope(GpuStageFlags stages, GpuAccessFlags access, D3D12_RESOURCE_FLAGS resourceFlags)
{
	D3D12BarrierScope scope;
	scope.Sync = GetStageSync(stages);
	scope.Access = GetBufferAccess(stages, access, resourceFlags);

	// The acceleration structure copy syncs only accept acceleration structure accesses. Serializations write their buffer as an unordered
	// access, and deserializations read theirs as a non-pixel shader resource, so they synchronize as non-pixel shading.
	if(scope.Sync != D3D12_BARRIER_SYNC_ALL && stages.IsSet(GpuStageFlag::AccelerationStructureCopy))
	{
		constexpr D3D12_BARRIER_SYNC kCopySyncs = (D3D12_BARRIER_SYNC)(D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO);
		scope.Sync = (D3D12_BARRIER_SYNC)((scope.Sync & ~kCopySyncs) | D3D12_BARRIER_SYNC_NON_PIXEL_SHADING);
	}

	return scope;
}

D3D12_BARRIER_SYNC D3D12BarrierUtility::GetCompatibleSync(const D3D12BarrierScope& scope)
{
	const D3D12_BARRIER_SYNC compatibleSyncs = GetAccessCompatibleSyncs(scope.Access);
	if(ContainsOnly(scope.Sync, compatibleSyncs))
		return scope.Sync;

	// Structure reads don't accept vertex and pixel shading, but accept all shading, which includes them
	constexpr D3D12_BARRIER_ACCESS kStructureAccesses = (D3D12_BARRIER_ACCESS)(D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE);
	if(ContainsOnly(scope.Access, kStructureAccesses))
	{
		constexpr D3D12_BARRIER_SYNC kGraphicsShaderSyncs = (D3D12_BARRIER_SYNC)(D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING);
		const D3D12_BARRIER_SYNC sync = (D3D12_BARRIER_SYNC)((scope.Sync & ~kGraphicsShaderSyncs) | D3D12_BARRIER_SYNC_ALL_SHADING);
		if(ContainsOnly(sync, compatibleSyncs))
			return sync;
	}

	// If the access scopes don't match the sync, we need to expand the sync mask. e.g. PIXEL_SHADING | DEPTH_STENCIL sync is not allowed with DEPTH_STENCIL_READ flag, but DRAW sync scope is.
	constexpr D3D12_BARRIER_SYNC kDrawSyncs = (D3D12_BARRIER_SYNC)(D3D12_BARRIER_SYNC_INDEX_INPUT | D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_DEPTH_STENCIL | D3D12_BARRIER_SYNC_RENDER_TARGET);
	constexpr D3D12_BARRIER_ACCESS kDrawAccesses = (D3D12_BARRIER_ACCESS)(D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_INDEX_BUFFER | D3D12_BARRIER_ACCESS_RENDER_TARGET |
		D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
	if(ContainsOnly(scope.Sync, kDrawSyncs) && ContainsOnly(scope.Access, kDrawAccesses))
		return D3D12_BARRIER_SYNC_DRAW;

	constexpr D3D12_BARRIER_SYNC kShaderSyncs = (D3D12_BARRIER_SYNC)(D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_COMPUTE_SHADING);
	constexpr D3D12_BARRIER_ACCESS kShaderAccesses = (D3D12_BARRIER_ACCESS)(D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
	if(ContainsOnly(scope.Sync, kShaderSyncs) && ContainsOnly(scope.Access, kShaderAccesses))
		return D3D12_BARRIER_SYNC_ALL_SHADING;

	return D3D12_BARRIER_SYNC_ALL;
}

D3D12_GLOBAL_BARRIER D3D12BarrierUtility::GetAliasGlobalBarrier(const GpuBarrierScope& scope)
{
	// Render target, depth-stencil and resolve accesses are tied to texture layouts, which global barriers do not express
	const GpuStageFlags textureOnlyStages = GpuStageFlag::ColorAttachment | GpuStageFlag::EarlyFragmentTests | GpuStageFlag::LateFragmentTests | GpuStageFlag::Resolve;

	// Accesses performed at @p stages that a global barrier can name
	auto fnGetAccess = [&textureOnlyStages](GpuStageFlags stages, GpuAccessFlags access)
	{
		stages &= ~textureOnlyStages;

		D3D12_BARRIER_ACCESS nativeAccess = D3D12_BARRIER_ACCESS_COMMON;
		if(access.IsSet(GpuAccessFlag::Write))
		{
			if(stages.IsSetAny(GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::FragmentShaderNonUniform | GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::RayTracingShaderNonUniform))
				nativeAccess |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;

			if(stages.IsSet(GpuStageFlag::Transfer))
				nativeAccess |= D3D12_BARRIER_ACCESS_COPY_DEST;
		}

		if(access.IsSet(GpuAccessFlag::Read))
		{
			if(stages.IsSet(GpuStageFlag::DrawIndirect))
				nativeAccess |= D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;

			if(stages.IsSet(GpuStageFlag::VertexInputAttributes))
				nativeAccess |= D3D12_BARRIER_ACCESS_VERTEX_BUFFER;

			if(stages.IsSet(GpuStageFlag::VertexInputIndices))
				nativeAccess |= D3D12_BARRIER_ACCESS_INDEX_BUFFER;

			if(stages.IsSetAny(GpuStageFlag::VertexShaderUniform | GpuStageFlag::FragmentShaderUniform | GpuStageFlag::ComputeShaderUniform | GpuStageFlag::RayTracingShaderUniform))
				nativeAccess |= D3D12_BARRIER_ACCESS_CONSTANT_BUFFER;

			if(stages.IsSetAny(GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::FragmentShaderNonUniform | GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::RayTracingShaderNonUniform | GpuStageFlag::AccelerationStructureBuildInput))
				nativeAccess |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;

			if(stages.IsSet(GpuStageFlag::Transfer))
				nativeAccess |= D3D12_BARRIER_ACCESS_COPY_SOURCE;
		}

		return nativeAccess != D3D12_BARRIER_ACCESS_COMMON ? nativeAccess : D3D12_BARRIER_ACCESS_NO_ACCESS;
	};

	// Source writes need a flush, and only common access flushes the writes of texture-only accesses. Source reads only need their execution
	// to complete, but without writes they are still named: no access before the barrier tells the driver that nothing accessed the memory
	// before it, so it may skip the wait.
	D3D12BarrierScope beforeScope;
	beforeScope.Sync = GetStageSync(scope.SourceStages);
	beforeScope.Access = fnGetAccess(scope.SourceStages, scope.SourceAccess & GpuAccessFlag::Write);
	if(beforeScope.Access == D3D12_BARRIER_ACCESS_NO_ACCESS)
		beforeScope.Access = fnGetAccess(scope.SourceStages, scope.SourceAccess);

	const bool hasTextureOnlyWrites = scope.SourceAccess.IsSet(GpuAccessFlag::Write) && scope.SourceStages.IsSetAny(textureOnlyStages);
	if(hasTextureOnlyWrites || (beforeScope.Access == D3D12_BARRIER_ACCESS_NO_ACCESS && beforeScope.Sync != D3D12_BARRIER_SYNC_NONE))
		beforeScope.Access = D3D12_BARRIER_ACCESS_COMMON;

	// No access after the barrier tells the driver that nothing accesses the memory after it, so it may skip the wait. The accesses of the
	// acquiring textures come from their own barriers. D3D12 requires common access after a global barrier with common access before.
	D3D12BarrierScope afterScope;
	afterScope.Sync = GetStageSync(scope.DestinationStages);
	afterScope.Access = fnGetAccess(scope.DestinationStages, scope.DestinationAccess);
	if(beforeScope.Access == D3D12_BARRIER_ACCESS_COMMON || (afterScope.Access == D3D12_BARRIER_ACCESS_NO_ACCESS && afterScope.Sync != D3D12_BARRIER_SYNC_NONE))
		afterScope.Access = D3D12_BARRIER_ACCESS_COMMON;

	D3D12_GLOBAL_BARRIER barrier{};
	barrier.SyncBefore = GetCompatibleSync(beforeScope);
	barrier.SyncAfter = GetCompatibleSync(afterScope);
	barrier.AccessBefore = beforeScope.Access;
	barrier.AccessAfter = afterScope.Access;

	return barrier;
}

D3D12_BUFFER_BARRIER D3D12BarrierUtility::GetAccelerationStructureBarrier(ID3D12Resource* resource, const GpuBarrierScope& scope)
{
	B3D_ASSERT(resource != nullptr);

	D3D12BarrierScope beforeScope;
	beforeScope.Sync = GetStageSync(scope.SourceStages);
	beforeScope.Access = GetAccelerationStructureAccess(scope.SourceStages, scope.SourceAccess);

	D3D12BarrierScope afterScope;
	afterScope.Sync = GetStageSync(scope.DestinationStages);
	afterScope.Access = GetAccelerationStructureAccess(scope.DestinationStages, scope.DestinationAccess);

	D3D12_BUFFER_BARRIER barrier{};
	barrier.SyncBefore = GetCompatibleSync(beforeScope);
	barrier.SyncAfter = GetCompatibleSync(afterScope);
	barrier.AccessBefore = beforeScope.Access;
	barrier.AccessAfter = afterScope.Access;
	barrier.pResource = resource;
	barrier.Offset = 0;
	barrier.Size = UINT64_MAX;

	return barrier;
}

D3D12_BARRIER_ACCESS D3D12BarrierUtility::GetAccelerationStructureAccess(GpuStageFlags stages, GpuAccessFlags access)
{
	D3D12_BARRIER_ACCESS nativeAccess = D3D12_BARRIER_ACCESS_COMMON;
	const GpuStageFlags readStages = GpuStageFlag::AllShaderAccelerationStructure | GpuStageFlag::AccelerationStructureBuild | GpuStageFlag::AccelerationStructureCopy;
	if(access.IsSet(GpuAccessFlag::Read) && stages.IsSetAny(readStages))
		nativeAccess |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;

	if(access.IsSet(GpuAccessFlag::Write) && stages.IsSetAny(GpuStageFlag::AccelerationStructureBuild | GpuStageFlag::AccelerationStructureCopy))
		nativeAccess |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;

	// Host accesses map to no GPU access, and a scope without synchronization must name no access
	return nativeAccess != D3D12_BARRIER_ACCESS_COMMON ? nativeAccess : D3D12_BARRIER_ACCESS_NO_ACCESS;
}

D3D12_BUFFER_BARRIER D3D12BarrierUtility::GetBufferBarrier(ID3D12Resource* resource, const GpuBarrierScope& scope)
{
	B3D_ASSERT(resource != nullptr);

	const D3D12_RESOURCE_FLAGS resourceFlags = resource->GetDesc().Flags;
	const D3D12BarrierScope beforeScope = GetBufferScope(scope.SourceStages, scope.SourceAccess, resourceFlags);
	const D3D12BarrierScope afterScope = GetBufferScope(scope.DestinationStages, scope.DestinationAccess, resourceFlags);

	D3D12_BUFFER_BARRIER barrier{};
	barrier.SyncBefore = GetCompatibleSync(beforeScope);
	barrier.SyncAfter = afterScope.Sync;
	barrier.AccessBefore = beforeScope.Access;
	barrier.AccessAfter = afterScope.Access;
	barrier.pResource = resource;
	barrier.Offset = 0;
	barrier.Size = UINT64_MAX;

	return barrier;
}

D3D12_TEXTURE_BARRIER D3D12BarrierUtility::GetTextureBarrier(ID3D12Resource* resource, const GpuTextureSubresourceRange& range, const GpuBarrierScope& scope, GpuImageLayout logicalBeforeLayout, GpuImageLayout logicalAfterLayout, const D3D12TextureLayout& nativeBeforeLayout, const D3D12TextureLayout& nativeAfterLayout, D3D12_TEXTURE_BARRIER_FLAGS flags)
{
	B3D_ASSERT(resource != nullptr);
	B3D_ASSERT(range.HasSingleAspect());

	D3D12BarrierScope beforeScope;
	beforeScope.Access = nativeBeforeLayout.IsUndefined(range.AspectMask) ? D3D12_BARRIER_ACCESS_NO_ACCESS :
		GetTextureAccess(scope.SourceStages, scope.SourceAccess, logicalBeforeLayout, range.AspectMask);
	beforeScope.Sync = GetTextureSync(scope.SourceStages, beforeScope.Access);
	const D3D12BarrierScope afterScope = GetTextureScope(scope.DestinationStages, scope.DestinationAccess, logicalAfterLayout, range.AspectMask);

	D3D12_TEXTURE_BARRIER barrier{};
	barrier.SyncBefore = GetCompatibleSync(beforeScope);
	barrier.SyncAfter = afterScope.Sync;
	barrier.AccessBefore = beforeScope.Access;
	barrier.AccessAfter = afterScope.Access;
	barrier.LayoutBefore = nativeBeforeLayout.GetLayout(range.AspectMask);
	barrier.LayoutAfter = nativeAfterLayout.GetLayout(range.AspectMask);
	barrier.pResource = resource;
	barrier.Subresources.IndexOrFirstMipLevel = range.BaseMipLevel;
	barrier.Subresources.NumMipLevels = range.MipLevelCount;
	barrier.Subresources.FirstArraySlice = range.BaseArrayLayer;
	barrier.Subresources.NumArraySlices = range.ArrayLayerCount;
	barrier.Subresources.FirstPlane = range.AspectMask.IsSet(GpuTextureAspectFlag::Stencil) ? 1 : 0;
	barrier.Subresources.NumPlanes = 1;

	// D3D12 rejects a barrier from or into a layout with no access, such as the present layout, unless the sync on that side is none.
	// Work on that side is then ordered by ExecuteCommandLists() boundaries instead.
	B3D_ASSERT((barrier.AccessBefore != D3D12_BARRIER_ACCESS_NO_ACCESS || barrier.LayoutBefore == D3D12_BARRIER_LAYOUT_UNDEFINED || barrier.SyncBefore == D3D12_BARRIER_SYNC_NONE ||
		barrier.SyncBefore == D3D12_BARRIER_SYNC_SPLIT) && "A barrier from a layout with no access must not synchronize with earlier work.");
	B3D_ASSERT((barrier.AccessAfter != D3D12_BARRIER_ACCESS_NO_ACCESS || barrier.LayoutAfter == D3D12_BARRIER_LAYOUT_UNDEFINED || barrier.SyncAfter == D3D12_BARRIER_SYNC_NONE ||
		barrier.SyncAfter == D3D12_BARRIER_SYNC_SPLIT) && "A barrier into a layout with no access must not synchronize with later work.");

	B3D_ASSERT((flags & D3D12_TEXTURE_BARRIER_FLAG_DISCARD) == 0 || barrier.LayoutBefore == D3D12_BARRIER_LAYOUT_UNDEFINED);
	barrier.Flags = flags;

	return barrier;
}

D3D12_BARRIER_ACCESS D3D12BarrierUtility::GetBufferAccess(GpuStageFlags stages, GpuAccessFlags access, D3D12_RESOURCE_FLAGS resourceFlags)
{
	if(!access.IsSetAny(GpuAccessFlag::Read | GpuAccessFlag::Write))
		return D3D12_BARRIER_ACCESS_NO_ACCESS;

	D3D12_BARRIER_ACCESS nativeAccess = D3D12_BARRIER_ACCESS_COMMON;
	const bool reads = access.IsSet(GpuAccessFlag::Read);
	const bool writes = access.IsSet(GpuAccessFlag::Write);

	if(stages.IsSet(GpuStageFlag::VertexInputAttributes) && reads)
		nativeAccess |= D3D12_BARRIER_ACCESS_VERTEX_BUFFER;

	if(stages.IsSet(GpuStageFlag::VertexInputIndices) && reads)
		nativeAccess |= D3D12_BARRIER_ACCESS_INDEX_BUFFER;

	if(stages.IsSetAny(GpuStageFlag::VertexShaderUniform | GpuStageFlag::FragmentShaderUniform | GpuStageFlag::ComputeShaderUniform | GpuStageFlag::RayTracingShaderUniform) && reads)
		nativeAccess |= D3D12_BARRIER_ACCESS_CONSTANT_BUFFER;

	if(stages.IsSet(GpuStageFlag::DrawIndirect) && reads)
		nativeAccess |= D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;

	if(stages.IsSetAny(GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::FragmentShaderNonUniform | GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::RayTracingShaderNonUniform))
		nativeAccess |= writes ? D3D12_BARRIER_ACCESS_UNORDERED_ACCESS : D3D12_BARRIER_ACCESS_SHADER_RESOURCE;

	// The only buffers builds access in this stage, other than the structures (see GetAccelerationStructureAccess()), are their scratch memory,
	// which they read and write as unordered access
	if(stages.IsSet(GpuStageFlag::AccelerationStructureBuild))
		nativeAccess |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;

	// Builds read their geometry and instances as shader resources
	if(stages.IsSet(GpuStageFlag::AccelerationStructureBuildInput) && reads)
		nativeAccess |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;

	// Serializations write their buffer as unordered access, and deserializations read theirs as a shader resource
	if(stages.IsSet(GpuStageFlag::AccelerationStructureCopy))
		nativeAccess |= writes ? D3D12_BARRIER_ACCESS_UNORDERED_ACCESS : D3D12_BARRIER_ACCESS_SHADER_RESOURCE;

	if(stages.IsSet(GpuStageFlag::Transfer))
	{
		if(reads)
			nativeAccess |= D3D12_BARRIER_ACCESS_COPY_SOURCE;

		if(writes)
			nativeAccess |= D3D12_BARRIER_ACCESS_COPY_DEST;
	}

	// A logical scope can combine shader-reader stages with a write elsewhere; only UAV-capable pages may name UAV access.
	if((resourceFlags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0)
		nativeAccess = (D3D12_BARRIER_ACCESS)(nativeAccess & ~D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);

	// Host accesses map to no GPU access, and a scope without synchronization must name no access
	return nativeAccess != D3D12_BARRIER_ACCESS_COMMON ? nativeAccess : D3D12_BARRIER_ACCESS_NO_ACCESS;
}

D3D12_BARRIER_ACCESS D3D12BarrierUtility::GetTextureAccess(GpuStageFlags stages, GpuAccessFlags access, GpuImageLayout layout, GpuTextureAspectFlags aspects)
{
	if(!access.IsSetAny(GpuAccessFlag::Read | GpuAccessFlag::Write))
		return D3D12_BARRIER_ACCESS_NO_ACCESS;

	const bool writes = access.IsSet(GpuAccessFlag::Write);

	if(stages == GpuStageFlag::Transfer)
		return writes ? D3D12_BARRIER_ACCESS_COPY_DEST : D3D12_BARRIER_ACCESS_COPY_SOURCE;

	switch(layout)
	{
	case GpuImageLayout::General:
		// GENERAL maps to the native UAV layout, whose compatible shader access is UAV for reads as well as writes.
		return D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
	case GpuImageLayout::ColorAttachment:
		return D3D12_BARRIER_ACCESS_RENDER_TARGET;
	case GpuImageLayout::DepthStencilAttachment:
		return writes ? D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE : D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
	case GpuImageLayout::DepthStencilReadOnly:
	case GpuImageLayout::DepthReadOnlyStencilAttachment:
	case GpuImageLayout::DepthAttachmentStencilReadOnly:
	{
		bool readOnlyAspect = layout == GpuImageLayout::DepthStencilReadOnly;
		if(!readOnlyAspect)
		{
			const bool depthOnly = aspects.IsSet(GpuTextureAspectFlag::Depth) && !aspects.IsSet(GpuTextureAspectFlag::Stencil);
			const bool stencilOnly = aspects.IsSet(GpuTextureAspectFlag::Stencil) && !aspects.IsSet(GpuTextureAspectFlag::Depth);
			readOnlyAspect = layout == GpuImageLayout::DepthReadOnlyStencilAttachment ? depthOnly : stencilOnly;
		}

		if(!readOnlyAspect)
			return D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;

		D3D12_BARRIER_ACCESS nativeAccess = D3D12_BARRIER_ACCESS_COMMON;
		if(stages.IsSetAny(GpuStageFlag::EarlyFragmentTests | GpuStageFlag::LateFragmentTests))
			nativeAccess |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;

		if(stages.IsSetAny(GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::FragmentShaderNonUniform | GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::RayTracingShaderNonUniform))
			nativeAccess |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;

		return nativeAccess != D3D12_BARRIER_ACCESS_COMMON ? nativeAccess : D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
	}
	case GpuImageLayout::ShaderReadOnly:
		return D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
	case GpuImageLayout::TransferSource:
		return D3D12_BARRIER_ACCESS_COPY_SOURCE;
	case GpuImageLayout::TransferDestination:
		return D3D12_BARRIER_ACCESS_COPY_DEST;
	case GpuImageLayout::ResolveSource:
		return D3D12_BARRIER_ACCESS_RESOLVE_SOURCE;
	case GpuImageLayout::ResolveDestination:
		return D3D12_BARRIER_ACCESS_RESOLVE_DEST;
	case GpuImageLayout::Present:
		return D3D12_BARRIER_ACCESS_COMMON;
	case GpuImageLayout::Undefined:
	default:
		return D3D12_BARRIER_ACCESS_NO_ACCESS;
	}
}

D3D12BarrierScope D3D12BarrierUtility::GetTextureScope(GpuStageFlags stages, GpuAccessFlags access, GpuImageLayout layout, GpuTextureAspectFlags aspects)
{
	D3D12BarrierScope scope;
	scope.Access = GetTextureAccess(stages, access, layout, aspects);
	scope.Sync = GetTextureSync(stages, scope.Access);
	return scope;
}

D3D12_BARRIER_SYNC D3D12BarrierUtility::GetTextureSync(GpuStageFlags stages, D3D12_BARRIER_ACCESS access)
{
	const D3D12_BARRIER_SYNC stageSync = GetStageSync(stages);
	if(access == D3D12_BARRIER_ACCESS_NO_ACCESS)
		return stageSync;

	if(stageSync == D3D12_BARRIER_SYNC_ALL)
		return D3D12_BARRIER_SYNC_ALL;

	if(stageSync == D3D12_BARRIER_SYNC_NONE)
	{
		B3D_ASSERT(false && "D3D12 texture access requires a synchronization stage.");
		return D3D12_BARRIER_SYNC_ALL;
	}

	if(access == D3D12_BARRIER_ACCESS_COMMON)
		return stageSync;

	D3D12_BARRIER_SYNC requiredSync = D3D12_BARRIER_SYNC_NONE;
	if((access & D3D12_BARRIER_ACCESS_RENDER_TARGET) != 0)
		requiredSync |= D3D12_BARRIER_SYNC_RENDER_TARGET;

	if((access & (D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE)) != 0)
		requiredSync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL;

	if((access & (D3D12_BARRIER_ACCESS_COPY_SOURCE | D3D12_BARRIER_ACCESS_COPY_DEST)) != 0)
		requiredSync |= D3D12_BARRIER_SYNC_COPY;

	if((access & (D3D12_BARRIER_ACCESS_RESOLVE_SOURCE | D3D12_BARRIER_ACCESS_RESOLVE_DEST)) != 0)
		requiredSync |= D3D12_BARRIER_SYNC_RESOLVE;

	if((access & (D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS)) != 0)
	{
		const GpuStageFlags shaderStages = stages & (GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::FragmentShaderNonUniform | GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::RayTracingShaderNonUniform);
		const D3D12_BARRIER_SYNC shaderSync = GetStageSync(shaderStages);
		if(shaderSync == D3D12_BARRIER_SYNC_NONE)
		{
			B3D_ASSERT(false && "D3D12 shader texture access requires at least one shader stage.");
			return D3D12_BARRIER_SYNC_ALL_SHADING;
		}

		requiredSync |= shaderSync;
	}

	if(requiredSync != D3D12_BARRIER_SYNC_NONE)
		return requiredSync;

	B3D_ASSERT(false && "D3D12 texture access has no compatible synchronization stage.");
	return D3D12_BARRIER_SYNC_ALL;
}

D3D12BarrierScope D3D12BarrierUtility::GetTextureLayoutScope(GpuImageLayout layout, const D3D12TextureLayout& nativeLayout, GpuTextureAspectFlags aspects, GpuStageFlags preferredStages)
{
	// TODO - Deriving access type from layout might be too broad, need to investigate if we can do this more narrowly
	GpuStageFlags stages = GpuStageFlag::None;
	GpuAccessFlags access = GpuAccessFlag::None;
	switch(layout)
	{
	case GpuImageLayout::General:
	case GpuImageLayout::ShaderReadOnly:
		stages = preferredStages & GpuStageFlag::AllShader;
		if(stages == GpuStageFlag::None)
		{
			const D3D12_BARRIER_LAYOUT aspectLayout = nativeLayout.GetLayout(aspects);
			stages = IsComputeQueueLayout(aspectLayout) ? GpuStageFlag::ComputeShaderNonUniform : GpuStageFlag::FragmentShaderNonUniform;
		}
		access = layout == GpuImageLayout::General ? GpuAccessFlag::Read | GpuAccessFlag::Write : GpuAccessFlag::Read;
		break;
	case GpuImageLayout::ColorAttachment:
		stages = GpuStageFlag::ColorAttachment;
		access = GpuAccessFlag::Read | GpuAccessFlag::Write;
		break;
	case GpuImageLayout::DepthStencilAttachment:
	case GpuImageLayout::DepthReadOnlyStencilAttachment:
	case GpuImageLayout::DepthAttachmentStencilReadOnly:
		stages = GpuStageFlag::EarlyFragmentTests | GpuStageFlag::LateFragmentTests;
		access = GpuAccessFlag::Read | GpuAccessFlag::Write;
		break;
	case GpuImageLayout::DepthStencilReadOnly:
		stages = GpuStageFlag::EarlyFragmentTests | GpuStageFlag::LateFragmentTests;
		access = GpuAccessFlag::Read;
		break;
	case GpuImageLayout::TransferSource:
		stages = GpuStageFlag::Transfer;
		access = GpuAccessFlag::Read;
		break;
	case GpuImageLayout::TransferDestination:
		stages = GpuStageFlag::Transfer;
		access = GpuAccessFlag::Write;
		break;
	case GpuImageLayout::ResolveSource:
		stages = GpuStageFlag::Resolve;
		access = GpuAccessFlag::Read;
		break;
	case GpuImageLayout::ResolveDestination:
		stages = GpuStageFlag::Resolve;
		access = GpuAccessFlag::Write;
		break;
	case GpuImageLayout::Present:
		return { D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_ACCESS_COMMON };
	case GpuImageLayout::Undefined:
	default:
		return GetTextureScope(preferredStages, GpuAccessFlag::None, layout, aspects);
	}

	return GetTextureScope(stages, access, layout, aspects);
}

D3D12TextureLayout D3D12BarrierUtility::TranslateTextureLayout(GpuImageLayout layout, GpuQueueType queueType, const D3D12TextureLayoutOptions& options, bool isAccessedOnSeveralQueueTypes)
{
	// Layouts several queue types access are the ones every queue type can use
	const auto fnGetQueueLayout = [queueType, isAccessedOnSeveralQueueTypes](D3D12_BARRIER_LAYOUT directLayout, D3D12_BARRIER_LAYOUT computeLayout, D3D12_BARRIER_LAYOUT commonLayout)
	{
		return isAccessedOnSeveralQueueTypes ? commonLayout : GetQueueSpecificLayout(queueType, directLayout, computeLayout, commonLayout);
	};

	const bool isReadOnSeveralQueueTypes = options.AllowConcurrentQueueReads || isAccessedOnSeveralQueueTypes;

	switch(layout)
	{
	case GpuImageLayout::General:
		return D3D12TextureLayout(fnGetQueueLayout(
			D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_UNORDERED_ACCESS,
			D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_UNORDERED_ACCESS,
			D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS));
	case GpuImageLayout::ColorAttachment:
		return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_RENDER_TARGET);
	case GpuImageLayout::DepthStencilAttachment:
		return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE);
	case GpuImageLayout::DepthStencilReadOnly:
		if(isReadOnSeveralQueueTypes)
			return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE);

		return D3D12TextureLayout(GetQueueSpecificLayout(queueType,
			D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ,
			D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE,
			D3D12_BARRIER_LAYOUT_SHADER_RESOURCE));
	case GpuImageLayout::DepthReadOnlyStencilAttachment:
		return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ, D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE);
	case GpuImageLayout::DepthAttachmentStencilReadOnly:
		return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE, D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ);
	case GpuImageLayout::ShaderReadOnly:
		if(options.IsSampleableOnly)
			return D3D12TextureLayout::Common();

		if(isReadOnSeveralQueueTypes)
			return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_SHADER_RESOURCE);

		return D3D12TextureLayout(GetQueueSpecificLayout(queueType,
			D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_SHADER_RESOURCE,
			D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_SHADER_RESOURCE,
			D3D12_BARRIER_LAYOUT_SHADER_RESOURCE));
	case GpuImageLayout::TransferSource:
		if(options.IsSampleableOnly || options.IsPresentable || queueType == GQT_TRANSFER)
			return D3D12TextureLayout::Common();

		return D3D12TextureLayout(fnGetQueueLayout(
			D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_SOURCE,
			D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_SOURCE,
			D3D12_BARRIER_LAYOUT_COPY_SOURCE));
	case GpuImageLayout::TransferDestination:
		if(options.IsSampleableOnly || options.IsPresentable || queueType == GQT_TRANSFER)
			return D3D12TextureLayout::Common();

		return D3D12TextureLayout(fnGetQueueLayout(
			D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_COPY_DEST,
			D3D12_BARRIER_LAYOUT_COMPUTE_QUEUE_COPY_DEST,
			D3D12_BARRIER_LAYOUT_COPY_DEST));
	case GpuImageLayout::ResolveSource:
		return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE);
	case GpuImageLayout::ResolveDestination:
		return D3D12TextureLayout(D3D12_BARRIER_LAYOUT_RESOLVE_DEST);
	case GpuImageLayout::Present:
		return D3D12TextureLayout::Present();
	case GpuImageLayout::Undefined:
	default:
		return D3D12TextureLayout::Undefined();
	}
}

bool D3D12BarrierUtility::IsTextureLayoutSupportedOnQueue(const D3D12TextureLayout& layout, GpuTextureAspectFlags aspects, GpuQueueType queueType)
{
	if(aspects.IsSet(GpuTextureAspectFlag::Color) && !IsLayoutSupportedOnQueue(layout.GetLayout(GpuTextureAspectFlag::Color), queueType))
		return false;

	if(aspects.IsSet(GpuTextureAspectFlag::Depth) && !IsLayoutSupportedOnQueue(layout.GetLayout(GpuTextureAspectFlag::Depth), queueType))
		return false;

	return !aspects.IsSet(GpuTextureAspectFlag::Stencil) || IsLayoutSupportedOnQueue(layout.GetLayout(GpuTextureAspectFlag::Stencil), queueType);
}

bool D3D12BarrierUtility::CanTransitionTextureLayoutOnQueue(const D3D12TextureLayout& layout, GpuTextureAspectFlags aspects, GpuQueueType queueType)
{
	if(queueType == GQT_TRANSFER)
		return false;

	auto fnCanTransition = [queueType](D3D12_BARRIER_LAYOUT nativeLayout)
	{
		if(nativeLayout == D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE)
			return queueType == GQT_GRAPHICS;

		return IsLayoutSupportedOnQueue(nativeLayout, queueType);
	};

	if(aspects.IsSet(GpuTextureAspectFlag::Color) && !fnCanTransition(layout.GetLayout(GpuTextureAspectFlag::Color)))
		return false;

	if(aspects.IsSet(GpuTextureAspectFlag::Depth) && !fnCanTransition(layout.GetLayout(GpuTextureAspectFlag::Depth)))
		return false;

	return !aspects.IsSet(GpuTextureAspectFlag::Stencil) || fnCanTransition(layout.GetLayout(GpuTextureAspectFlag::Stencil));
}

bool D3D12BarrierUtility::CanTransitionTextureLayoutOnQueue(const D3D12TextureLayout& source, const D3D12TextureLayout& destination, GpuTextureAspectFlags aspects, GpuQueueType queueType)
{
	for(GpuTextureAspectFlag aspect : { GpuTextureAspectFlag::Color, GpuTextureAspectFlag::Depth, GpuTextureAspectFlag::Stencil })
	{
		// Planes that keep their layout need no transition
		if(!aspects.IsSet(aspect) || source.GetLayout(aspect) == destination.GetLayout(aspect))
			continue;

		if(!CanTransitionTextureLayoutOnQueue(source, aspect, queueType) || !CanTransitionTextureLayoutOnQueue(destination, aspect, queueType))
			return false;
	}

	return true;
}

D3D12TextureLayout D3D12BarrierUtility::GetTransferHandoffLayout(const D3D12TextureLayout& source, const D3D12TextureLayout& destination, GpuQueueType releaseQueueType)
{
	// Returns the handoff layout of the plane that @p aspect selects
	const auto fnGetPlaneHandoffLayout = [&source, &destination, releaseQueueType](GpuTextureAspectFlag aspect)
	{
		if(source.GetLayout(aspect) == D3D12_BARRIER_LAYOUT_UNDEFINED)
			return D3D12_BARRIER_LAYOUT_UNDEFINED;

		if(CanTransitionTextureLayoutOnQueue(source, destination, aspect, releaseQueueType))
			return destination.GetLayout(aspect);

		return D3D12_BARRIER_LAYOUT_COMMON;
	};

	// The depth aspect selects the color or depth plane
	return D3D12TextureLayout(fnGetPlaneHandoffLayout(GpuTextureAspectFlag::Depth), fnGetPlaneHandoffLayout(GpuTextureAspectFlag::Stencil));
}
