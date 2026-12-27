//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuCompletionTracker.h"
#include "GpuBackend/B3DGpuTimelineFence.h"
#include "Image/B3DTexture.h"
#include "Threading/B3DAsyncOp.h"
#include "Utility/B3DTArrayView.h"

namespace b3d
{
	class GpuDevice;
	class GpuTransferQueue;
	class IGpuAllocator;
	class IGpuResource;
	struct GpuBufferCreateInformation;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**
	 * Staging buffer created by GpuTransferQueue::CreateStagingWriteBuffer() or GpuTransferQueue::CreateStagingReadBuffer(). Move-only;
	 * releases its staging memory once destroyed, unless it was passed to the queue.
	 */
	class GpuStagingBuffer
	{
	public:
		GpuStagingBuffer() = default;
		B3D_EXPORT GpuStagingBuffer(GpuStagingBuffer&& other) noexcept;
		B3D_EXPORT GpuStagingBuffer& operator=(GpuStagingBuffer&& other) noexcept;
		B3D_EXPORT ~GpuStagingBuffer();

		GpuStagingBuffer(const GpuStagingBuffer&) = delete;
		GpuStagingBuffer& operator=(const GpuStagingBuffer&) = delete;

		/** Returns the buffer, or null if the handle is empty. */
		const TShared<render::GpuBuffer>& GetBuffer() const { return mBuffer; }

	private:
		friend class GpuTransferQueue;

		GpuStagingBuffer(GpuTransferQueue& queue, TShared<render::GpuBuffer> buffer, u64 epoch);

		/** Releases the staging memory if the handle still owns it, and empties the handle. */
		void Release();

		GpuTransferQueue* mQueue = nullptr;
		TShared<render::GpuBuffer> mBuffer;
		u64 mEpoch = 0; /**< Staging epoch the buffer was created in. */
	};

	/**
	 * Transfers data between the CPU and buffers and textures through staging buffers, and copies the resources the memory defragmenter moves.
	 *
	 * Transfers to one resource run in the order they were queued. A queued transfer runs before the first submitted command buffer that
	 * starts using the resource after the transfer is queued, and at the latest at the end of the frame (GpuDevice::EndFrame()). A command
	 * buffer whose shaders read the bindless resource heap counts as using every buffer created with GpuBufferFlag::Bindless and every texture
	 * created with TextureUsageFlag::Bindless. An upload that fully covers an earlier queued upload to the same resource replaces it, unless a read
	 * or a relocation was queued in between. Reads are submitted as soon as they are queued.
	 *
	 * A transfer writes and reads the native resource its resource had when the transfer was queued, even if the resource gets a new one
	 * later. Submitting a command buffer takes the transfers it needs into a numbered batch at once, on the submitting thread, so a transfer
	 * queued after the submission never joins them. Batches are recorded and submitted in the order they were taken, on the submit thread,
	 * on the first graphics queue. A batch waits for the earlier work on other queues that accessed what it transfers. Reads through a
	 * bindless heap aren't known, so a batch that overwrites, reads or relocates a bindless resource waits for all earlier work on every
	 * queue. The first upload to a buffer or a texture subresource doesn't wait, as there is nothing to read before it. Neither does an
	 * upload queued with NoOverwrite.
	 */
	class GpuTransferQueue
	{
	public:
		/** Command buffer the queue recorded transfer batches into, for the submit thread to submit. */
		struct RecordedTransfers
		{
			/** Null if nothing was recorded. Ended and queued for submission on the first graphics queue. The caller submits it there. */
			TShared<render::GpuCommandBuffer> CommandBuffer;

			/** Batch fence and the number of the last batch recorded, for the submission to signal. */
			GpuTimelineFenceAndValue SignalFence;

			/** True if any of the transfers are to bindless resources, which command buffers use without tracking them. */
			bool HasBindlessTransfers = false;
		};

		B3D_EXPORT explicit GpuTransferQueue(GpuDevice& device);
		B3D_EXPORT ~GpuTransferQueue();

