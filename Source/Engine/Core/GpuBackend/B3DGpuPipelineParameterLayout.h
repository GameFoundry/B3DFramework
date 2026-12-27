//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "B3DGpuProgramParameterDescription.h"

namespace b3d
{
	struct GpuResourceTableLayout;
	struct GpuDescriptorTable;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** One GPU program of a GPU pipeline, as the pipeline's parameter layout sees it. */
	struct GpuPipelineParameterLayoutProgram
	{
		GpuPipelineParameterLayoutProgram() = default;
		GpuPipelineParameterLayoutProgram(GpuProgramType type, const TShared<GpuProgramParameterDescription>& parameterDescription, const TShared<GpuResourceTableLayout>& resourceTableLayout = nullptr)
			: Type(type), ParameterDescription(parameterDescription), ResourceTableLayout(resourceTableLayout)
		{ }

		GpuProgramType Type = GPT_VERTEX_PROGRAM;
		TShared<GpuProgramParameterDescription> ParameterDescription; /**< Parameters the program declares. */

		/**
		 * Optional reflected resource-table layout, taken from the program's compiled bytecode. Backends that pack descriptors
		 * at compiler-chosen offsets consume it when building per-set layouts, so the engine writes every descriptor exactly
		 * where the shader reads it; backends that derive layouts from the parameter descriptions alone ignore it. May be null
		 * (no reflected layout cached on the bytecode).
		 */
		TShared<GpuResourceTableLayout> ResourceTableLayout;
	};

	/** Stores parameter description for all GPU programs used in a particular GPU pipeline. */
	struct GpuPipelineParameterLayoutInformation
	{
		/**
		 * Programs of the pipeline. A pipeline may have several programs of one type, as ray tracing pipelines do. Parameters are
		 * combined in list order, and the first program that uses a set provides the set's reflected resource table.
		 */
		Vector<GpuPipelineParameterLayoutProgram> Programs;

		/**
		 * Returns the stages of the programs that declare push constants. A stage stands for a program type, so all programs of
		 * one type share it.
		 */
		B3D_EXPORT GpuProgramStageBits GetPushConstantStages() const;
	};

	/** Descriptor structure used for initialization of a GpuPipelineParameterLayout. */
	struct GpuPipelineParameterLayoutCreateInformation : GpuPipelineParameterLayoutInformation
	{
		GpuPipelineParameterLayoutCreateInformation() = default;
		GpuPipelineParameterLayoutCreateInformation(const GpuPipelineParameterLayoutInformation& other)
			:GpuPipelineParameterLayoutInformation(other)
		{ }
	};

	/** Binding location for a single GPU program parameter. */
	struct GpuParameterBinding
	{
		GpuParameterBinding(u32 set = ~0u, u32 slot = ~0u)
			: Set(set), Slot(slot)
		{ }

		u32 Set = ~0u;
		u32 Slot = ~0u;

		bool IsValid() const { return Set != ~0u && Slot != ~0u; }
	};

	/** Information how a resource maps to a certain uniform set/slot. */
	struct UniformInformation
	{
		String Name;
		GpuParameterType Type = GpuParameterType::Unknown;
		GpuParameterObjectType ObjectType = GPOT_UNKNOWN; /**< More specialized type compared to Type. */
		GpuBufferFormat ElementType = BF_UNKNOWN; /**< For textures and non-structured buffers, type stored in each element. */
		u32 Set = 0;
		u32 Slot = 0;
		u32 ArraySize = 1;
		u32 DynamicOffsetIndex = ~0u; /**< Index passed to GpuCommandBuffer::SetDynamicBufferOffset. Only valid for uniform buffers declared with GpuUniformBufferInformation::UsesDynamicOffset. */
		GpuProgramStageBits Usage = GpuProgramStageBit::None;

		u32 SequentialBindingIndex = ~0u; /**< Mapping into the UniformsPerType array, for the current type. */
		u32 SequentialResourceIndex = ~0u; /**< Similar to SequentialBindingIndex, but accounts for array size of each entry of the same type prior to this entry. */
		u32 SequentialSamplerBindingIndex = ~0u; /**< Mapping into the UniformsPerType array for the sampler, if this uniform is a combined texture/sampler. */
		u32 SequentialSamplerResourceIndex = ~0u; /**< Similar to SequentialSamplerBindingIndex, but accounts for array size of each entry of the same type prior to this entry. */
	};

