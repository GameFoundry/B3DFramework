//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DNullPrerequisites.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup NullGpuBackend
		 *  @{
		 */

		/** Null implementation of GpuPageMappingQueue. Virtual resources have no memory to map, so executing mappings does nothing. */
		class NullGpuPageMappingQueue final : public GpuPageMappingQueue
		{
		public:
			NullGpuPageMappingQueue(GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker);

		protected:
			void QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence) override;
			void MapImmediatelyInternal(TArrayView<const GpuPageMapping> mappings) override;
		};

		/** @} */
	} // namespace render
} // namespace b3d