		GpuTransferQueue(const GpuTransferQueue&) = delete;
		GpuTransferQueue& operator=(const GpuTransferQueue&) = delete;

		/**
		 * Creates a single-use, CPU-writable staging buffer of @p size bytes for a copy to the GPU. Pass it to QueueUpload() or RecordUpload().
		 * Its memory is reused once the copy from it has executed, or once the handle is destroyed if it was never passed on. Returns an empty
		 * handle if the buffer can't be created. Thread safe.
		 *
		 * @param size		Size of the buffer, in bytes.
		 * @param memory	GpuBufferMemory::Mapped for data the CPU writes. GpuBufferMemory::MappedCached for data read from a file, since
		 *					reading into memory the CPU caches takes less CPU time on some systems. GpuBufferMemory::Device isn't allowed.
		 */
		B3D_EXPORT GpuStagingBuffer CreateStagingWriteBuffer(u32 size, GpuBufferMemory memory = GpuBufferMemory::Mapped);

		/**
		 * Creates a single-use, CPU-readable staging buffer of @p size bytes for a copy from the GPU. Its memory is reused once the handle is
		 * destroyed, so destroy it once the data has been read. Returns an empty handle if the buffer can't be created. Thread safe.
		 */
		B3D_EXPORT GpuStagingBuffer CreateStagingReadBuffer(u32 size);

		/**
		 * Queues a copy from a staging buffer into a buffer. Thread safe.
		 *
		 * @param source				Staging buffer to copy from, starting at its first byte.
		 * @param destination			Buffer to copy into.
		 * @param destinationOffset		Offset in @p destination to copy to, in bytes.
		 * @param length				Number of bytes to copy.
		 * @param flags					Pass GpuBufferWriteFlag::NoOverwrite if no GPU work uses the written range. An upload to a bindless buffer then
		 *								doesn't wait for earlier GPU work. Other flags have no effect.
		 */
		B3D_EXPORT void QueueUpload(GpuStagingBuffer&& source, const TShared<render::GpuBuffer>& destination, u32 destinationOffset, u32 length, render::GpuBufferWriteFlags flags = render::GpuBufferWriteFlag::Normal);

		/**
		 * Queues a copy of @p source, laid out as returned by render::Texture::GetStagingBufferPitchForSubresource(), into one subresource.
		 * The copy discards the previous contents of the subresource. Thread safe.
		 *
		 * @param source			Staging buffer to copy from.
		 * @param destination		Texture to copy into.
		 * @param mipLevel			Mip level to copy into.
		 * @param arrayLayer		Array layer or cubemap face to copy into.
		 * @param flags				Pass TextureWriteFlag::NoOverwrite if no GPU work uses the written subresource. An upload to a bindless texture
		 *							then doesn't wait for earlier GPU work. Other flags have no effect.
		 */
		B3D_EXPORT void QueueUpload(GpuStagingBuffer&& source, const TShared<render::Texture>& destination, u32 mipLevel, u32 arrayLayer, render::TextureWriteFlags flags = render::TextureWriteFlag::Normal);

		/**
		 * Records the copy QueueUpload() would queue, together with its barriers, into @p commandBuffer instead. The destination must be at rest.
		 * Must be called on the thread that records @p commandBuffer.
		 */
		B3D_EXPORT void RecordUpload(GpuStagingBuffer&& source, const TShared<render::GpuBuffer>& destination, u32 destinationOffset, u32 length, render::GpuCommandBuffer& commandBuffer);

		/** @copydoc RecordUpload(GpuStagingBuffer&&, const TShared<render::GpuBuffer>&, u32, u32, render::GpuCommandBuffer&) */
		B3D_EXPORT void RecordUpload(GpuStagingBuffer&& source, const TShared<render::Texture>& destination, u32 mipLevel, u32 arrayLayer, render::GpuCommandBuffer& commandBuffer);