	template <bool IsRenderProxy> class TGpuParameterSet;
	template <bool IsRenderProxy> class TGpuParameterSampledTexture;
	template <bool IsRenderProxy> class TGpuParameterStorageTexture;
	template <bool IsRenderProxy> class TGpuParameterStorageBuffer;
	template <bool IsRenderProxy> class TGpuParameterUniformBuffer;
	template <bool IsRenderProxy> class TGpuParameterSampler;

	/**
	 * Contains information about a single GPU program parameter set.
	 *
	 * @note	Thread safe (Immutable).
	 */
	class GpuPipelineParameterSetLayout
	{
	public:
		virtual ~GpuPipelineParameterSetLayout() = default;

		/** Returns the total number of elements in the set. */
		u32 GetResourceCount() const { return mResourceCount; }

		/** Returns the number of elements in a particular set for the specified parameter type. */
		u32 GetResourceCount(GpuParameterType type) const { return mResourceCountPerType[(u32)type]; }

		/** Returns the total number of binding slots in the set. */
		u32 GetBindingCount() const { return mBindingCount; }

		/** Returns the number of binding slots in the set for the specified parameter type. */
		u32 GetBindingCount(GpuParameterType type) const { return (u32)mUniformsPerType[(u32)type].Size(); }

		/**
		 * Converts a slot/array index combination into a sequential index that maps to the parameter in that parameter type's array. The sequential
		 * index is relative to the set.
		 *
		 * If the slot or array index is out of valid range, the method logs an error and returns ~0u. Only performs range checking in debug mode.
		 */
		B3D_EXPORT u32 GetSequentialResourceIndex(u32 slot, u32 arrayIndex) const;

		/**
		 * Converts a slot into a sequential index that maps to the parameter in that parameter type's array. This is similar to
		 * GetSequentialResourceIndex(), but does not account for array indices. The sequential index is relative to the set.
		 *
		 * If the slot is out of valid range, the method logs an error and returns ~0u. Only performs range checking in debug mode.
		 */
		B3D_EXPORT u32 GetSequentialBindingIndex(u32 slot) const;

		/** Retrieves a slot from sequential binding index. */
		B3D_EXPORT u32 GetSlot(GpuParameterType type, u32 sequentialBindingIndex) const;

		/** Finds slot index of a parameter with the specified name. Slot index is set to ~0u if parameter cannot be found. */
		B3D_EXPORT u32 GetSlot(const StringView& name) const;

		/**
		 * Finds slot index of a parameter with the specified name and type. Returns ~0u if the parameter cannot be found. If a parameter with the
		 * name exists but has a different type, logs a warning and returns ~0u.
		 */
		B3D_EXPORT u32 GetSlot(const StringView& name, GpuParameterType type) const;

		/** Returns the number of entries in the array at the specified sequential binding index. */
		B3D_EXPORT u32 GetArraySize(GpuParameterType type, u32 sequentialBindingIndex) const;

		/** Returns the number of dynamic offset slots in the set. */
		u32 GetDynamicOffsetCount() const { return mDynamicOffsetCount; }

		/**
		 * Returns an index that can be used for applying a dynamic offset for buffer lookup. The index can be provided
		 * to the command buffer after GpuParameterSet using this layout have been bound on the command buffer.
		 *
		 * Returns ~0u if parameter at the specific slot doesn't support dynamic offsets (supported on uniform buffers declared
		 * with GpuUniformBufferInformation::UsesDynamicOffset), if the parameter is not found, or if @p arrayIndex is nonzero.
		 */
		B3D_EXPORT u32 GetDynamicOffsetIndex(u32 slot, u32 arrayIndex = 0) const;

		/**
		 * Returns an index that can be used for applying a dynamic offset for buffer lookup. The index can be provided
		 * to the command buffer after GpuParameterSet using this layout have been bound on the command buffer.
		 *
		 * Returns ~0u if parameter at the specific set/slot combination doesn't support dynamic offsets (supported on uniform buffers declared
		 * with GpuUniformBufferInformation::UsesDynamicOffset), if the parameter is not found, or if @p arrayIndex is nonzero.
		 */
		B3D_EXPORT u32 GetDynamicOffsetIndex(const StringView& name, u32 arrayIndex = 0) const;

		/** Returns true if the layout has a uniform with the specified name. */
		bool HasUniform(const StringView& name) const { return mUniformMap.find(name) != mUniformMap.end(); }

		/** Returns true if the layout has a uniform with the specified name and type. */
		B3D_EXPORT bool HasUniformOfType(const StringView& name, GpuParameterType type) const;

