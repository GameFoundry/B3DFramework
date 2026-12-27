//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Input/B3DInputFwd.h"
#include "Math/B3DArea2.h"
#include "Utility/B3DEvent.h"

namespace b3d
{
	/** @addtogroup Platform
	 *  @{
	 */

	/**
	 * Contains values reprenting window non client areas.
	 *
	 * @note	These are used for things like resize/move and tell the OS where each of those areas are on our window.
	 */
	enum class NonClientAreaBorderType
	{
		TopLeft,
		Top,
		TopRight,
		Left,
		Right,
		BottomLeft,
		Bottom,
		BottomRight
	};

	/** Types of mouse buttons provided by the OS. */
	enum class OSMouseButton
	{
		Left,
		Middle,
		Right,
		Count
	};

	/** Describes pointer (mouse, touch) states as reported by the OS. */
	struct OSPointerButtonStates
	{
		OSPointerButtonStates()
		{
			MouseButtons[0] = false;
			MouseButtons[1] = false;
			MouseButtons[2] = false;

			Shift = false;
			Ctrl = false;
		}

		bool MouseButtons[(u32)OSMouseButton::Count];
		bool Shift, Ctrl;
	};

	/**	Represents a specific non client area used for window resizing. */
	struct NonClientResizeArea
	{
		NonClientAreaBorderType Type;
		Area2I Area;
	};

	/** Contains a list of window move and resize non client areas. */
	struct WindowNonClientAreaData
	{
		Vector<NonClientResizeArea> ResizeAreas;
		Vector<Area2I> MoveAreas;
	};

	/**	Provides access to various operating system functions, including the main message pump. */
	class Platform
	{
	public:
		struct Private;

		Platform() {}
		B3D_EXPORT virtual ~Platform();

		/**
		 * Retrieves the cursor position in screen coordinates.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static Vector2I GetCursorPosition();

		/**
		 * Moves the cursor to the specified screen position.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void SetCursorPosition(const Vector2I& screenPos);

		/**
		 * Capture mouse to this window so that we get mouse input even if the mouse leaves the window area.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void CaptureMouse(const RenderWindow& window);

		/**
		 * Releases the mouse capture set by captureMouse().
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void ReleaseMouseCapture();

		/**
		 * Checks if provided over screen position is over the specified window.
		 */
		B3D_EXPORT static bool IsPointOverWindow(const RenderWindow& window, const Vector2I& screenPos);

		/**
		 * Limit cursor movement to the specified window.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void ClipCursorToWindow(const RenderWindow& window);

		/**
		 * Clip cursor to specific area on the screen.
		 *
		 * @note	Thread safe.
		 */

		B3D_EXPORT static void ClipCursorToRect(const Area2I& screenRect);

		/**
		 * Disables cursor clipping.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void ClipCursorDisable();

		/**
		 * Hides the cursor.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void HideCursor();

		/**
		 * Shows the cursor.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void ShowCursor();

		/**
		 * Query if the cursor is hidden.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static bool IsCursorHidden();

		/**
		 * Sets a cursor using a custom image.
		 *
		 * @param	pixelData	Cursor image data.
		 * @param	hotSpot		Offset on the cursor image to where the actual input happens (for example tip of the
		 *						Arrow cursor).
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void SetCursor(PixelData& pixelData, const Vector2I& hotSpot);

		/**
		 * Sets an icon for the main application window.
		 *
		 * @param	pixelData	Icon image data. This will be resized to the required icon size, depending on platform
		 * 						implementation.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void SetIcon(const PixelData& pixelData);

		/**
		 * Sets custom caption non client areas for the specified window. Using custom client areas will override window
		 * move/drag operation and trigger when user interacts with the custom area.
		 *
		 * @note
		 * Thread safe.
		 * @note
		 * All provided areas are relative to the specified window. Mostly useful for frameless windows that don't have
		 * typical caption bar.
		 */
		B3D_EXPORT static void SetCaptionNonClientAreas(const RenderWindow& window, const Vector<Area2I>& nonClientAreas);

