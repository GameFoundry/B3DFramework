//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/B3DGpuBindlessHeap.h"
#include "GpuBackend/B3DGpuPageTable.h"
#include "CoreObject/B3DCoreObject.h"
#include "CoreObject/B3DRenderProxy.h"

namespace b3d
{
	class GpuQueue;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**	Determines in what way will a GpuBuffer be used in. */
	enum class GpuBufferType
	{
		/**
		 * Contains mesh vertices and associated properties. Shaders can also read it as ByteAddressBuffer, so its size is padded to a multiple
		 * of 4 bytes.
		 */
		Vertex,

		/**
		 * Contains mesh indices that determine which vertices form a triangle. Shaders can also read it as ByteAddressBuffer, so its size is
		 * padded to a multiple of 4 bytes.
		 */
		Index,

		Uniform, /**< Contains GPU program parameters. */
		SimpleStorage, /**< Contains arbitrary data, formatted as an array of primitive types using one of the supported buffer formats. */
		StructuredStorage, /**< Contains arbitrary data, formatted as an array of structures. Structure layout is up to the user. */
		StagingWrite, /**< Special type of CPU writeable buffer type used only as a source of copy operations. Always mapped, may or map not be CPU-cached. */
		StagingRead /**< Special type of CPU readable buffer type used only as a destination of copy operations. Ignores the memory type and is always mapped, CPU-cached. */
	};

	/**
	 * Memory a GpuBuffer is placed in. Every buffer can be written and read by the CPU through GpuBufferUtility, whatever its memory. The
	 * device picks the native memory for each type, so callers never need to check for unified memory or Resizable BAR.
	 */
	enum class GpuBufferMemory
	{
		/**
		 * Memory the GPU accesses fastest. Supports every usage. The CPU writes and reads the contents through GpuBufferUtility, which
		 * accesses the memory directly where the device maps it at no cost to the GPU (Resizable BAR, unified memory), and goes through
		 * staging buffers otherwise. render::GpuBuffer::Map() succeeds only where the device mapped the buffer, and CPU reads through it are
		 * slow where the mapping is write-combined. Buffers the GPU writes are never mapped, except on devices that map every buffer. GPU
		 * memory defragmentation may move the buffer. Use case: vertex and index buffers, static data, data the GPU writes.
		 */
		Device,

		/**
		 * Mapped write-combined memory, so render::GpuBuffer::Map() always succeeds. GPU memory where the GPU reads it at full speed,
		 * otherwise system memory, which a discrete GPU reads over PCI Express. CPU reads are slow. With GpuBufferFlag::GpuWrite, shaders
		 * write the same memory. It can't be transient. GPU memory defragmentation doesn't move it. Use case: data the CPU rewrites often
		 * (e.g. every frame), and reads rarely (e.g. once after each write).
		 */
		Mapped,

		/**
		 * Mapped memory the CPU caches, so render::GpuBuffer::Map() always succeeds and CPU reads are fast. On discrete GPUs this is system
		 * memory, which the GPU reaches over PCI Express, so it suits data the CPU reads rather than data shaders read heavily. On unified
		 * memory it is the same memory the GPU uses. With GpuBufferFlag::GpuWrite, shaders write the same memory. It can't be transient.
		 * GPU memory defragmentation doesn't move it. Use case: data the CPU reads back.
		 */
		MappedCached
	};

	/** Flags that describe how the GPU uses a GpuBuffer. The memory the buffer is placed in is chosen separately, with GpuBufferMemory. */
	enum class GpuBufferFlag
	{
		/** Shaders only read the buffer. */
		None = 0,

		/** Shaders write the buffer, through unordered access. */
		GpuWrite = 1 << 0,

		/**
		 * Makes the buffer readable by shaders through ResourceDescriptorHeap, at the index returned by render::GpuBuffer::GetBindlessIndex().
		 * Only valid for simple and structured storage buffers, and vertex and index buffers. Shaders read vertex and index buffers as
		 * ByteAddressBuffer. The buffer stays at rest: it cannot be aliased or transient, and CPU writes never discard its contents. GPU
		 * writes must return it to rest. Its index stays the same if GPU memory defragmentation moves it. Requires a device that supports
		 * bindless resources.
		 */
		Bindless = 1 << 1,

		/**
		 * Lets acceleration structure builds read the buffer, as the vertices or indices of a geometry, or as the instances of a top level
		 * structure. Only valid for vertex, index and structured storage buffers. Requires a device that supports acceleration structures.
		 */
		AccelerationStructureInput = 1 << 2,

		/**
		 * The buffer is created without memory and only reserves its address range. Memory is committed by page through
		 * GpuDevice::GetPageMappingQueue(), passing render::GpuBuffer::GetPageTable(). Contents of newly committed pages are undefined. Only
		 * valid in GpuBufferMemory::Device memory, with a single suballocation and without initial data. The buffer cannot be transient or hold
		 * acceleration structures. Requires RSC_VIRTUAL_BUFFERS.
		 */
		Virtual = 1 << 3
	};

	using GpuBufferFlags = Flags<GpuBufferFlag>;
	B3D_FLAGS_OPERATORS(GpuBufferFlag);

	/** Descriptor structure used for a GpuBuffer. */
	struct GpuBufferInformation
	{
		GpuBufferInformation()
			: Vertex() // Zero the largest member of the union
		{ }

		/** Describes an array of vertices and their properties. */
		struct VertexBufferInformation
		{
			u32 ElementSize = 0; /**< Size of a single vertex in the buffer, in bytes. */
			u32 Count = 0; /**< Number of vertices the buffer can hold. */
		};

		/** Describes an array of indices that let the renderer know how the vertices connect into triangles. */
		struct IndexBufferInformation
		{
			IndexType Type = IT_32BIT; /**< Index type, determines the size of a single index. */
			u32 Count = 0; /**< Number of indices can buffer can hold. */
		};

		/** Describes a buffer containing parameters used for controlling execution of a GPU program. */
		struct UniformBufferInformation
		{
			u32 Size = 0; /**< Total size of the uniform buffer. */
		};

		/** Describes a buffer used for copying from or to a buffer stores in non-CPU accessible memory. */
		struct StagingBufferInformation
		{
			u32 Size = 0; /**< Total size of the staging buffer, in bytes. */
		};

		/** Describes a buffer containing of array of primitive types using a specific format. */
		struct SimpleStorageBufferInformation
		{
			u32 Count = 0; /**< Number of elements in the buffer. */