		/**
		 * Reads @p length bytes of @p source at @p offset, after the transfers queued to it. The read is submitted at once. The operation
		 * completes on the submit thread once the GPU has executed the copy, with null if the read couldn't be performed. Thread safe.
		 */
		B3D_EXPORT TAsyncOp<TShared<MemoryDataStream>> QueueRead(const TShared<render::GpuBuffer>& source, u32 offset, u32 length);

		/**
		 * Reads one subresource of @p source, after the transfers queued to it. The returned pixel data is in the texture's supported format,
		 * laid out as returned by render::Texture::GetStagingBufferPitchForSubresource(). Otherwise the same as
		 * QueueRead(const TShared<render::GpuBuffer>&, u32, u32). Thread safe.
		 */
		B3D_EXPORT TAsyncOp<TShared<PixelData>> QueueRead(const TShared<render::Texture>& source, u32 mipLevel, u32 arrayLayer);

		/**
		 * Moves @p resource to new memory. @p oldResourceHolder is a buffer of the same description created at the new memory. The two
		 * exchange native resources, so @p resource gets the new memory and @p oldResourceHolder the old one. The queue keeps the old native
		 * resource until the queued copy of its contents into the new memory has been recorded. The copy runs after the transfers queued to
		 * the old native resource.
		 *
		 * Call this on the render thread after queuing all recorded commands that use @p resource. Do not record or submit commands
		 * that use it while this method runs. Previously queued GPU work may still be executing.
		 *
		 * Returns false without exchanging resources if either has a relocation lock or the source has unsubmitted references.
		 */
		B3D_EXPORT bool TryQueueRelocation(const TShared<render::GpuBuffer>& resource, const TShared<render::GpuBuffer>& oldResourceHolder);

		/** Texture equivalent of TryQueueRelocation(const TShared<render::GpuBuffer>&, const TShared<render::GpuBuffer>&). Copies every subresource. */
		B3D_EXPORT bool TryQueueRelocation(const TShared<render::Texture>& resource, const TShared<render::Texture>& oldResourceHolder);

		/**
		 * Gives @p resource a new native buffer and drops the uploads queued to the old one. Returns false if @p resource has a relocation lock, if a read or a
		 * relocation is queued to the old one, or if uploads are queued to it and a recorded command buffer that isn't submitted yet uses it.
		 * Returns true if the buffer was recreated. Thread safe.
		 */
		B3D_EXPORT bool TryRecreateNativeResource(render::GpuBuffer& resource);

		/** Texture equivalent of TryRecreateNativeResource(render::GpuBuffer&). Thread safe. */
		B3D_EXPORT bool TryRecreateNativeResource(render::Texture& resource);

		/** Submits the transfers queued to the current native resource of @p destination, without waiting for them. Thread safe. */
		B3D_EXPORT void SubmitQueuedTransfers(const render::GpuBuffer& destination);

		/** @copydoc SubmitQueuedTransfers(const render::GpuBuffer&) */
		B3D_EXPORT void SubmitQueuedTransfers(const render::Texture& destination);

		/** Submits every queued transfer, without waiting for them, and starts a new staging epoch. Called by GpuDevice::EndFrame(). */
		B3D_EXPORT void SubmitAllQueuedTransfers();

		/** @name Internal
		 *  @{
		 */

		/**
		 * Copies @p length bytes of @p source at @p offset into @p destination, a buffer created by CreateStagingReadBuffer(), after the
		 * transfers queued to @p source, and blocks until the copy has executed. Thread safe.
		 */
		B3D_EXPORT void CopyToStagingAndWait(const TShared<render::GpuBuffer>& source, u32 offset, u32 length, const GpuStagingBuffer& destination);

		/** Texture equivalent of CopyToStagingAndWait(), for one subresource. Thread safe. */
		B3D_EXPORT void CopyToStagingAndWait(const TShared<render::Texture>& source, u32 mipLevel, u32 arrayLayer, const GpuStagingBuffer& destination);

		/**
		 * Makes the writes of the GPU to @p source, and of the transfers queued to it, visible to the CPU, and blocks until they are. Used before
		 * reading a resource the CPU maps. Thread safe.
		 */
		B3D_EXPORT void WaitUntilHostReadable(const TShared<render::GpuBuffer>& source);