		/** Returns information about a uniform parameter by the specified name, or null if not found. */
		B3D_EXPORT const UniformInformation* TryGetUniformInformation(const StringView& name) const;

		/** Returns information about a uniform parameter by the specified type and sequential index, or null if not found. */
		B3D_EXPORT const UniformInformation* TryGetUniformInformation(GpuParameterType type, u32 sequentialBindingIndex) const;

		/** Returns information about a uniform parameter by the specified slot, or null if not found. */
		B3D_EXPORT const UniformInformation* TryGetUniformInformation(u32 slot) const;

		/** Returns true if the layout has a uniform buffer member with the specified name in the set. */
		bool HasUniformBufferMember(const StringView& name) const { return mUniformBufferMembers.find(name) != mUniformBufferMembers.end(); }

		/** Returns information about a member of a uniform buffer by the specified name, or null if not found. */
		B3D_EXPORT const GpuUniformBufferMemberInformation* TryGetUniformBufferMemberInformation(const StringView& name) const;

	private:
		template <bool IsRenderProxy> friend class TGpuParameterSet;
		friend class GpuPipelineParameterLayout;

		/**
		 * Looks up the handle of the resource parameter @p name of @p type, in this layout used as set @p set. Returns false and resets
		 * @p output if the layout has no such parameter.
		 */
		template <class HandleType>
		bool TryGetResourceParameter(const StringView& name, GpuParameterType type, u32 set, HandleType& output) const
		{
			const u32 slot = GetSlot(name, type);
			if(slot == ~0u)
			{
				output = HandleType();
				return false;
			}

			output = HandleType(GpuParameterBinding(set, slot), this);
			return true;
		}

		/** Looks up the handle of the uniform buffer member @p name. Returns false and resets @p output if the layout has no such member. */
		template <class HandleType>
		bool TryGetDataParameter(const StringView& name, HandleType& output) const
		{
			const GpuUniformBufferMemberInformation* information = TryGetUniformBufferMemberInformation(name);
			if(information == nullptr)
			{
				output = HandleType();
				return false;
			}

			output = HandleType(information, this);
			return true;
		}

	protected:
		B3D_EXPORT GpuPipelineParameterSetLayout(const GpuProgramParameterDescription& parameterDescription);

		Map<String, UniformInformation, std::less<>> mUniformMap; /**< A map of all uniforms. */ // TODO - Map instead of UnorderedMap to support heterogeneous lookup, until we port to C++20
		TInlineArray<UniformInformation*, 32> mUniforms; /**< Uniform for each slot index. */
		Array<TInlineArray<UniformInformation*, 16>, (u32)GpuParameterType::Count> mUniformsPerType;
		Array<u32, (u32)GpuParameterType::Count> mResourceCountPerType;
		Map<String, GpuUniformBufferMemberInformation, std::less<>> mUniformBufferMembers; /**< All data parameters in all uniform buffers. */ // TODO - Map instead of UnorderedMap to support heterogeneous lookup, until we port to C++20
		u32 mResourceCount = 0;
		u32 mBindingCount = 0;
		u32 mDynamicOffsetCount = 0; /**< Number of dynamic offset slots in this set. */
	};

	/**
	 * Contains information about all GPU program parameters required when binding a particular GPU pipeline for execution.
	 *
	 * @note	Thread safe (Immutable).
	 */
	class GpuPipelineParameterLayout
	{
	public:
		virtual ~GpuPipelineParameterLayout() = default;

		/** Gets the total number of sets. */
		u32 GetSetCount() const { return (u32)mSets.Size(); }

		/** Returns pipeline layout for a particular set. */
		TShared<GpuPipelineParameterSetLayout> GetSet(u32 set) const { return mSets[set]; }

		/** Returns the push-constant buffer size required by the pipeline, or zero when it is unused. */
		u32 GetPushConstantBufferSize() const { return mPushConstantBufferSize; }

		/** Returns the optional features used by any program in the pipeline. */
		GpuProgramFeatureFlags GetProgramFeatures() const { return mProgramFeatures; }

		/** Checks if set @p set has a sampled texture parameter with the specified name. */
		bool HasSampledTexture(const StringView& name, u32 set = 0) const { return mSets[set]->HasUniformOfType(name, GpuParameterType::SampledTexture); }

		/** Checks if set @p set has a storage texture parameter with the specified name. */
		bool HasStorageTexture(const StringView& name, u32 set = 0) const { return mSets[set]->HasUniformOfType(name, GpuParameterType::StorageTexture); }

