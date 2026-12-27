//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DIReflectable.h"
#include "Utility/B3DDataBlob.h"
#include "Utility/B3DTArrayView.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Image/B3DPixelData.h"

namespace b3d
{
	/** @addtogroup GpuBackend
	 *  @{
	 */

	struct GpuProgramBytecode;
	struct ShaderReflection;

	/** Ray tracing system values a program reads, other than its payload. */
	enum class GpuRayTracingSystemValueFlag : u32
	{
		None = 0,
		DispatchRaysIndex = 1 << 0,
		DispatchRaysDimensions = 1 << 1,
		WorldRayOrigin = 1 << 2,
		WorldRayDirection = 1 << 3,
		ObjectRayOrigin = 1 << 4,
		ObjectRayDirection = 1 << 5,
		RayTMin = 1 << 6,
		RayTCurrent = 1 << 7,
		RayFlags = 1 << 8,
		InstanceIndex = 1 << 9,
		InstanceId = 1 << 10,
		GeometryIndex = 1 << 11,
		PrimitiveIndex = 1 << 12,
		HitKind = 1 << 13,
		ObjectToWorld = 1 << 14, /**< ObjectToWorld3x4() or ObjectToWorld4x3(). */
		WorldToObject = 1 << 15, /**< WorldToObject3x4() or WorldToObject4x3(). */
		HitAttributes = 1 << 16 /**< The hit attributes parameter of a closest hit or any hit program. */
	};

	using GpuRayTracingSystemValueFlags = Flags<GpuRayTracingSystemValueFlag, u32>;
	B3D_FLAGS_OPERATORS(GpuRayTracingSystemValueFlag)

	/** Source metadata for one entry point, before native bytecode reflection. */
	struct GpuProgramEntryPointReflection
	{
		GpuProgramEntryPointReflection() = default;

		GpuProgramType Type = GPT_VERTEX_PROGRAM;
		Array<u32, 3> ThreadGroupSize = { 1, 1, 1 }; /**< Compute threads per workgroup. */
		u32 PushConstantBufferSize = 0; /**< Declared push-constant size in bytes. On Metal, zero if the stage doesn't keep the block after compilation. */
		GpuProgramFeatureFlags Features; /**< Optional features the entry point uses. */

		/** Size in bytes of the ray payload that miss, closest hit and any hit programs receive. Zero for other programs. */
		u32 RayPayloadSize = 0;

		/**
		 * Size in bytes of the hit attributes that closest hit and any hit programs receive (8 for triangles), or of the
		 * largest attributes an intersection program reports. Zero for other programs.
		 */
		u32 HitAttributeSize = 0;

		/** Ray tracing system values the program reads. Empty for programs other than ray tracing pipeline programs. */
		GpuRayTracingSystemValueFlags RayTracingSystemValues;
	};

	/** Identifies what a GpuDescriptorTableEntry describes: a pointer to a nested table, or a leaf resource binding. */
	enum class GpuDescriptorEntryKind
	{
		SubTable, /**< Entry points at another table in GpuResourceTableLayout::Tables (via TableIndex). */
		Resource, /**< Entry is a leaf resource binding (constant buffer / texture / buffer / sampler). */
	};

	/**
	 * One node in a GpuResourceTableLayout: a contiguous group of descriptors and/or pointers to nested tables that a
	 * backend packs together. Its entries live in GpuResourceTableLayout::Entries as the half-open range [FirstEntry, FirstEntry + EntryCount).
	 */
	struct GpuDescriptorTable
	{
		u32 Set = 0;           /**< Engine set (== register space) this table backs. Unused for the root table (index 0). */
		u32 OffsetInBytes = 0; /**< Byte offset of this table's data within its parent table. 0 for the root table. */
		u32 SizeInBytes = 0;   /**< Total byte size of this table's contents. */
		u32 FirstEntry = 0;    /**< Index of this table's first entry in GpuResourceTableLayout::Entries. */
		u32 EntryCount = 0;    /**< Number of entries belonging to this table. */
	};