		/** Texture equivalent of WaitUntilHostReadable(), for one subresource. Thread safe. */
		B3D_EXPORT void WaitUntilHostReadable(const TShared<render::Texture>& source, u32 mipLevel, u32 arrayLayer);

		/**
		 * Takes the transfers queued to the resources that @p commandBuffer uses into a new batch, and returns the number of the batch to
		 * submit before the command buffer. That is an earlier batch if the transfers were already taken into one that isn't recorded yet.
		 * Returns 0 if there is nothing to submit. Thread safe.
		 */
		B3D_EXPORT u64 TakeQueuedTransfers(const render::GpuCommandBuffer& commandBuffer);

		/** Same as TakeQueuedTransfers(), but takes every queued transfer. Thread safe. */
		B3D_EXPORT u64 TakeAllQueuedTransfers();

		/**
		 * Records every batch up to and including @p lastBatch that isn't recorded yet, in order, into a command buffer of the submit thread's
		 * graphics pool, which is ended and queued for submission. 
		 * 
		 * Submit thread only.
		 */
		B3D_EXPORT RecordedTransfers RecordTakenTransfers(u64 lastBatch);

		/** Fence each transfer submission signals with the number of the last batch it recorded. */
		const TShared<GpuTimelineFence>& GetBatchFence() const { return mBatchFence; }

		/** Returns true while transfers to bindless resources are queued, or taken into a batch that isn't recorded yet. Thread safe. */
		bool HasBindlessTransfers() const { return mBindlessTransferListCount.load(std::memory_order_relaxed) > 0; }

		/** @} */

	private:
		friend class GpuStagingBuffer;
		friend class GpuMemoryDefragmenter;

		/** Identifies the native resource of a buffer or texture, and its contents, when a background copy starts. */
		struct RelocationVersion
		{
			u32 ChangeStamp = 0;
			u32 WriteVersion = 0;

			bool operator==(const RelocationVersion& other) const { return ChangeStamp == other.ChangeStamp && WriteVersion == other.WriteVersion; }
			bool operator!=(const RelocationVersion& other) const { return !(*this == other); }
		};

		/** Completion tracker of the staging allocators. Its markers are staging epochs. */
		class EpochTracker final : public IGpuCompletionTracker
		{
		public:
			explicit EpochTracker(const GpuTransferQueue& queue) : mQueue(queue) {}

			u64 GetCurrentMarker() const override { return mQueue.mCurrentEpoch.load(std::memory_order_acquire); }
			bool IsMarkerComplete(u64 marker) const override { return marker < mQueue.mFirstIncompleteEpoch.load(std::memory_order_acquire); }

		private:
			const GpuTransferQueue& mQueue;
		};

		/** Kind of a queued transfer. */
		enum class QueuedTransferType
		{
			Upload, /**< Copies a staging buffer into the resource. */
			CopyToStaging, /**< Copies the resource into a staging buffer. */
			MakeHostReadable, /**< Makes the GPU's writes to the resource visible to the CPU, which reads it through a mapping. */
			Relocation /**< Copies the old native resource of a moved resource into its new one. */
		};

		/** Kind of native resource a transfer list is for. */
		enum class TransferResourceType
		{
			Buffer,
			Image
		};

		/** Data the transfers to one native resource need, captured from its proxy. */
		struct TransferResourceInformation
		{
			IGpuResource* Resource = nullptr; /**< Pinned while its transfer list exists. */
			TransferResourceType Type = TransferResourceType::Buffer;
			render::GpuAccessState RestingState; /**< Resting state on the queue type the transfers are recorded for. */
			bool IsBindless = false; /**< True if command buffers may use the resource without tracking it, see HasBindlessTransfers(). */

			// Buffers only
			u32 BufferSize = 0; /**< Size in bytes, for relocations. */

