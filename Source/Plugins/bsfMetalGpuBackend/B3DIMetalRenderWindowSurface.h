//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "GpuBackend/B3DRenderWindow.h"
#include "Image/B3DTexture.h"

namespace b3d::render
{
	class MetalGpuDevice;
	class MetalImage;

	/** @addtogroup MetalGpuBackend
	 *  @{
	 */

	/**
	 * Metal-specific interface for render window surfaces. Used as a common interface for regular Metal surfaces backed
	 * by a CAMetalLayer attached to an OS window, and faux surfaces for headless (offscreen) rendering scenarios.
	 */
	class IMetalRenderWindowSurface : public IRenderWindowSurface
	{
	public:
		/**
		 * Acquires (or returns the already-acquired) color texture for the current back buffer. For windowed surfaces
		 * this pulls the next CAMetalDrawable from the layer on first call each frame; for headless surfaces it returns
		 * the current offscreen image. Returns null if no back buffer is available (invalid or destroyed surface, or
		 * drawable pool exhaustion). Must be called on the render thread, once per render pass that targets the window.
		 */
		virtual id<MTLTexture> AcquireColorTexture() = 0;

		/**
		 * Returns the color texture of the current back buffer without acquiring a new one, or null if none is
		 * currently held. 
		 */
		virtual id<MTLTexture> GetCurrentColorTexture() const = 0;

		/**
		 * Returns the image of the current back buffer, or null if none is held or the back buffer is not an engine image
		 * (e.g. a CAMetalLayer drawable). Command buffers that access the back buffer track the image, so its release is
		 * deferred until they finish executing.
		 */
		virtual MetalImage* GetCurrentColorImage() const { return nullptr; }

		/**
		 * Returns the drawable of the current back buffer, or null if none is held or the surface has no drawables. Queues
		 * must wait for the drawable before committing work that renders to it.
		 */
		virtual id<CAMetalDrawable> GetCurrentDrawable() const { return nil; }

		/**
		 * Returns the depth/stencil texture associated with the surface, or null if the surface was created without
		 * a depth buffer.
		 */
		virtual id<MTLTexture> GetDepthStencilTexture() const = 0;

		/** Returns the image of GetDepthStencilTexture(), or null if the surface has no depth buffer. */
		virtual MetalImage* GetDepthStencilImage() const = 0;

		/** Returns the native pixel format (MTLPixelFormat) of the color surface. Used for pipeline state keying. */
		virtual MTLPixelFormat GetColorFormat() const = 0;

		/** Returns the engine pixel format of the color surface. */
		virtual PixelFormat GetColorPixelFormat() const = 0;

		/**
		 * Returns true if the underlying swap chain (drawable source or offscreen image set) is valid and can be used
		 * for acquiring back buffers. If it's not valid you should rebuild the swap chain from the owning RenderWindow,
		 * as most likely the window size changed.
		 */
		virtual bool IsSwapChainValid() const = 0;

		/**
		 * Releases the currently-acquired back buffer without presenting it. Called when the render pass that acquired
		 * it failed to open its encoder. No-op for headless surfaces.
		 */
		virtual void AbortCurrentDrawable() {}

		/**
		 * Records that the currently-acquired back buffer has had a render encoder open successfully against it, so
		 * SwapBuffers is permitted to present it. No-op for headless surfaces.
		 */
		virtual void MarkDrawableAsRendered() {}

		TOptional<RenderWindowImageLayout> GetImageLayout() const override;

	protected:
		/**
		 * Creates a private 2D image of the surface through the device's memory manager. Returns null on failure. Release
		 * the image through IGpuResource::Destroy(), which defers the release until no command buffer uses it.
		 */
		static MetalImage* CreateSurfaceImage(MetalGpuDevice& device, MTLPixelFormat format, PixelFormat engineFormat, TextureUsageFlags usage,
			u32 width, u32 height, const StringView& name);
	};

	/** @} */
} // namespace b3d::render