	/**
	 * A single member of a GpuDescriptorTable: either a pointer to a nested table (Kind == SubTable) or a leaf resource
	 * binding (Kind == Resource). References to other tables are by array index into GpuResourceTableLayout::Tables,
	 * never by pointer, so the whole layout is trivially serializable and relocatable.
	 *
	 * A resource listed directly in the root table names its set explicitly. Its placement is either a byte offset
	 * within the root data or an individual binding index, depending on the backend.
	 */
	struct GpuDescriptorTableEntry
	{
		GpuDescriptorEntryKind Kind = GpuDescriptorEntryKind::Resource; /**< Selects which of the fields below apply. */
		union
		{
			u32 OffsetInBytes = 0; /**< Byte offset of this entry within its parent table, including inline root resources. */
			u32 BindingIndex;      /**< Backend binding index of a resource listed directly in the root table. */
		};

		// Kind == SubTable:
		u32 TableIndex = 0; /**< Index into GpuResourceTableLayout::Tables of the nested table this entry points at. */

		// Kind == Resource:
		GpuParameterType Type = GpuParameterType::Unknown; /**< Resource class of the leaf binding. */
		u32 Set = 0;                   /**< Engine set the resource was declared in. Only meaningful for root-table resources; entries in a per-set table inherit the table's set. */
		u32 Slot = 0;                  /**< Engine slot the resource was declared at. */
		u32 DescriptorCount = 1;       /**< Number of descriptors (array size); 1 for a non-array binding. */
		u32 DescriptorSizeInBytes = 0; /**< Size of a single descriptor; 0 when driver-managed. */

		bool operator==(const GpuDescriptorTableEntry& other) const
		{
			return Kind == other.Kind && OffsetInBytes == other.OffsetInBytes && TableIndex == other.TableIndex &&
				Type == other.Type && Set == other.Set && Slot == other.Slot && DescriptorCount == other.DescriptorCount &&
				DescriptorSizeInBytes == other.DescriptorSizeInBytes;
		}

		bool operator!=(const GpuDescriptorTableEntry& other) const { return !(*this == other); }
	};

	/**
	 * Description of how a GPU program's resources are packed into descriptor tables.
	 *
	 * The layout is a flat pool of tables that reference each other by array index. Tables[0] is the root, 
	 * the traversal helpers walk the hierarchy from there.
	 */
	struct GpuResourceTableLayout : IReflectable
	{
		/** All descriptor tables, flattened. Tables[0] is the root table. Empty when the program binds no resources. */
		Vector<GpuDescriptorTable> Tables;

		/** Shared entry pool. Each table owns the sub-range [FirstEntry, FirstEntry + EntryCount) of this vector. */
		Vector<GpuDescriptorTableEntry> Entries;

		/** True when the program declares no resource tables (a resource-less shader). */
		bool IsEmpty() const { return Tables.empty(); }

		/** Returns the root (top-level) table. Only valid when !IsEmpty(). */
		const GpuDescriptorTable& GetRootTable() const { return Tables.front(); }

		/** Returns the entries owned by @p table as a contiguous read-only view into Entries. */
		B3D_EXPORT TArrayView<const GpuDescriptorTableEntry> GetEntries(const GpuDescriptorTable& table) const;

		/**
		 * Finds the per-set descriptor table backing @p set: the child table referenced by a root-table SubTable
		 * entry whose set matches.
		 *
		 * Leaf resources sitting directly in the root table (outside any per-set sub-table) are not per-set data
		 * and are deliberately not considered - use FindRootResourceEntry() for those.
		 *
		 * @param	set		Engine set (== register space) to look up.
		 *
		 * @return	Index into Tables of the matching child table, or @c ~0u when the program does not reference the set.
		 */
		B3D_EXPORT u32 FindSetTableIndex(u32 set) const;