			// Images only
			GpuTextureAspectFlags Aspects; /**< Aspects of the format, for barriers. */
			GpuImageCopyInformation ImageCopyInformation; /**< Description of mip level 0 and array layer 0 (extent, format, type, samples), for relocations. */
			u32 MipCount = 1; /**< Number of mip levels, for relocations. */
		};

		/** Result state of a read queued by QueueRead(). */
		struct AsyncRead
		{
			GpuStagingBuffer Staging; /**< Staging buffer the read copies into. */
			TAsyncOp<TShared<MemoryDataStream>> BufferOperation; /**< Operation of a buffer read. */
			TAsyncOp<TShared<PixelData>> TextureOperation; /**< Operation of a texture read. */
			TShared<PixelData> TexturePixelData; /**< Layout of a texture read's staging data, and its result. Null for a buffer read. */
			u32 Length = 0; /**< Bytes a buffer read copies out. */

			/**
			 * Completes the operation with the contents of the staging buffer, or with null if @p isExecuted is false, then releases the staging
			 * buffer.
			 */
			void Complete(bool isExecuted);
		};

		/**
		 * Transfer queued to a native resource. Its resources are pinned while it is queued. The resource the transfer list is for is the
		 * destination of an upload or a relocation, and the source of the other types. Transfers queued before a relocation keep the old
		 * native resource.
		 */
		struct QueuedTransfer
		{
			QueuedTransferType Type = QueuedTransferType::Upload;
			IGpuResource* Source = nullptr; /**< Resource the transfer reads. A staging buffer for an upload. */
			IGpuResource* Destination = nullptr; /**< Resource the transfer writes. A staging buffer for CopyToStaging, null for MakeHostReadable. */

			u64 Epoch = 0; /**< Staging epoch of an upload's source. */
			bool IsNoOverwrite = false; /**< True if the caller of an upload guarantees that no GPU work uses the memory it writes. */
			u32 Offset = 0; /**< Byte offset in the buffer the transfer list is for. */
			u32 Length = 0; /**< Bytes copied to or from that buffer. Unused by relocations, which copy all of it. */

			/** Subresource of an image transfer, and for uploads and copies to staging, the layout of its data in the staging buffer. */
			GpuImageCopyInformation ImageCopy;
			render::GpuAccessState StagingRestingState; /**< Resting state of the staging buffer of CopyToStaging. */

			// Qualified, because a member named like the type would change the meaning of an unqualified AsyncRead in this struct
			TShared<GpuTransferQueue::AsyncRead> AsyncRead; /**< Read queued by QueueRead(). Null for other transfers. */
		};

		/** Transfers queued to one native resource, in queue order. */
		struct TransferList
		{
			TransferResourceInformation Information;
			TInlineArray<QueuedTransfer, 1> Transfers;
		};

		/** Transfer lists taken by one TakeQueuedTransfers() or TakeAllQueuedTransfers() call. */
		struct TransferBatch
		{
			u64 Number = 0;
			TArray<TransferList> TransferLists;
		};

		/**
		 * Staging buffers created since the previous epoch ended. An epoch is complete once it ended and the copies of all its staging buffers
		 * executed, or the buffers were released, and all earlier epochs are complete.
		 */
		struct StagingEpoch
		{
			u32 UnreleasedBufferCount = 0; /**< Staging buffers that are neither released nor known to be executed. */
			u64 StagingByteCount = 0; /**< Bytes of staging buffers created in the epoch. */

			/** Pinned native upload staging buffers whose copies are recorded. Each is unpinned once no command buffer references it any more. */
			TArray<IGpuResource*> RecordedUploadBuffers;
		};

		/** Transfers dropped before they were recorded. Completes their reads with null once destroyed, outside of the mutex. */
		struct DroppedTransfers
		{
			TArray<TShared<AsyncRead>> Reads;

			DroppedTransfers() = default;
			DroppedTransfers(const DroppedTransfers&) = delete;
			DroppedTransfers& operator=(const DroppedTransfers&) = delete;
			~DroppedTransfers();
		};