			/** Format of each element in the buffer. */
			GpuBufferFormat Format = BF_32X4F;
		};

		/** Describes a buffer containing of array of structures. */
		struct StructuredStorageBufferInformation
		{
			u32 Count = 0; /**< Number of elements in the buffer. */

			/**
			 * Size of each individual element in the buffer, in bytes. Only needed if using non-standard buffer. If using
			 * standard buffers element size is calculated from format and this must be zero.
			 */
			u32 ElementSize = 0;
		};

		union
		{
			VertexBufferInformation Vertex;
			IndexBufferInformation Index;
			UniformBufferInformation Uniform;
			StagingBufferInformation Staging;
			SimpleStorageBufferInformation SimpleStorage;
			StructuredStorageBufferInformation StructuredStorage;
		};

		GpuBufferType Type = GpuBufferType::Vertex; /**< Controls at which parts of the GPU pipeline is the buffer intended to be primarily used in. */
		GpuBufferFlags Flags = GpuBufferFlag::None; /**< How the GPU uses the buffer. */
		GpuBufferMemory Memory = GpuBufferMemory::Device; /**< Memory the buffer is placed in. Staging buffers are always mapped, see GpuBufferType. */

		/**
		 * Number of sub-allocated buffers to create. Internally this will allocate memory for this many buffers, which can be bound by providing a dynamic offset when
		 * binding the buffer on GpuCommandBuffer. Binding buffers this way is more efficient than creating separate GpuBuffer for each entry.
		 */
		u32 SuballocationCount = 1;
	};

	/** Descriptor structure used for initialization of a GpuBuffer. */
	struct GpuBufferCreateInformation : GpuBufferInformation
	{
		GpuBufferCreateInformation() = default;
		GpuBufferCreateInformation(const GpuBufferInformation& other)
			:GpuBufferInformation(other)
		{ }

		/**
		 * Builds a structure that can be used for creating a GpuBuffer containing vertex information.
		 *
		 * @param elementSize	Size of a single vertex in the buffer.
		 * @param elementCount	Number of vertices in the buffer.
		 * @param flags			How the GPU uses the buffer.
		 * @param memory		Memory the buffer is placed in.
		 * @return				Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateVertex(u32 elementSize, u32 elementCount, GpuBufferFlags flags = GpuBufferFlag::None,
			GpuBufferMemory memory = GpuBufferMemory::Device)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::Vertex;
			output.Flags = flags;
			output.Memory = memory;
			output.Vertex.ElementSize = elementSize;
			output.Vertex.Count = elementCount;

			return output;
		}

		/**
		 * Builds a structure that can be used for creating a GpuBuffer containing triangle indices.
		 *
		 * @param indexType		Type of index contained in the buffer.
		 * @param indexCount	Number of indices in the buffer.
		 * @param flags			How the GPU uses the buffer.
		 * @param memory		Memory the buffer is placed in.
		 * @return				Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateIndex(IndexType indexType, u32 indexCount, GpuBufferFlags flags = GpuBufferFlag::None,
			GpuBufferMemory memory = GpuBufferMemory::Device)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::Index;
			output.Flags = flags;
			output.Memory = memory;
			output.Index.Type = indexType;
			output.Index.Count = indexCount;

			return output;
		}

		/**
		 * Builds a structure that can be used for creating a GpuBuffer containing uniform parameters.
		 *
		 * @param size					Size of the uniform buffer.
		 * @param memory				Memory the buffer is placed in.
		 * @param suballocationCount	Number of buffers of requested size to create. In case you need multiple buffers of the same size this is more efficient
		 *								than creating a separate GpuBuffer for each. Sub-allocated buffers can be bound for rendering by using the dynamic
		 *								offset functionality provided on GpuCommandBuffer.
		 * @return						Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateUniform(u32 size, GpuBufferMemory memory = GpuBufferMemory::Mapped, u32 suballocationCount = 1)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::Uniform;
			output.Memory = memory;
			output.SuballocationCount = suballocationCount;
			output.Uniform.Size = size;

			return output;
		}

		/**
		 * Builds a structure that can be used for creating a GpuBuffer that may be bound for arbitrary reads or writes, containing simple (primitive) elements.
		 *
		 * @param format		Format of elements in the buffer.
		 * @param elementCount	Number of elements in the buffer.
		 * @param flags			How the GPU uses the buffer.
		 * @param memory		Memory the buffer is placed in.
		 * @return				Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateSimpleStorage(GpuBufferFormat format, u32 elementCount, GpuBufferFlags flags = GpuBufferFlag::None,
			GpuBufferMemory memory = GpuBufferMemory::Device)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::SimpleStorage;
			output.Flags = flags;
			output.Memory = memory;
			output.SimpleStorage.Format = format;
			output.SimpleStorage.Count = elementCount;

			return output;
		}

		/**
		 * Builds a structure that can be used for creating a GpuBuffer that may be bound for arbitrary reads or writes, containing arbitrary data.
		 *
		 * @param elementSize	Size of a single element in the buffer.
		 * @param elementCount	Number of elements in the buffer.
		 * @param flags			How the GPU uses the buffer.
		 * @param memory		Memory the buffer is placed in.
		 * @return				Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateStructuredStorage(u32 elementSize, u32 elementCount, GpuBufferFlags flags = GpuBufferFlag::None,
			GpuBufferMemory memory = GpuBufferMemory::Device)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::StructuredStorage;
			output.Flags = flags;
			output.Memory = memory;
			output.StructuredStorage.ElementSize = elementSize;
			output.StructuredStorage.Count = elementCount;

			return output;
		}

		/**
		 * Builds a structure that can be used for creating a GpuBuffer that can be written to by the CPU and used as a source in copy operations.
		 *
		 * @param size		Size of the buffer.
		 * @return			Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateStagingWrite(u32 size)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::StagingWrite;
			output.Staging.Size = size;

			return output;
		}

		/**
		 * Builds a structure that can be used for creating a GpuBuffer that can be read by the CPU and used as a destination in copy operations.
		 *
		 * @param size		Size of the buffer.
		 * @return			Structure that can be used for creating the buffer.
		 */
		static GpuBufferCreateInformation CreateStagingRead(u32 size)
		{
			GpuBufferCreateInformation output;
			output.Type = GpuBufferType::StagingRead;
			output.Staging.Size = size;

			return output;
		}

	};