		/** Checks if set @p set has a storage buffer parameter with the specified name. */
		bool HasStorageBuffer(const StringView& name, u32 set = 0) const { return mSets[set]->HasUniformOfType(name, GpuParameterType::StorageBuffer); }

		/** Checks if set @p set has a uniform buffer with the specified name. */
		bool HasUniformBuffer(const StringView& name, u32 set = 0) const { return mSets[set]->HasUniformOfType(name, GpuParameterType::UniformBuffer); }

		/** Checks if set @p set has a sampler state parameter with the specified name. */
		bool HasSamplerState(const StringView& name, u32 set = 0) const { return mSets[set]->HasUniformOfType(name, GpuParameterType::Sampler); }

		/**
		 * Returns a handle for the parameter with the specified name in set @p set. The handle writes and reads the parameter in any
		 * parameter set created with that set's layout, without further lookups. Logs a warning if the parameter cannot be found.
		 */
		template <bool IsRenderProxy>
		void GetSampledTextureParameter(const StringView& name, TGpuParameterSampledTexture<IsRenderProxy>& output, u32 set = 0) const;

		/** @copydoc GetSampledTextureParameter */
		template <bool IsRenderProxy>
		void GetStorageTextureParameter(const StringView& name, TGpuParameterStorageTexture<IsRenderProxy>& output, u32 set = 0) const;

		/** @copydoc GetSampledTextureParameter */
		template <bool IsRenderProxy>
		void GetStorageBufferParameter(const StringView& name, TGpuParameterStorageBuffer<IsRenderProxy>& output, u32 set = 0) const;

		/** @copydoc GetSampledTextureParameter */
		template <bool IsRenderProxy>
		void GetUniformBufferParameter(const StringView& name, TGpuParameterUniformBuffer<IsRenderProxy>& output, u32 set = 0) const;

		/** @copydoc GetSampledTextureParameter */
		template <bool IsRenderProxy>
		void GetSamplerStateParameter(const StringView& name, TGpuParameterSampler<IsRenderProxy>& output, u32 set = 0) const;

		/** Equivalent to GetSampledTextureParameter(), but doesn't warn if the parameter cannot be found. Returns true if it was found. */
		template <bool IsRenderProxy>
		bool TryGetSampledTextureParameter(const StringView& name, TGpuParameterSampledTexture<IsRenderProxy>& output, u32 set = 0) const
		{
			return mSets[set]->TryGetResourceParameter(name, GpuParameterType::SampledTexture, set, output);
		}

		/** @copydoc TryGetSampledTextureParameter */
		template <bool IsRenderProxy>
		bool TryGetStorageTextureParameter(const StringView& name, TGpuParameterStorageTexture<IsRenderProxy>& output, u32 set = 0) const
		{
			return mSets[set]->TryGetResourceParameter(name, GpuParameterType::StorageTexture, set, output);
		}

		/** @copydoc TryGetSampledTextureParameter */
		template <bool IsRenderProxy>
		bool TryGetStorageBufferParameter(const StringView& name, TGpuParameterStorageBuffer<IsRenderProxy>& output, u32 set = 0) const
		{
			return mSets[set]->TryGetResourceParameter(name, GpuParameterType::StorageBuffer, set, output);
		}

		/** @copydoc TryGetSampledTextureParameter */
		template <bool IsRenderProxy>
		bool TryGetUniformBufferParameter(const StringView& name, TGpuParameterUniformBuffer<IsRenderProxy>& output, u32 set = 0) const
		{
			return mSets[set]->TryGetResourceParameter(name, GpuParameterType::UniformBuffer, set, output);
		}

		/** @copydoc TryGetSampledTextureParameter */
		template <bool IsRenderProxy>
		bool TryGetSamplerStateParameter(const StringView& name, TGpuParameterSampler<IsRenderProxy>& output, u32 set = 0) const
		{
			return mSets[set]->TryGetResourceParameter(name, GpuParameterType::Sampler, set, output);
		}

	protected:
		B3D_EXPORT GpuPipelineParameterLayout(GpuDevice& device, const GpuPipelineParameterLayoutCreateInformation& createInformation);

		TInlineArray<TShared<GpuPipelineParameterSetLayout>, 2> mSets;
		u32 mPushConstantBufferSize = 0;
		GpuProgramFeatureFlags mProgramFeatures;
	};

	/** @} */
} // namespace b3d