		/** Creates a staging buffer described by @p createInformation in the current epoch. Thread safe. */
		GpuStagingBuffer CreateStagingBuffer(const GpuBufferCreateInformation& createInformation);

		/**
		 * Appends @p upload, a copy from @p source into the resource @p information describes, to the resource's transfer list. Drops the
		 * queued uploads it fully covers that come after the last transfer that isn't an upload. @p source no longer owns its staging memory
		 * afterwards, but keeps its proxy for the caller to release outside of the mutex. Caller holds the mutex.
		 */
		void AppendUpload(const TransferResourceInformation& information, GpuStagingBuffer& source, QueuedTransfer&& upload, DroppedTransfers& droppedTransfers);

		/**
		 * Appends @p read, a CopyToStaging or MakeHostReadable transfer, to the transfer list of the current native resource of @p resource,
		 * and takes the list into a new batch. Returns the batch number, or 0 if @p resource has no native resource. Thread safe.
		 */
		template<class ProxyType>
		u64 AppendReadAndTake(const ProxyType& resource, QueuedTransfer&& read);

		/**
		 * Starts a background move of @p source whose GPU read ends at @p completion. Captures @p outVersion for TryRelocate().
		 * Returns false if the buffer is locked or has pending work that would invalidate the copy.
		 */
		bool TryBeginRelocation(render::GpuBuffer& source, const GpuTimelineFenceAndValue& completion, RelocationVersion& outVersion);

		/**
		 * Captures @p outVersion of @p source, a texture the CPU can't map, for TryRelocate(). Unlike a buffer, the texture isn't marked as moving,
		 * so an abandoned move needs no cleanup. Returns false if the texture is locked or has pending work that would invalidate the copy.
		 */
		bool TryBeginRelocation(render::Texture& source, RelocationVersion& outVersion);

		/**
		 * Exchanges the native buffers of @p source and its completed copy @p target. Returns false if @p source no longer
		 * matches @p version, the move was cancelled, or a lock, queued transfer or unsubmitted reference prevents the move.
		 * Ends the background move either way.
		 */
		bool TryRelocate(render::GpuBuffer& source, render::GpuBuffer& target, const RelocationVersion& version);

		/** Texture equivalent of TryRelocate(render::GpuBuffer&, render::GpuBuffer&, const RelocationVersion&). */
		bool TryRelocate(render::Texture& source, render::Texture& target, const RelocationVersion& version);

		/**
		 * Retrieves the current version of @p source. Returns false if a lock, a queued transfer or an unsubmitted reference prevents @p source
		 * from moving, or if it has no native resource. Caller holds the mutex and the device's relocation mutex.
		 */
		template<class ProxyType>
		static bool TryGetRelocationVersion(const ProxyType& source, RelocationVersion& outVersion);

		/** Exchanges the native resources and queues the copy. */
		template<class ProxyType>
		bool TryQueueRelocation(ProxyType& resource, ProxyType& oldResourceHolder);

		/**
		 * Appends a copy of @p oldResource into the resource @p information describes, its new native resource after a relocation, and moves
		 * the transfer list of @p oldResource to the new one. Caller holds the mutex.
		 */
		void AppendRelocation(IGpuResource& oldResource, const TransferResourceInformation& information);

		/** Shared part of both public RecordUpload() overloads. Consumes @p source. */
		B3D_EXPORT void RecordUpload(GpuStagingBuffer& source, const TransferResourceInformation& information, QueuedTransfer&& upload, render::GpuCommandBuffer& commandBuffer);

		/** Queues the submission of the batches up to and including @p batch, and blocks until they have executed. Does nothing if @p batch is 0. */
		void SubmitAndWait(u64 batch);

		/** Shared part of both public SubmitQueuedTransfers() overloads. */
		B3D_EXPORT void SubmitQueuedTransfers(IGpuResource* resource);

		/** Returns the transfer list of the resource @p information describes, adding one if there is none. Caller holds the mutex. */
		TransferList& FindOrAddTransferList(const TransferResourceInformation& information);