	/** Options for GPU buffer mapping operations. */
	enum class GpuMapOption
	{
		Read = 1 << 0,      /**< Map for reading (will invalidate before mapping). */
		Write = 1 << 1,     /**< Map for writing (will flush after unmapping). */
		NoOverwrite = 1 << 2, /**< Suppresses validation warnings if the caller writes to a buffer region already bound to a command buffer. Indicates that the caller knows what he is doing. */
		ReadWrite = Read | Write  /**< Map for both reading and writing. */
	};

	using GpuMapOptions = Flags<GpuMapOption>;
	B3D_FLAGS_OPERATORS(GpuMapOption);

	// Forward declaration for TGpuBufferSuballocation::Map return type
	template <bool IsRenderProxy>
	class TGpuBufferMappedScope;

	/** Represents a single sub-allocation within a specific GpuBuffer. Templated to support both main thread and render thread variants. */
	template <bool IsRenderProxy>
	class TGpuBufferSuballocation
	{
	public:
		using GpuBufferType = CoreVariantType<b3d::GpuBuffer, IsRenderProxy>;

		TGpuBufferSuballocation() = default;
		explicit TGpuBufferSuballocation(const TShared<GpuBufferType>& buffer, u32 suballocationOffset = 0)
			: mBuffer(buffer), mSuballocationOffset(suballocationOffset) {}

		/** Gets the underlying GPU buffer. */
		const TShared<GpuBufferType>& GetBuffer() const { return mBuffer; }

		/** Gets the zero-based suballocation index within the buffer. Computed lazily from offset. */
		u32 GetSuballocationIndex() const { return mBuffer ? (mSuballocationOffset / mBuffer->GetSuballocationSize()) : 0; }

		/** Gets the byte offset from the start of the buffer for this suballocation. */
		u32 GetSuballocationOffset() const { return mSuballocationOffset; }

		/**
		 * Gets the size of this suballocation in bytes (aligned).
		 * May be larger than requested size during buffer creation due to alignment requirements.
		 */
		u32 GetSize() const;

		/** Checks if this is a valid suballocation. */
		bool IsValid() const { return mBuffer != nullptr; }

		/** Clears the suballocation, making it invalid. */
		void Reset() { mBuffer = nullptr; }

		/**
		 * Maps this suballocation for CPU access.
		 *
		 * @param options	Map options (typically GpuMapOption::Write).
		 * @return			RAII mapped region that auto-flushes on destruction.
		 */
		TGpuBufferMappedScope<IsRenderProxy> Map(GpuMapOptions options = GpuMapOption::Write) const;

	private:
		TShared<GpuBufferType> mBuffer;
		u32 mSuballocationOffset = 0;
	};

	/**
	 * RAII wrapper returned by GpuBuffer::Map operation. Allows you to access the mapped memory, and automatically flushes the memory on destruction, if needed.
	 * Prevents the mapped buffer from being destructed while the scope is active. The render thread variant also prevents the buffer from moving to other memory and from having its
	 * native resource replaced (see GpuRelocationLock). As a helper can also be constructed back into a TGpuBufferSuballocation referencing the mapped range.
	 * Templated to support both main thread and render thread variants.
	 */
	template <bool IsRenderProxy>
	class TGpuBufferMappedScope
	{
	public:
		using GpuSuballocationType = TGpuBufferSuballocation<IsRenderProxy>;
		using GpuBufferType = typename GpuSuballocationType::GpuBufferType;

		TGpuBufferMappedScope() = default;

		TGpuBufferMappedScope(void* mappedMemory, GpuSuballocationType suballocation, u32 size, GpuMapOptions options, GpuRelocationLock relocationLock = GpuRelocationLock())
			: mMappedMemory(mappedMemory) , mSuballocation(std::move(suballocation)) , mSize(size) , mOptions(options), mRelocationLock(std::move(relocationLock))
		{}

		TGpuBufferMappedScope(TGpuBufferMappedScope&& other) noexcept
			: mMappedMemory(other.mMappedMemory), mSuballocation(std::move(other.mSuballocation)), mSize(other.mSize) , mOptions(other.mOptions), mRelocationLock(std::move(other.mRelocationLock))
		{
			other.mMappedMemory = nullptr;
			other.mSuballocation = GpuSuballocationType();
		}

		TGpuBufferMappedScope& operator=(TGpuBufferMappedScope&& other) noexcept
		{
			if(this != &other)
			{
				Unmap();
				mMappedMemory = std::exchange(other.mMappedMemory, nullptr);
				mSuballocation = std::move(other.mSuballocation);
				mSize = other.mSize;
				mOptions = other.mOptions;
				mRelocationLock = std::move(other.mRelocationLock);
				other.mSuballocation.Reset();
			}
			return *this;
		}

		TGpuBufferMappedScope(const TGpuBufferMappedScope&) = delete;
		TGpuBufferMappedScope& operator=(const TGpuBufferMappedScope&) = delete;

		~TGpuBufferMappedScope() { Unmap(); }

		/** Explicitly releases the mapping. Safe to call multiple times. Flushes if write mapping (render proxy) or marks dirty (main thread). */
		void Unmap();

		void* GetMappedMemory() const { return mMappedMemory; }
		const GpuSuballocationType& GetSuballocation() const { return mSuballocation; }
		const TShared<GpuBufferType>& GetBuffer() const { return mSuballocation.GetBuffer(); }
		bool IsValid() const { return mMappedMemory != nullptr; }
		explicit operator bool() const { return IsValid(); }

		/** Implicit conversion to TGpuBufferSuballocation. */
		operator const GpuSuballocationType&() const { return mSuballocation; }

	private:
		void* mMappedMemory = nullptr;
		GpuSuballocationType mSuballocation;
		u32 mSize = 0;
		GpuMapOptions mOptions;
		GpuRelocationLock mRelocationLock; /**< Keeps mMappedMemory valid. Always empty on the main thread. */
	};

	extern template class TGpuBufferSuballocation<false>;
	extern template class TGpuBufferSuballocation<true>;
	extern template class TGpuBufferMappedScope<false>;
	extern template class TGpuBufferMappedScope<true>;

	using GpuBufferSuballocation = TGpuBufferSuballocation<false>;
	using GpuBufferMappedScope = TGpuBufferMappedScope<false>;

	/** Defines a buffer that can be used for operations on the GPU. */
	class GpuBuffer : public CoreObject
	{
	public:
		virtual ~GpuBuffer() = default;