		/**
		 * Finds the resource binding of @p type at @p slot within @p table.
		 *
		 * Intended for per-set tables, whose entries inherit the table's set. Root-table resources span every set
		 * and must be matched on their set as well - use FindRootResourceEntry() for those.
		 *
		 * @param	table	Table whose entries to search.
		 * @param	type	Resource class of the binding.
		 * @param	slot	Engine slot the resource was declared at.
		 *
		 * @return	Matching entry, or null when the table has no such binding.
		 */
		B3D_EXPORT const GpuDescriptorTableEntry* FindResourceEntry(const GpuDescriptorTable& table, GpuParameterType type, u32 slot) const;

		/**
		 * Finds the resource binding of @p type declared at @p set and @p slot directly in the root table, i.e. one
		 * bound outside any per-set table (a dynamic-offset uniform buffer, say).
		 *
		 * @param	type	Resource class of the binding.
		 * @param	set		Engine set the resource was declared in.
		 * @param	slot	Engine slot the resource was declared at.
		 *
		 * @return	Matching entry, or null when the root table has no such binding.
		 */
		B3D_EXPORT const GpuDescriptorTableEntry* FindRootResourceEntry(GpuParameterType type, u32 set, u32 slot) const;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
		friend class GpuResourceTableLayoutRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Descriptor structure used for initialization of a GpuProgram. */
	struct GpuProgramCreateInformation : public IReflectable
	{
		String Name; /**< Name of the program. Used primarily for debugging. */
		String Source; /**< Source code to compile the program from. */
		String EntryPoint; /**< Name of the entry point function, for example "main". */
		String Language; /**< Language the source is written in, for example "hlsl" or "glsl". */
		GpuProgramType Type = GPT_VERTEX_PROGRAM; /**< Type of the program, for example vertex or fragment. */
		bool RequiresAdjacency = false; /**< If true then adjacency information will be provided when rendering. */

		/**
		 * Optional reflection data generated when @p source was cross-compiled from a higher level language,
		 * providing additional information that may not be accessible from native reflection.
		 */
		TShared<b3d::ShaderReflection> ShaderReflection;

		/** Returns source metadata for EntryPoint, or defaults when no shader reflection is attached. */
		B3D_EXPORT const GpuProgramEntryPointReflection& GetEntryPointReflection() const;

		/**
		 * Pixel formats of the render targets a fragment program writes to, indexed by target. PF_UNKNOWN (the default)
		 * means the target is not declared. Only relevant for backends that bake the export format during compilation.
		 */
		Array<PixelFormat, B3D_MAXIMUM_RENDER_TARGET_COUNT> RenderTargetFormats = {};

		/**
		 * Optional intermediate version of the GPU program. Can significantly speed up GPU program compilation/creation
		 * when supported by the render backend. Call render::GpuProgram::CompileBytecode to generate it.
		 */
		TShared<GpuProgramBytecode> Bytecode;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
		friend class GpuProgramCreateInformationRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/**
	 * A GPU program compiled to an intermediate bytecode format, as well as any relevant meta-data that could be
	 * extracted from that format.
	 */
	struct GpuProgramBytecode : IReflectable
	{
		B3D_EXPORT ~GpuProgramBytecode();

		/** Instructions (compiled code) for the GPU program. Contains no data if compilation was not succesful. */
		DataBlob Instructions;

		/** Reflected information about GPU program parameters. */
		TShared<GpuProgramParameterDescription> ParameterDescription;

		/** Reflected description of how the program's resources pack into descriptor tables (SRT / root signature). */
		TShared<GpuResourceTableLayout> ResourceTableLayout;

		/** Input parameters for a vertex GPU program. */
		Vector<VertexElement> VertexInput;

		/** Compute threads per threadgroup declared by the source program. */
		Array<u32, 3> ThreadGroupSize = { 1, 1, 1 };

		/** Messages output during the compilation process. Includes errors in case compilation failed. */
		String Messages;

		/** Identifier of the compiler that compiled the bytecode. */
		String CompilerId;

		/** Version of the compiler that compiled the bytecode. */
		u32 CompilerVersion = 0;