		/**
		 * Sets custom non client areas for the specified window. Using custom client areas will override window resize
		 * operation and trigger when user interacts with the custom area.
		 *
		 * @note
		 * Thread safe.
		 * @note
		 * All provided areas are relative to the specified window. Mostly useful for frameless windows that don't have
		 * typical border.
		 */
		B3D_EXPORT static void SetResizeNonClientAreas(const RenderWindow& window, const Vector<NonClientResizeArea>& nonClientAreas);

		/**
		 * Resets the non client areas for the specified windows and allows the platform to use the default values.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void ResetNonClientAreas(const RenderWindow& window);

		/**
		 * Causes the current thread to pause execution for the specified amount of time.
		 *
		 * @param	duration	Duration in milliseconds. Providing zero will give up the current time-slice.
		 *
		 * @note	This method relies on timer granularity being set to 1 millisecond. If it is not, you can expect
		 *			this method to potentially take significantly longer if you are providing it with low ms values (<10).
		 */
		B3D_EXPORT static void Sleep(u32 duration);

		/** Returns physical memory used by this process in bytes, or no value if the platform cannot report it. Thread safe. */
		B3D_EXPORT static TOptional<u64> GetProcessMemoryUsage();

		/**
		 * Opens the provided folder using the default application, as specified by the operating system.
		 *
		 * @param	path	Absolute path to the folder to open.
		 */
		B3D_EXPORT static void OpenFolder(const Path& path);

		/**
		 * Adds a string to the clipboard.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static void CopyToClipboard(const String& string);

		/**
		 * Reads a string from the clipboard and returns it. If there is no string in the clipboard it returns an empty
		 * string.
		 *
		 * @note
		 * Both wide and normal strings will be read, but normal strings will be converted to a wide string before returning.
		 * @note
		 * Thread safe.
		 */
		B3D_EXPORT static String CopyFromClipboard();

		/**
		 * Converts a keyboard key-code to a Unicode character.
		 *
		 * @note
		 * Normally this will output a single character, but it can happen it outputs multiple in case a accent/diacritic
		 * character could not be combined with the virtual key into a single character.
		 */
		B3D_EXPORT static String KeyCodeToUnicode(u32 keyCode);

		/** @name Internal
		 *  @{
		 */

		/**
		 * Message pump. Processes OS messages and returns when it's free.
		 *
		 * @note	Render thread only.
		 */
		B3D_EXPORT static void MessagePump();

		/** Called during application start up from the main thread. Must be called before any other operations are done. */
		B3D_EXPORT static void StartUp();

		/** Called once per frame from the main thread. */
		B3D_EXPORT static void Update();

		/** Called during application shut down from the main thread. */
		B3D_EXPORT static void ShutDown();

		/** @} */

		/** Triggered whenever the pointer moves. */
		B3D_EXPORT static Event<void(const Vector2I&, const OSPointerButtonStates&)> OnPointerMoved;

		/** Triggered whenever a pointer button is pressed. */
		B3D_EXPORT static Event<void(const Vector2I&, OSMouseButton button, const OSPointerButtonStates&)> OnPointerButtonPressed;

		/** Triggered whenever pointer button is released. */
		B3D_EXPORT static Event<void(const Vector2I&, OSMouseButton button, const OSPointerButtonStates&)> OnPointerButtonReleased;

		/** Triggered whenever a pointer button is double clicked. */
		B3D_EXPORT static Event<void(const Vector2I&, const OSPointerButtonStates&)> OnPointerDoubleClick;

		/** Triggered whenever an input command is entered. */
		B3D_EXPORT static Event<void(InputCommandType)> OnInputCommand;

		/** Triggered whenever the mouse wheel is scolled. */
		B3D_EXPORT static Event<void(float)> OnMouseWheelScrolled;

		/** Triggered whenever a character is entered. */
		B3D_EXPORT static Event<void(u32)> OnCharInput;

		/** Triggered whenever mouse capture state for the window is changed (it receives or loses it). */
		B3D_EXPORT static Event<void()> OnMouseCaptureChanged;

		/**
		 * Triggered whenever the set of attached input devices might have changed (for example a gamepad was plugged in
		 * or removed). May be triggered from a non-main thread, and may report false positives.
		 */
		B3D_EXPORT static Event<void()> OnInputDevicesChanged;

	protected:
		B3D_EXPORT static Private* mData;
	};

	/** @} */
} // namespace b3d