		/** Returns the total size of this buffer in bytes. */
		u32 GetTotalSize() const { return mTotalSize; }

		/**
		 * In case this buffer is containing multiple sub-allocated buffers, returns the size of one sub-allocation. Note this size might be different than requested
		 * during creation as platform alignment requirements for suballocation must be respected.
		 *
		 * If the buffer doesn't have any suballocated buffers, this is equivalent to GetTotalSize().
		 */
		u32 GetSuballocationSize() const { return mSuballocationSize; }

		/** Returns information describing the buffer. */
		const GpuBufferInformation& GetInformation() const { return mInformation; }

		/** Writes the data into the CPU cached buffer. Data will be synced with the render proxy on the next sync call. */
		B3D_EXPORT void Write(u32 offset, u32 length, const void* source);

		/**
		 * Same as Write(), but takes care of respecting the padding/alignment requirements of the provided type. (e.g. a 3x3 matrix will be padded with 4 bytes in each row).
		 * @p source must contain at least as many bytes as the size provided in @p typeInformation. Returns the total number of written bytes, including the padding.
		 */
		B3D_EXPORT u32 WriteTyped(u32 offset, const GpuDataParameterTypeInformation& typeInformation, const void* source);

		/** Clears the specified area of the cache. Data will be synced with the render proxy on the next sync call. */
		B3D_EXPORT void ZeroOut(u32 offset, u32 length);

		/**
		 * Reads the data from the cached buffer. Note the cached data only includes writes done by the CPU.
		 * It will not account for writes done explicitly on the render thread or on the GPU.
		 */
		B3D_EXPORT void Read(u32 offset, u32 length, void* destination);

		/**
		 * Maps the cache buffer and returns an RAII mapped region that automatically handles flush on destruction.
		 *
		 * @param offset   Offset in bytes from which to map.
		 * @param size     Size of the region to map, in bytes.
		 * @param options  Specifies read/write intent for the mapping.
		 * @return         RAII mapped region containing the mapped memory pointer.
		 */
		GpuBufferMappedScope Map(u32 offset, u32 size, GpuMapOptions options)
		{
			void* mappedMemory = mCache + offset;
			return GpuBufferMappedScope(mappedMemory, GpuBufferSuballocation(std::static_pointer_cast<GpuBuffer>(GetShared()), offset), size, options);
		}

		/**
		 * Maps the entire buffer and returns an RAII mapped region.
		 *
		 * @param options  Specifies read/write intent for the mapping.
		 * @return         RAII mapped region containing the mapped memory pointer.
		 */
		GpuBufferMappedScope Map(GpuMapOptions options)
		{
			return Map(0, mTotalSize, options);
		}

		/** Creates a new buffer. */
		B3D_EXPORT static TShared<GpuBuffer> Create(const GpuBufferCreateInformation& createInformation);

		/** Returns the size of a single element in the buffer, of the provided format, in bytes. */
		B3D_EXPORT static u32 GetFormatSize(GpuBufferFormat format);

		/** Returns the size of a single index buffer element of the specified type, in bytes. */
		static u32 GetIndexSize(IndexType type) { return type == IT_32BIT ? 4 : 2; }

		/** Calculates the size of a buffer described by the provided information, in bytes. */
		B3D_EXPORT static u32 CalculateTotalBufferSize(const GpuBufferInformation& information, const TShared<GpuDevice>& gpuDevice);
		B3D_EXPORT static u32 CalculateTotalBufferSize(const GpuBufferInformation& information, const GpuDevice& gpuDevice);

		/**
		 * Calculates the distance between two buffers, in case the buffer contains sub-allocated buffers. This is guaranteed to be at
		 * least the request size of a single sub-allocated buffer, but may be larger due to alignment requirements.
		 */
		B3D_EXPORT static u32 CalculateSuballocatedBufferSize(const GpuBufferInformation& information, const TShared<GpuDevice>& gpuDevice);
		B3D_EXPORT static u32 CalculateSuballocatedBufferSize(const GpuBufferInformation& information, const GpuDevice& gpuDevice);

	protected:
		struct SyncPacket;
		friend class render::GpuBuffer;
		template <bool IsRenderProxy> friend class TGpuBufferMappedScope;

		B3D_EXPORT GpuBuffer(const GpuBufferCreateInformation& createInformation);

		B3D_EXPORT void Initialize() override;
		B3D_EXPORT void Destroy() override;
		B3D_EXPORT TShared<render::RenderProxy> CreateRenderProxy() const override;
		B3D_EXPORT RenderProxySyncPacket* CreateRenderProxySyncPacket(FrameAllocator& allocator, u32 flags) override;

		GpuBufferInformation mInformation;
		u32 mSuballocationSize = 0;
		u32 mTotalSize = 0;
		u8* mCache = nullptr;
	};

	template <bool IsRenderProxy>
	u32 TGpuBufferSuballocation<IsRenderProxy>::GetSize() const
	{
		return mBuffer ? mBuffer->GetSuballocationSize() : 0;
	}

	template <bool IsRenderProxy>
	TGpuBufferMappedScope<IsRenderProxy> TGpuBufferSuballocation<IsRenderProxy>::Map(GpuMapOptions options) const
	{
		B3D_ASSERT(IsValid());

		return mBuffer->Map(mSuballocationOffset, GetSize(), options);
	}

	template <bool IsRenderProxy>
	void TGpuBufferMappedScope<IsRenderProxy>::Unmap()
	{
		if(mMappedMemory != nullptr && mSuballocation.IsValid())
		{
			if(mOptions.IsSet(GpuMapOption::Write))
			{
				if constexpr(IsRenderProxy)
					mSuballocation.GetBuffer()->Flush(mSuballocation.GetSuballocationOffset(), mSize);
				else
					mSuballocation.GetBuffer()->MarkRenderProxyDataDirty();
			}

			mMappedMemory = nullptr;
		}

		mRelocationLock.Release();
	}
}

namespace b3d::render
{
	class FrameGraph;

	using GpuBufferSuballocation = TGpuBufferSuballocation<true>;
	using GpuBufferMappedScope = TGpuBufferMappedScope<true>;

	/** Defines a buffer that can be used for operations on the GPU. */
	class GpuBuffer : public RenderProxy
	{
	public:
		B3D_EXPORT virtual ~GpuBuffer();

		B3D_EXPORT void Initialize() override;
		B3D_EXPORT void Destroy() override;