		/**
		 * Takes the transfer lists of @p resources into a new batch. Returns the batch number. If there was nothing to take, returns the number
		 * of the last batch that isn't recorded yet, since it may hold transfers to @p resources, or 0 if every batch is recorded. Caller holds
		 * the mutex.
		 */
		u64 TakeTransferLists(TArrayView<IGpuResource* const> resources);

		/** Releases the resources of @p transfer, which will never be recorded. Caller holds the mutex. */
		void DropTransfer(QueuedTransfer& transfer, DroppedTransfers& droppedTransfers);

		/**
		 * Drops every transfer of @p transferList, dequeues them from its resource and releases its pin. The caller removes the list.
		 * Caller holds the mutex.
		 */
		void DropTransferList(TransferList& transferList, DroppedTransfers& droppedTransfers);

		/** Shared part of both TryRecreateNativeResource() overloads. Caller holds the mutex. */
		bool TryDropTransferListForRecreate(IGpuResource* resource, DroppedTransfers& droppedTransfers);

		/** Keeps @p source, a pinned upload staging buffer, in the recorded staging buffers of its epoch. Caller holds the mutex. */
		void RetainRecordedStagingBuffer(IGpuResource& source, u64 epoch);

		/** Records that a staging buffer of @p epoch was released, so the epoch no longer waits for it. Thread safe. */
		void NotifyStagingBufferReleased(u64 epoch);

		/** Ends the current staging epoch and reuses the staging memory of complete epochs. Thread safe. */
		void EndEpoch();

		/** Returns the epoch @p epoch, which must not be complete. Caller holds the mutex. */
		StagingEpoch& GetEpoch(u64 epoch);

		/**
		 * Records @p transfer, queued to the resource @p information describes, into @p commandBuffer, together with barriers that take its
		 * resources from their resting states and return them there.
		 */
		static void RecordTransfer(render::GpuCommandBuffer& commandBuffer, const TransferResourceInformation& information, const QueuedTransfer& transfer);

		/**
		 * Records a copy of all contents of @p source into the resource @p destinationInformation describes, which must have the same type and
		 * description. Issue the barriers separately.
		 */
		static void RecordRelocationCopy(render::GpuCommandBuffer& commandBuffer, IGpuResource& source, const TransferResourceInformation& destinationInformation);

		/** Captures the data the transfers to @p buffer need, for transfers recorded on a queue of @p queueType. */
		static TransferResourceInformation GetTransferResourceInformation(const render::GpuBuffer& buffer, GpuQueueType queueType);

		/** Captures the data the transfers to @p texture need, for transfers recorded on a queue of @p queueType. */
		static TransferResourceInformation GetTransferResourceInformation(const render::Texture& texture, GpuQueueType queueType);

		GpuDevice& mDevice;
		EpochTracker mEpochTracker;
		mutable Mutex mMutex;

		UnorderedMap<IGpuResource*, TransferList> mTransferListsByResource;

		/** Number of transfer lists of bindless resources, in mTransferListsByResource and in batches that aren't recorded yet. */
		std::atomic<u32> mBindlessTransferListCount = 0;

		/** Batches taken but not recorded yet, in number order. */
		Deque<TransferBatch> mTakenBatches;
		u64 mLastTakenBatch = 0; /**< Number of the last batch taken. Numbers start at 1. */
		u64 mLastRecordedBatch = 0; /**< Number of the last batch recorded. */
		TShared<GpuTimelineFence> mBatchFence; /**< See GetBatchFence(). */

		/** Thread-safe staging allocators per memory type. Null for memory types the backend has no scratch allocator for. */
		UnorderedMap<GpuMemoryType, TUnique<IGpuAllocator>> mStagingAllocators;

		/** Epochs from mFirstIncompleteEpoch to mCurrentEpoch, the last one being the current epoch. */
		Deque<StagingEpoch> mEpochs;
		std::atomic<u64> mFirstIncompleteEpoch = 0;
		std::atomic<u64> mCurrentEpoch = 0;
	};

	/** @} */
} // namespace b3d