		/**
		 * Identifies the programs the program was compiled with (IGpuBytecodeCompiler::CompileBytecodeGroup()). A ray tracing pipeline
		 * only combines programs with the same value. Zero for programs compiled on their own.
		 */
		Array<u64, 2> ProgramGroupHash = { 0, 0 };

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class GpuProgramBytecodeRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/**
	 * Contains a GPU program such as vertex or fragment program which gets compiled from the provided source code.
	 *
	 * @note	Thread safe (Immutable).
	 */
	class GpuProgram : public IReflectable
	{
	public:
		B3D_EXPORT virtual ~GpuProgram();

		/** Initializes the object. The object should not be used before this is called. */
		virtual void Initialize() { }

		/**
		 * Returns whether the device this program was created on can run it. Ray tracing programs need RSC_RAY_TRACING_PIPELINE
		 * (and GpuRayTracingCapabilities::SupportsCallablePrograms for GPT_CALLABLE_PROGRAM), and programs that trace inline
		 * (GpuProgramFeatureFlag::RayQuery) need RSC_RAY_QUERY.
		 */
		B3D_EXPORT virtual bool IsSupported() const;

		/** Returns true if program was successfully compiled. */
		virtual bool IsCompiled() const { return mIsCompiled; }

		/**	Returns an error message returned by the compiler, if the compilation failed. */
		virtual String GetCompileErrorMessage() const { return mCompileMessages; }

		/**
		 * Sets whether this geometry program requires adjacency information from the input primitives.
		 *
		 * @note	Only relevant for geometry programs.
		 */
		virtual void SetAdjacencyInfoRequired(bool required) { mNeedsAdjacencyInfo = required; }

		/**
		 * Returns whether this geometry program requires adjacency information from the input primitives.
		 *
		 * @note	Only relevant for geometry programs.
		 */
		virtual bool IsAdjacencyInfoRequired() const { return mNeedsAdjacencyInfo; }

		/**	Type of GPU program (for example fragment, vertex). */
		GpuProgramType GetType() const { return mType; }

		/** Returns the debug name of this program (for example "MyShader (Vertex Program)"). May be empty. */
		const String& GetName() const { return mName; }

		/** Returns description of all parameters in this GPU program. */
		TShared<GpuProgramParameterDescription> GetParameterDescription() const { return mParametersDescription; }

		/**	Returns a list of vertex elements that a vertex program expects as inputs. Only relevant for vertex programs. */
		TShared<VertexDescription> GetVertexInputDescription() const { return mVertexInputDescription; }

		/** Returns the compiled bytecode of this program. */
		TShared<GpuProgramBytecode> GetBytecode() const { return mBytecode; }

		/** Returns the name of the program's entry point function. */
		const String& GetEntryPoint() const { return mEntryPoint; }

		/** Returns source metadata of the program's entry point, or defaults if the program was created without shader reflection. */
		B3D_EXPORT const GpuProgramEntryPointReflection& GetEntryPointReflection() const;

		/**
		 * Returns the fingerprint of the parameter declarations and bindings of the source the program was compiled from, or zeros
		 * if the program was created without shader reflection. Programs with the same fingerprint have the same parameters at
		 * the same bindings.
		 */
		B3D_EXPORT const Array<u64, 2>& GetParameterLayoutHash() const;

		/** Returns the GpuProgramBytecode::ProgramGroupHash of the program's bytecode, or zero if it has no bytecode. */
		B3D_EXPORT const Array<u64, 2>& GetProgramGroupHash() const;

	protected:
		B3D_EXPORT GpuProgram(GpuDevice& device, const GpuProgramCreateInformation& createInformation);

		GpuDevice& mDevice;
		bool mNeedsAdjacencyInfo;

		bool mIsCompiled = false;
		String mCompileMessages;

		TShared<GpuProgramParameterDescription> mParametersDescription;
		TShared<VertexDescription> mVertexInputDescription;

		GpuProgramType mType;
		String mLanguage;
		String mName;
		String mEntryPoint;
		String mSource;
		TShared<ShaderReflection> mShaderReflection;

		TShared<GpuProgramBytecode> mBytecode;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class GpuProgramRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
