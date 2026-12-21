//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DNullPrerequisites.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"

namespace b3d
{
	namespace render
	{
		class NullGpuDevice;
		class NullGpuCommandBufferPool;

		/** @addtogroup NullGpuBackend 
		 *  @{
		 */

		/** Null command buffer. Buffer copies run on submission, while drawing and dispatching have no effect. */
		class NullGpuCommandBuffer final : public GpuCommandBuffer
		{
		public:
			NullGpuCommandBuffer(NullGpuDevice& device, NullGpuCommandBufferPool& pool, u32 id, GpuQueueType queueType, const GpuCommandBufferCreateInformation& createInformation);
			~NullGpuCommandBuffer() override = default;

			void SetName(const StringView& name) override {}

			void SetDynamicBufferOffset(u32 set, u32 bufferIndex, u32 offset) override {}
			void SetVertexDescription(const TShared<VertexDescription>& vertexDescription) override {}
			void SetDrawOperation(DrawOperationType operation) override {}
			void EndRenderPass() override {}
			bool IsInRenderPass() const override { return false; }
			void SetViewport(const Area2& area) override {}
			void ClearRenderTarget(RenderSurfaceMask mask) override {}
			void ClearViewport(RenderSurfaceMask mask) override {}
			void EnableScissorTest(u32 left, u32 top, u32 right, u32 bottom) override {}
			void DisableScissorTest() override {}
			void SetStencilReferenceValue(u32 value) override {}
			void WriteTimestamp(GpuQueryId query, const TShared<GpuQueryPool>& queryPool) override {}
			void BeginQuery(GpuQueryId query, const TShared<GpuQueryPool>& queryPool, GpuQueryFlags flags) override {}
			void EndQuery(GpuQueryId query, const TShared<GpuQueryPool>& queryPool) override {}
			void ResetQueries(const TShared<GpuQueryPool>& queryPool) override {}
			void BeginLabel(const StringView& name) override {}
			void EndLabel() override {}
			void InsertLabel(const StringView& name) override {}
			void End() override;
			void NotifyWillQueueForSubmit(GpuQueueId queueId, GpuQueueMask syncMask) override;

			using GpuCommandBuffer::CopyBufferToBuffer;
			using GpuCommandBuffer::CopyBufferToTexture;
			using GpuCommandBuffer::CopyTextureToBuffer;
			using GpuCommandBuffer::CopyTexture;

			void CopyBufferToBuffer(IGpuBufferResource& source, IGpuBufferResource& destination, TArrayView<const GpuBufferCopyRange> ranges) override;
			void CopyBufferToTexture(IGpuBufferResource& source, IGpuImageResource& destination, const GpuImageCopyInformation& information) override {}
			void CopyTextureToBuffer(IGpuImageResource& source, IGpuBufferResource& destination, const GpuImageCopyInformation& information) override {}
			void CopyTexture(IGpuImageResource& source, IGpuImageResource& destination, const GpuImageCopyInformation& information) override {}

			/** Writes a black image, the contents of every null window. */
			void CopyWindowToBuffer(const TShared<RenderWindow>& source, const TShared<GpuBuffer>& destination) override;

			/** Returns the identifier of this command buffer within its pool. */
			u32 GetId() const { return mId; }

			/** Executes recorded copies and completes the submission on @p queueId. */
			void Execute(GpuQueueId queueId);

		private:
			friend class NullGpuCommandBufferPool;

			struct BufferCopy
			{
				BufferCopy(const u8* source, u8* destination, u32 size)
					: Source(source), Destination(destination), Size(size)
				{ }

				const u8* Source;
				u8* Destination;
				u32 Size;
			};

			bool RecordBarriers(const GpuBarriers& barriers, GpuBarrierPhase phase, GpuSplitBarrier* split) override { return true; }

			bool RecordBarriers(const GpuResourceBarriers& barriers) override { return true; }

			u32 mId;
			TInlineArray<BufferCopy, 1> mBufferCopies;
		};

		/** @} */
	} // namespace render
} // namespace b3d