		/** Returns information describing the buffer. */
		const GpuBufferInformation& GetInformation() const { return mInformation; }

		/** Assigns an name to the buffer, primarily used for easier debugging. */
		virtual void SetName(const StringView& name) { mName = name; }

		/** Returns the name of the buffer. Primarily used for debugging purposes. */
		const String& GetName() const { return mName; }

		/** Returns true if the buffer has CPU-visible memory. This does not synchronize access with the GPU. */
		bool IsMappable() const { return mMappedMemory != nullptr; }

		/**
		 * Maps the buffer and returns an RAII mapped region that automatically handles flush on destruction.
		 *
		 * Buffers in GpuBufferMemory::Mapped or GpuBufferMemory::MappedCached memory always map. Buffers in GpuBufferMemory::Device memory
		 * map only if IsMappable() returns true.
		 *
		 * While the region is open the buffer can't move to other memory, and writes through GpuBufferUtility can't discard its contents.
		 * Close the region as soon as you are done with it.
		 *
		 * Mapping a buffer in GpuBufferMemory::Device memory may wait for the GPU, see WillMapWait(). You must synchronize access with all
		 * other GPU work, including transfers queued to buffers in other memory.
		 *
		 * CPU reads of write-combined memory (GpuBufferMemory::Device and GpuBufferMemory::Mapped on most devices) are slow.
		 *
		 * In a virtual buffer, pages whose mappings are queued have no memory yet, see GpuPageTable.
		 *
		 * @param offset   Offset in bytes from which to map.
		 * @param size     Size of the region to map, in bytes.
		 * @param options  Specifies read/write intent for the mapping.
		 * @return         RAII mapped region containing the mapped memory pointer, or an empty region if the buffer isn't mapped.
		 */
		GpuBufferMappedScope Map(u32 offset, u32 size, GpuMapOptions options)
		{
			if(!IsMappable())
				return GpuBufferMappedScope();

			// Acquired first, so the memory waited for is the memory that gets mapped
			GpuRelocationLock relocationLock = LockRelocation();
			if(WillMapWait(options))
				WaitUntilMappable(options);

#if B3D_BUILD_TYPE_DEVELOPMENT
			ValidateMap(offset, size, options);
#endif

			if(options.IsSet(GpuMapOption::Read))
				Invalidate(offset, size);

			IGpuResource* const gpuResource = GetGpuResource();
			if(options.IsSet(GpuMapOption::Write) && gpuResource != nullptr)
				gpuResource->NotifyWrittenOutsideCommandBuffers();

			GpuBufferSuballocation suballocation(std::static_pointer_cast<GpuBuffer>(GetShared()), offset);
			return GpuBufferMappedScope(static_cast<u8*>(mMappedMemory) + offset, std::move(suballocation), size, options, std::move(relocationLock));
		}

		/**
		 * Maps the entire buffer and returns an RAII mapped region. See Map(u32, u32, GpuMapOptions).
		 *
		 * @param options  Specifies read/write intent for the mapping.
		 * @return         RAII mapped region containing the mapped memory pointer, or an empty region if the buffer isn't mapped.
		 */
		GpuBufferMappedScope Map(GpuMapOptions options)
		{
			return Map(0, mTotalSize, options);
		}

		/**
		 * Returns true if Map() with @p options would wait for the GPU. Use GpuBufferUtility::Write() to write the buffer without waiting.
		 *
		 * Only buffers in GpuBufferMemory::Device memory wait. Any access waits for transfers queued to the buffer and for GPU work that
		 * writes it. A write also waits for a background defragmentation copy to finish reading it, and cancels the move.
		 * GpuMapOption::NoOverwrite doesn't prevent the wait, as the GPU may be writing the whole buffer.
		 */
		B3D_EXPORT bool WillMapWait(GpuMapOptions options) const;

		/**
		 * Writes the data of the specified length into the buffer at the provided offset. @p source must contain at least @p length bytes.
		 *
		 * The buffer must be mappable: 
		 *  - Guaranteed mappable if memory is GpuBufferMemory::Mapped or GpuBufferMemory::MappedCached. Non-sequential writes of GpuBufferMemory::Mapped are likely slow and not recommended.
		 *  - With GpuBufferMemory::Device, check IsMappable() before writing.
		 *
		 * After all writes are finished make sure to call Flush() to make the writes visible to the GPU.
		 */
		B3D_EXPORT void Write(u32 offset, u32 length, const void* source);

		/**
		 * Writes the data into the buffer at the provided offset. Takes care of respecting the padding/alignment requirements of the provided type. (e.g. a 3x3 matrix will be padded with 4 bytes in each row).
		 * @p source must contain at least as many bytes as the size provided in @p typeInformation. Returns the total number of written bytes, including the padding.
		 *
		 * The buffer must be mappable: 
		 *  - Guaranteed mappable if memory is GpuBufferMemory::Mapped or GpuBufferMemory::MappedCached. Non-sequential writes of GpuBufferMemory::Mapped are likely slow and not recommended.
		 *  - With GpuBufferMemory::Device, check IsMappable() before writing.
		 *
		 * After all writes are finished make sure to call Flush() to make the writes visible to the GPU.
		 */
		B3D_EXPORT u32 WriteTyped(u32 offset, const GpuDataParameterTypeInformation& typeInformation, const void* source);

		/**
		 * Clears the specified area of the buffer.
		 *
		 * The buffer must be mappable: 
		 *  - Guaranteed mappable if memory is GpuBufferMemory::Mapped or GpuBufferMemory::MappedCached.  Non-sequential writes of GpuBufferMemory::Mapped are likely slow and not recommended.
		 *  - With GpuBufferMemory::Device, check IsMappable() before writing.
		 *
		 * After all writes are finished make sure to call Flush() to make the writes visible to the GPU.
		 */
		B3D_EXPORT void ZeroOut(u32 offset, u32 length);

		/**
		 * Reads the data from the buffer at the provided offset. 
		 *
		 * The buffer must be mappable: 
		 *  - Guaranteed mappable if memory is GpuBufferMemory::Mapped or GpuBufferMemory::MappedCached. Reads of GpuBufferMemory::Mapped are likely very slow and not recommended.
		 *  - With GpuBufferMemory::Device, check IsMappable() before reading.
		 *
		 * If GPU wrote to this buffer you must ensure to issue an execution barrier which ensures all GPU units finish writing to the buffer, a GPU memory barrier that makes sure it flushes it caches into memory, and then finally call
		 * Invalidate(), which forces CPU to fetch the data from the memory rather than its caches. All of this must be done before reading the data.
		 */
		B3D_EXPORT void Read(u32 offset, u32 length, void* destination);

