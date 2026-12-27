//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Reflection/B3DRTTIType.h"

namespace b3d
{
	/** @addtogroup Serialization
	 *  @{
	 */

	struct RTTIOperationContext;

	/** Encodes the provided object to the specified file using the RTTI system. */
	class FileEncoder
	{
	public:
		B3D_EXPORT FileEncoder(const Path& fileLocation);
		B3D_EXPORT FileEncoder(const TShared<DataStream>& stream);

		/**
		 * Parses the provided object, serializes all of its data as specified by its RTTIType and saves the serialized
		 * data to the provided file location.
		 *
		 * @param	object		Object to encode.
		 * @param	context		Optional object that will be passed along to all serialized objects through
		 *						their operation notify methods . Can be used for controlling serialization,
		 *						maintaining state or sharing information between objects during
		 *						serialization.
		 */
		B3D_EXPORT void Encode(IReflectable* object, RTTIOperationContext& context);

		/** Overload of Encode(IReflectable*, RTTIOperationContext&) that uses a default-constructed context. */
		B3D_EXPORT void Encode(IReflectable* object);

	private:
		TShared<DataStream> mOutputStream;
	};

	/** Decodes objects from the specified file using the RTTI system. */
	class FileDecoder
	{
	public:
		B3D_EXPORT FileDecoder(const Path& fileLocation);
		B3D_EXPORT FileDecoder(const TShared<DataStream>& stream);

		/**
		 * Deserializes an IReflectable object by reading the binary data at the provided file location.
		 *
		 * @param	context		Optional object that will be passed along to all deserialized objects through
		 *						their deserialization callbacks. Can be used for controlling deserialization,
		 *						maintaining state or sharing information between objects during
		 *						deserialization.
		 */
		B3D_EXPORT TShared<IReflectable> Decode(RTTIOperationContext& context);

		/** Deserializes an IReflectable object by reading the binary data at the provided file location. */
		B3D_EXPORT TShared<IReflectable> Decode();

		/** Gets the size in bytes of the next object in the file. Returns 0 if no next object. */
		B3D_EXPORT u32 GetSize() const;

		/** Skips over than object in the file. Calling decode() will decode the next object. */
		B3D_EXPORT void Skip();

	private:
		TShared<DataStream> mInputStream;
	};

	/** @} */
} // namespace b3d