		/** Returns the total size of this buffer in bytes. */
		u32 GetTotalSize() const { return mTotalSize; }

		/**
		 * In case this buffer is containing multiple sub-allocated buffers, returns the size of one sub-allocation. Note this size might be different than requested
		 * during creation as platform alignment requirements for suballocation must be respected.
		 *
		 * If the buffer doesn't have any suballocated buffers, this is equivalent to GetTotalSize().
		 */
		u32 GetSuballocationSize() const { return mSuballocationSize; }

		/**
		 * Flushes CPU writes to make them visible to the GPU.
		 * Only relevant for non-coherent memory.
		 *
		 * @param offset  Offset from buffer start, in bytes.
		 * @param size    Size of region to flush, in bytes.
		 */
		virtual void Flush(u32 offset, u32 size) {}

		/**
		 * Invalidates GPU writes to make them visible to the CPU.
		 * Only relevant for non-coherent memory.
		 *
		 * @param offset  Offset from buffer start, in bytes.
		 * @param size    Size of region to invalidate, in bytes.
		 */
		virtual void Invalidate(u32 offset, u32 size) {}

		/** Gets the GPU device the buffer is created on. */
		GpuDevice& GetDevice() const { return static_cast<GpuDevice&>(mDevice); }

		/**
		 * Returns if the buffer is currently being used on the GPU, and if so on which queues is it scheduled. Allows the caller so synchronize command buffer
		 * execution after buffer is done being used.
		 */
		virtual GpuQueueMask GetUseMask(GpuAccessFlags accessFlags = GpuAccessFlag::Read | GpuAccessFlag::Write) = 0;

		/**
		 * Number of command buffers referencing this buffer, from recording until they finish executing or are discarded. Those not yet
		 * queued for submission number GetBoundCount() - GetUseCount().
		 */
		virtual u32 GetBoundCount() const = 0;

		/** Number of command buffers referencing this buffer that are queued for submission or executing on the GPU. */
		virtual u32 GetUseCount() const = 0;

		/** Returns the resource that tracks the GPU use of the buffer, or null if the backend tracks none. */
		virtual IGpuResource* GetGpuResource() const { return nullptr; }

		/** Returns the page table of a virtual buffer (see GpuBufferFlag::Virtual), or null if the buffer isn't virtual or initialized. */
		GpuPageTable* GetPageTable() const { return mPageTable.get(); }

		/**
		 * Returns true if the buffer is fixed to the memory it was created at. Such a buffer never recreates its native resource or moves
		 * to other memory.
		 */
		bool HasFixedLocation() const { return !mRequestedAllocation.IsPending(); }

		/** Returns true if the buffer shares its memory with other resources over time. See GpuObjectCreateFlag::Aliased. */
		bool IsAliased() const { return mIsAliased; }

		/** Prevents relocation and native resource replacement while the returned lock is held. See GpuRelocationLock. */
		[[nodiscard]] GpuRelocationLock LockRelocation() { return GpuRelocationLock(GetDevice(), GetShared(), mRelocationLockCount); }

		/** Returns true while at least one relocation lock is held. */
		bool IsRelocationLocked() const { return mRelocationLockCount.load() != 0; }

		/** Returns true while a background move is pending. A write through Map() may have to wait for the copy to finish. */
		bool IsBeingDefragmented() const { return mDefragmentation.load() != nullptr; }

		/**
		 * Returns the index of the buffer's default view in the bindless resource heap, or kGpuBindlessInvalidIndex if the buffer wasn't
		 * created with GpuBufferFlag::Bindless or isn't initialized. Structured buffers are viewed as structured, simple storage buffers
		 * as typed with their own format, and vertex and index buffers as raw. The index is valid until the buffer is destroyed.
		 */
		u32 GetBindlessIndex() const { return mBindlessSlots.GetDefaultIndex(); }

		/**
		 * Returns the bindless resource heap index of a view of the buffer, allocating it on first request. Returns
		 * kGpuBindlessInvalidIndex if the buffer isn't bindless, can't be viewed this way, or the heap is full.
		 *
		 * @param	viewType	How the view interprets the buffer contents. Only structured storage, vertex and index buffers can be
		 *						viewed as raw, and vertex and index buffers have no other view.
		 * @param	format		Element format of a typed view of a simple storage buffer, or BF_UNKNOWN for the buffer's own format.
		 *						Must be BF_UNKNOWN for other views.
		 *
		 * @note	Render thread only.
		 */
		B3D_EXPORT u32 GetOrCreateBindlessIndex(GpuBufferViewType viewType, GpuBufferFormat format = BF_UNKNOWN);

		/**
		 * @name Internal
		 * @{
		 */

		/**
		 * Moves the buffer to @p allocation. An initialized buffer recreates its native resource there and loses its contents, and
		 * views of the old native resource are no longer valid. The old native resource is released once the GPU finishes using it.
		 * An uninitialized buffer is created there once initialized. The buffer must have no relocation locks.
		 *
		 * @param	allocation	Memory to create the native resource at. Rules match GpuDevice::CreateGpuBuffer(const GpuBufferCreateInformation&,
		 *						const GpuAllocation&, GpuObjectCreateFlags), except that the memory requirements are not checked.
		 * @param	flags		GpuObjectCreateFlag::Aliased if the memory is shared with other resources over time. Other flags are ignored.
		 */
		B3D_EXPORT void SetAllocation(const GpuAllocation& allocation, GpuObjectCreateFlags flags);

		/**
		 * Returns a number that changes whenever native descriptors created from the buffer go out of date, which is when its native
		 * resource is created or replaced. A descriptor is current for as long as the number equals the one read when the descriptor was
		 * resolved.
		 */
		u32 GetChangeStamp() const { return mChangeStamp; }

		/**
		 * Registers the buffer as resource @p resourceIndex of a frame graph, or unregisters it if @p resourceIndex is ~0u. The buffer is
		 * a resource of at most one frame graph. See FrameGraph.
		 */
		void SetFrameGraphResourceIndex(u32 resourceIndex) { mFrameGraphResourceIndex = resourceIndex; }

		/** Returns the index of the buffer among the resources of its frame graph, or ~0u if it is a resource of none. */
		u32 GetFrameGraphResourceIndex() const { return mFrameGraphResourceIndex; }

#if B3D_BUILD_TYPE_DEVELOPMENT
		/**
		 * Marks the buffer as unplaced: a transient resource allocator returned it without memory for its next use. Accessing a marked buffer
		 * on the GPU is invalid. Development builds only.
		 */
		void SetUnplaced(bool unplaced) { mIsUnplaced.store(unplaced, std::memory_order_relaxed); }

		/** Returns true if the buffer is marked with SetUnplaced(). Development builds only. */
		bool IsUnplaced() const { return mIsUnplaced.load(std::memory_order_relaxed); }

		/** Sets the id of the frame graph the buffer is a resource of, or zero if none, so graphs detect resources of other graphs. */
		void SetFrameGraphId(u32 graphId) { mFrameGraphId = graphId; }

		/** Returns the id set by SetFrameGraphId(). */
		u32 GetFrameGraphId() const { return mFrameGraphId; }

		/** Checks if any suballocation overlapping the given byte range is bound. */
		virtual bool IsRangeBound(u32 offset, u32 size) const = 0;

		/** Checks if any suballocation overlapping the given byte range is in use. */
		virtual bool IsRangeInUse(u32 offset, u32 size) const = 0;
#endif

		/** @} */

	protected:
		friend class b3d::GpuBuffer;
		friend class b3d::GpuTransferQueue;
		friend class b3d::GpuMemoryDefragmenter;
		friend class GpuCommandBuffer;
		friend struct GpuBufferUtility;

		/**
		 * Constructs a buffer at @p allocation with the creation @p flags. See
		 * GpuDevice::CreateGpuBuffer(const GpuBufferCreateInformation&, const GpuAllocation&, GpuObjectCreateFlags).
		 */
		B3D_EXPORT GpuBuffer(GpuDevice& device, const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags);

		B3D_EXPORT void SyncFromCoreObject(const CoreSyncData& data, FrameAllocator& allocator) override;

		/** Recreates the underlying buffer. Note this will clear all currently written data. Old buffer will be released once its done being used. */
		virtual void RecreateInternalBuffer() = 0;

		/** Exchanges the native buffer, and all state derived from it, with @p other, a buffer of the same description. See Relocate(). */
		virtual void SwapInternalBuffer(GpuBuffer& other) = 0;

		/**
		 * Sets the allocation the native buffer lives in. Backends call it after creating a native buffer, before destroying the previous
		 * one. If the buffer can move (see HasFixedLocation()) and the allocator supports defragmentation, registers the buffer as the
		 * allocation's owner, see GpuMemoryDefragmenter.
		 */
		B3D_EXPORT void SetCurrentAllocation(const GpuAllocation& allocation);

		/**
		 * Changes the change stamp (see GetChangeStamp()) and updates the bindless slots, after the native descriptors created from the
		 * buffer went out of date. Render thread only, unless it leaves the bindless slots as they are.
		 *
		 * @param	flags					What changed. GpuDescriptorChangeFlag::ViewProperties rewrites the bindless slots from their views.
		 * @param	previousNativeResource	With GpuDescriptorChangeFlag::NativeResource, the native resource that was replaced, if the
		 *									bindless slots should move from it to the current one. Null leaves the slots as they are, which
		 *									is only valid for a buffer without bindless slots.
		 */
		B3D_EXPORT void NotifyDescriptorsChanged(GpuDescriptorChangeFlags flags, IGpuResource* previousNativeResource = nullptr);

#if B3D_BUILD_TYPE_DEVELOPMENT
		/** Logs a warning if the offset we're trying to map is currently being used on GPU, is bound to any command buffer, or has queued transfers. */
		B3D_EXPORT void ValidateMap(u32 offset, u32 size, GpuMapOptions options);

		/**
		 * Returns true if @p length bytes at @p offset have memory. Always true for a buffer that isn't virtual. Logs an error if it returns
		 * false.
		 */
		B3D_EXPORT bool ValidateCommitted(u32 offset, u32 length) const;
#endif

		GpuBufferInformation mInformation;
		GpuDevice& mDevice;
		String mName;
		u32 mSuballocationSize = 0;
		u32 mTotalSize = 0;
		void* mMappedMemory = nullptr;

		/**
		 * Allocation requested at creation, reused every time the native resource is (re)created. Either memory the native
		 * resource is placed at, or a pending allocation naming the allocator each (re)creation allocates from. Never owned
		 * by the proxy itself.
		 */
		GpuAllocation mRequestedAllocation;

		GpuAllocation mCurrentAllocation; /**< See SetCurrentAllocation(). */
		bool mIsAllocationOwner = false; /**< True if the buffer is registered as the owner of mCurrentAllocation. */

		u32 mFrameGraphResourceIndex = ~0u; /**< See SetFrameGraphResourceIndex(). */
		bool mIsAliased = false; /**< See GpuObjectCreateFlag::Aliased. */
		GpuBindlessResourceSlots mBindlessSlots;
		TUnique<GpuPageTable> mPageTable; /**< See GetPageTable(). */
		u32 mChangeStamp = 1; /**< See GetChangeStamp(). */

#if B3D_BUILD_TYPE_DEVELOPMENT
		u32 mFrameGraphId = 0; /**< See SetFrameGraphId(). */
		std::atomic<bool> mIsUnplaced = false;
#endif

	private:
		/**
		 * Moves the buffer to the memory of @p target, an initialized buffer of the same description created at a fixed allocation, holding
		 * a copy of this buffer's contents. Exchanges the native buffers, so @p target holds the old one, moves the allocation ownership,
		 * and points the bindless slots at the new native buffer. Commands recorded earlier keep using the native buffer they recorded. See
		 * GpuMemoryDefragmenter.
		 */
		void Relocate(GpuBuffer& target);

		/** Waits for the GPU work described in WillMapWait(). The caller must hold a relocation lock. */
		B3D_EXPORT void WaitUntilMappable(GpuMapOptions options);

		/** Notified by the defragmentation system when background read starts. The batch keeps @p completion alive until the move ends. */
		void NotifyDefragmentationStarted(const GpuTimelineFenceAndValue& completion) { mDefragmentation.store(&completion); }

		/** Clears the pending background read whether the move succeeded or was cancelled. */
		void NotifyDefragmentationFinished() { mDefragmentation.store(nullptr); }

		std::atomic<u32> mRelocationLockCount{0};
		std::atomic<const GpuTimelineFenceAndValue*> mDefragmentation{nullptr}; /**< Null unless a background move is pending. Dereference under the device's relocation mutex. */
	};

	/** Flags used to control the GPU buffer writes. */
	enum class GpuBufferWriteFlag
	{
		/**
		 * Default flag. The write runs after the GPU work submitted before it. A command buffer that uses the buffer and is recorded, but
		 * not submitted, before the write sees the written contents instead of the ones it was recorded after, unless the write goes
		 * through an explicit command buffer.
		 */
		Normal = 0,

		/**
		 * Allows the write to discard the previous contents of the entire buffer. If the buffer is currently being used on the GPU the
		 * system may internally allocate new memory for the buffer and write to the new memory. Old buffer memory will then remain for
		 * whatever purpose it was used for until execution finishes, at which point it will be freed. Anything not written by the caller
		 * is undefined. Useful if you don't care about previous buffer contents.
		 *
		 * The write behaves the same as Normal if the memory can't be replaced, e.g. if the buffer is bindless, has an open mapping, a
		 * relocation lock, a fixed location or queued transfers, or if an explicit command buffer is provided.
		 */
		Discard = 1 << 0,

		/**
		 * If the buffer is currently being used on the GPU the system will still let you update it. It's up to the
		 * caller not to update the same memory region as the GPU is operating on, while respecting any other rules
		 * required by the low-level render API when doing such an operation (such as issuing memory barriers, flushing
		 * memory and respecting granularity). Use only when you know what you are doing.
		 */
		NoOverwrite = 1 << 1
	};

	using GpuBufferWriteFlags = Flags<GpuBufferWriteFlag>;
	B3D_FLAGS_OPERATORS(GpuBufferWriteFlag);

	/** Provides various utility operations on GpuBuffer. */
	struct GpuBufferUtility
	{
		/**
		 * Writes data into a buffer while accounting for the fact that the buffer might not be directly CPU-writable. Mapped buffers (see
		 * GpuBufferMemory) are written directly, unless the GPU is using them.
		 *
		 * If a buffer is being used by the GPU, or is not directly CPU-writable, this method will internally create a staging buffer, write the data into it,
		 * and then copy the staging buffer into the destination buffer using the provided command buffer. If no command buffer is provided, the copy is
		 * queued on the device's GpuTransferQueue. It then runs before the first command buffer submitted after this call that uses the buffer,
		 * and at the latest at the end of the frame. Command buffers submitted before this call don't see it.
		 *
		 * Writing a buffer that a recorded command buffer which isn't submitted yet uses, without an explicit command buffer, logs a warning
		 * unless the write gives the buffer new memory (see GpuBufferWriteFlag::Discard): that command buffer would see the write instead of
		 * the contents it was recorded after.
		 *
		 * @param	buffer			Buffer to write to.
		 * @param	offset			Offset in bytes into the destination buffer at which to copy the data to.
		 * @param	length			Length of the area you want to copy, in bytes.
		 * @param	source			Source buffer containing the data to write. Data is read from the start of the buffer (@p offset is only applied to the destination).
		 * @param	writeFlags		Optional write flags that may you can use to control behavior of the write operation if the buffer is used by the GPU.
		 * @param	commandBuffer	Command buffer on which to encode the staging buffer copy, in case the buffer is not directly writeable. If not provided
		 *							the copy is queued on the device's GpuTransferQueue.
		 */
		B3D_EXPORT static void Write(const TShared<GpuBuffer>& buffer, u32 offset, u32 length, const void* source, GpuBufferWriteFlags writeFlags = GpuBufferWriteFlag::Normal,
			const TShared<GpuCommandBuffer>& commandBuffer = nullptr);

		/**
		 * Reads data from a buffer while accounting for the fact that the buffer might not be directly CPU-readable. Mapped buffers are read
		 * directly, except those in the memory of a discrete GPU (GpuBufferMemory::Device and GpuBufferMemory::Mapped with Resizable BAR),
		 * which the CPU reads slowly and uncached, over PCI Express.
		 *
		 * If the buffer isn't directly CPU-readable, the GPU copies it into a staging buffer the CPU reads. Either way the read sees the uploads
		 * queued to the buffer (see GpuTransferQueue), and the GPU work submitted before this call.
		 *
		 * This method blocks until the GPU has executed the read, and the work submitted before it that writes the buffer.
		 *
		 * @param	buffer			Buffer to read from.
		 * @param	offset			Offset in bytes from which to copy the data.
		 * @param	length			Length of the area you want to copy, in bytes.
		 * @param	destination		Destination buffer large enough to store the read data. Data is written from the start of the buffer (@p offset is only applied to the source).
		 */
		B3D_EXPORT static void Read(const TShared<GpuBuffer>& buffer, u32 offset, u32 length, void* destination);

		/**
		 * Performs a non-blocking read operation. The GPU will execute the read when the command buffer reaches the execution point
		 * and the asynchronous operation will be signaled with the return value.
		 *
		 * @param	buffer			Buffer to read from.
		 * @param	offset			Offset in bytes from which to read the data.
		 * @param	length			Length of the area you want to read, in bytes.
		 * @param	commandBuffer	Command buffer to queue the operation on.
		 * @return					Operation that will be signaled when the data is ready to be read.
		 */
		B3D_EXPORT static TAsyncOp<TShared<MemoryDataStream>> ReadAsync(const TShared<GpuBuffer>& buffer, u32 offset, u32 length, GpuCommandBuffer& commandBuffer);

		/**
		 * Performs a non-blocking read operation inside @p graph. The GPU will execute the read when the command buffer reaches 
		 * the execution point and the asynchronous operation will be signaled with the return value.
		 *
		 * @param	graph			Graph to add the copy pass to.
		 * @param	buffer			Buffer to read from. Must be a resource of @p graph.
		 * @param	offset			Offset in bytes from which to read the data.
		 * @param	length			Length of the area you want to read, in bytes.
		 * @return					Operation that will be signaled when the command buffer of the copy pass completes. Signaled with
		 *							null if the command buffer is destroyed without being submitted.
		 */
		B3D_EXPORT static TAsyncOp<TShared<MemoryDataStream>> ReadAsync(FrameGraph& graph, const TShared<GpuBuffer>& buffer, u32 offset, u32 length);
	};

} // namespace b3d::render

/** @} */
