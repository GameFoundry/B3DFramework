//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Threading/B3DAsyncOp.h"
#include "Utility/B3DUtil.h"
#include "Utility/B3DFlags.h"
#include <istream>
#include <fstream>

namespace b3d
{
	/** @addtogroup Filesystem
	 *  @{
	 */

	/** Supported encoding types for strings. */
	enum class StringEncoding
	{
		UTF8 = 1,
		UTF16 = 2
	};

	/**
	 * General purpose class used for encapsulating the reading and writing of data from and to various sources using a
	 * common interface.
	 */
	class DataStream
	{
	public:
		/** Creates an unnamed stream. */
		DataStream() = default;

		/** Creates a named stream. */
		DataStream(const String& name)
			: mName(name) {}

		virtual ~DataStream() = default;

		const String& GetName() const { return mName; }

		/** Checks whether data can be read from the stream. File streams report this based on their access flags. */
		virtual bool IsReadable() const { return true; }

		/** Checks whether data can be written to the stream. File streams report this based on their access flags. */
		virtual bool IsWriteable() const { return true; }

		/** Checks whether the stream reads/writes from a file system. */
		virtual bool IsFile() const = 0;

		/** Returns the path of the file opened by the stream, or a blank path if the stream isn't over a file. */
		virtual const Path& GetPath() const { return Path::kBlank; }

		/** Reads data from the buffer and copies it to the specified value. */
		template <typename T>
		DataStream& operator>>(T& val);

		/**
		 * Read the requisite number of bytes from the stream, stopping at the end of the file. Advances
		 * the read pointer.
		 *
		 * @param	outData		Pre-allocated buffer to read the data into.
		 * @param	byteCount	Number of bytes to read.
		 * @return				Number of bytes actually read.
		 *
		 * @note	Stream must be readable.
		 */
		virtual size_t Read(void* outData, size_t byteCount) const = 0;

		/**
		 * Asynchronously reads @p byteCount bytes starting at @p offset. The read is positioned and independent of the
		 * stream's read cursor (it neither uses nor advances it).
		 *
		 * @param	offset				Byte offset from the start of the stream to begin reading at.
		 * @param	byteCount			Number of bytes to read.
		 * @param	userSuppliedMemory	(optional) If provided, data is read into this memory (which must have capacity
		 *								for at least @p byteCount bytes) and the returned stream wraps it without taking
		 *								ownership. The caller must ensure the memory outlives the returned stream. If not
		 *								provided, a new memory block is allocated and owned by the returned stream.
		 * @return						Operation that completes with a memory stream containing the read data. The
		 *								stream's size may be smaller than @p byteCount if the end of the stream was reached.
		 *								The operation completes with null if the read failed, or with an empty stream if
		 *								@p byteCount is zero or @p offset is at/after the end of the stream.
		 *
		 * @note	Thread safe, as long as no thread writes to the stream.
		 * @note	File streams may complete the operation on another thread, using the platform's native asynchronous
		 *			I/O (which on some platforms can also perform hardware-accelerated IO/decompression).
		 */
		B3D_EXPORT virtual TAsyncOp<TShared<MemoryDataStream>> ReadAsync(u64 offset, size_t byteCount, TOptional<DataRange> userSuppliedMemory = TOptional<DataRange>());

		/**
		 * Write the requisite number of bytes to the stream and advance the write pointer.
		 *
		 * @param	data		Buffer containing bytes to write.
		 * @param	byteCount	Number of bytes to write.
		 * @return				Number of bytes actually written.
		 *
		 * @note	Stream must be writeable.
		 */
		virtual size_t Write(const void* data, size_t byteCount) { return 0; }

		/**
		 * Reads bits from the stream into the provided buffer from the current cursor location and advances the cursor.
		 * If the stream doesn't support per-bit reads, data size will be rounded up to nearest byte.
		 *
		 * @param	outData	Buffer to read the data from. Must have enough capacity to store @p count bits.
		 * @param	count	Number of bits to read.
		 * @return			Number of bits actually read.
		 *
		 * @note	Stream must be readable.
		 */
		B3D_EXPORT virtual size_t ReadBits(uint8_t* outData, uint32_t count);

		/**
		 * Writes bits from the provided buffer into the stream at the current cursor location and advances the cursor.
		 * If the stream doesn't support per-bit writes, data size will be rounded up to nearest byte.
		 *
		 * @param	data	Buffer to write the data from. Must have enough capacity to store @p count bits.
		 * @param	count	Number of bits to write.
		 * @return			Number of bits actually written.
		 *
		 * @note	Stream must be writeable.
		 */
		B3D_EXPORT virtual size_t WriteBits(const uint8_t* data, uint32_t count);

		/**
		 * Writes the provided narrow string to the steam. String is convered to the required encoding before being written.
		 *
		 * @param	string		String containing narrow characters to write, encoded as UTF8.
		 * @param	encoding	Encoding to convert the string to before writing.
		 */
		B3D_EXPORT virtual void WriteString(const String& string, StringEncoding encoding = StringEncoding::UTF8);

		/**
		 * Writes the provided wide string to the steam. String is convered to the required encoding before being written.
		 *
		 * @param	string		String containing wide characters to write, encoded as specified by platform for
		 * 						wide characters.
		 * @param	encoding	Encoding to convert the string to before writing.
		 */
		B3D_EXPORT virtual void WriteString(const WString& string, StringEncoding encoding = StringEncoding::UTF8);

		/**
		 * Returns a string containing the entire stream.
		 *
		 * @return	String data encoded as UTF-8.
		 *
		 * @note	This is a convenience method for text streams only, allowing you to retrieve a String object containing
		 *			all the data in the stream.
		 */
		B3D_EXPORT virtual String GetAsString();

		/**
		 * Returns a wide string containing the entire stream.
		 *
		 * @return	Wide string encoded as specified by current platform.
		 *
		 * @note	This is a convenience method for text streams only, allowing you to retrieve a WString object
		 *			containing all the data in the stream.
		 */
		B3D_EXPORT virtual WString GetAsWString();

		/** Skip a defined number of bytes. Returns the actual number of bytes skipped. */
		virtual size_t Skip(size_t count) = 0;

		/** Repositions the read or write cursor to the specified byte. Returns the actual byte the cursor has been placed at, in case end has been reached earlier*/
		virtual size_t Seek(size_t pos) = 0;

		/** Returns the current cursor byte offset from beginning. */
		virtual size_t Tell() const = 0;

		/**
		 * Aligns the read/write cursor to a byte boundary. @p count determines the alignment in bytes. Note the
		 * requested alignment might not be achieved if count > 1 and it would move the cursor past the capacity of the
		 * buffer, as the cursor will be clamped to buffer end regardless of alignment.
		 */
		B3D_EXPORT virtual void Align(uint32_t count = 1);

		/** Returns true if the stream has reached the end. */
		virtual bool Eof() const = 0;

		/** Returns the total size of the data to be read from the stream, or 0 if this is indeterminate for this stream. */
		size_t Size() const { return mSize; }

		/**
		 * Creates a copy of this stream. The clone covers all of the stream's data, with its own cursor at the start. The
		 * cursor of this stream doesn't change.
		 *
		 * @param	copyData	If true the internal stream data will be copied as well, otherwise it will just
		 *						reference the data from the original stream (in which case the caller must ensure the
		 *						original stream outlives the clone). This is not relevant for file streams.
		 *
		 * @note	Cloning a file stream yields an independent stream over the same file. The clone of a writable file
		 *			stream is not open and cannot be used, as opening it would truncate the file. The clone of a read-only
		 *			file stream that fails to open reports a size of zero.
		 */
		virtual TShared<DataStream> Clone(bool copyData = true) const = 0;

		/** Flushes the stream, writing any buffer data to the destination. Returns false if some error occurred and data was not written correctly. Does not need to be called if stream was just read from. */
		virtual bool Flush() = 0;

		/** Closes the stream. This makes further operations invalid. Executes a Flush() before closing, and passes the return value from Flush(). */
		virtual bool Close() = 0;

	protected:
		/**
		 * Reads up to @p byteCount bytes starting at @p offset, blocking the calling thread, without using or changing the
		 * cursor. Stops early at the end of the stream.
		 *
		 * @param	offset			Byte offset from the start of the stream.
		 * @param	outData			Receives the bytes. Must have room for @p byteCount bytes.
		 * @param	byteCount		Number of bytes to read.
		 * @param	outBytesRead	Number of bytes read, also when the read fails part way.
		 * @return					False if the read failed.
		 *
		 * @note	Thread safe.
		 */
		virtual bool TryReadAt(u64 offset, void* outData, size_t byteCount, size_t& outBytesRead) const = 0;

		B3D_EXPORT static const u32 kStreamTempSize;

		String mName;
		size_t mSize = 0;
	};

	/** Data stream for handling data from memory. Data is stored in a memory block that is either owned by the stream (freed when stream goes out of scope), or owned externally. */
	class MemoryDataStream : public DataStream
	{
	public:
		/**
		 * Initializes an empty memory stream. As data is written the stream will grow its internal memory storage
		 * automatically.
		 */
		B3D_EXPORT MemoryDataStream();

		/**
		 * Initializes a stream holding @p byteCount bytes of uninitialized data, to be filled through Data().
		 * If more bytes than that are written, the stream will grow its internal memory storage.
		 *
		 * @param	byteCount	Number of bytes the stream holds.
		 */
		B3D_EXPORT MemoryDataStream(size_t byteCount);

		/**
		 * Wrap an existing memory chunk in a stream.
		 *
		 * @param 	memory		Memory to wrap the data stream around.
		 * @param	size		Size of the memory chunk in bytes.
		 */
		B3D_EXPORT MemoryDataStream(void* memory, size_t size);

		/**
		 * Wrap an existing memory chunk in a stream, optionally transferring ownership of the memory to the stream.
		 *
		 * @param 	memory			Memory to wrap the data stream around. If ownership is taken it must have been
		 *							allocated using B3DAllocate().
		 * @param	size			Size of the memory chunk in bytes.
		 * @param	takeOwnership	If true the stream takes ownership of the memory and frees it (via B3DFree()) when
		 *							destroyed. If false the caller retains ownership and must ensure it outlives the stream.
		 */
		B3D_EXPORT MemoryDataStream(void* memory, size_t size, bool takeOwnership);

		/**
		 * Wrap an existing memory chunk in a stream, transferring ownership of the memory to the stream. The memory is
		 * released by invoking @p deleter, allowing it to originate from a custom allocator (e.g. a memory pool).
		 *
		 * @param 	memory		Memory to wrap the data stream around.
		 * @param	size		Size of the memory chunk in bytes.
		 * @param	deleter		Callable invoked with @p memory when the stream is destroyed or closed. Must not be null.
		 *
		 * @note	Since the stream doesn't know how to reallocate deleter-owned memory, such a stream has a fixed
		 *			capacity: writes past the end of the buffer are clamped, same as for streams that don't own their
		 *			memory.
		 */
		B3D_EXPORT MemoryDataStream(void* memory, size_t size, std::function<void(void*)> deleter);

		/**
		 * @copydoc	MemoryDataStream(void*, size_t, std::function<void(void*)>)
		 *
		 * @note	Convenience overload accepting any callable. Without it a plain function pointer would undergo a
		 *			standard pointer-to-bool conversion and silently resolve to the @p takeOwnership overload instead.
		 */
		template <typename DeleterType, typename = std::enable_if_t<std::is_invocable_v<DeleterType, void*> && !std::is_same_v<std::decay_t<DeleterType>, std::function<void(void*)>>>>
		MemoryDataStream(void* memory, size_t size, DeleterType&& deleter)
		{
			// Doesn't delegate to the overload above, as MSVC then fails to link with the class' virtual table from other libraries
			WrapMemory(memory, size, std::function<void(void*)>(std::forward<DeleterType>(deleter)));
		}

		/**
		 * Create a stream which pre-buffers the contents of another stream. Data is read from the other stream's current
		 * position to its end, advancing that position, so the new stream holds only the bytes that remained unread.
		 */
		B3D_EXPORT MemoryDataStream(const MemoryDataStream& other);

		/**
		 * Create a stream which pre-buffers the contents of another stream. Data is read from the other stream's current
		 * position to its end, advancing that position, so the new stream holds only the bytes that remained unread.
		 */
		B3D_EXPORT MemoryDataStream(const TShared<DataStream>& other);

		/** Inherits the data from the provided stream, invalidating the source stream. */
		B3D_EXPORT MemoryDataStream(MemoryDataStream&& other);
		B3D_EXPORT ~MemoryDataStream();

		B3D_EXPORT MemoryDataStream& operator=(const MemoryDataStream& other);
		B3D_EXPORT MemoryDataStream& operator=(MemoryDataStream&& other);

		/** Get a pointer to the start of the memory block this stream holds. */
		uint8_t* Data() const { return mData; }

		/** Get a pointer to the current position in the memory block this stream holds. */
		uint8_t* Cursor() const { return mCursor; }

		bool IsFile() const override { return false; }
		B3D_EXPORT size_t Read(void* data, size_t byteCount) const override;
		B3D_EXPORT size_t Write(const void* data, size_t byteCount) override;
		B3D_EXPORT size_t Skip(size_t byteCount) override;
		B3D_EXPORT size_t Seek(size_t position) override;
		B3D_EXPORT size_t Tell() const override;
		B3D_EXPORT bool Eof() const override;
		B3D_EXPORT TShared<DataStream> Clone(bool copyData = true) const override;
		bool Flush() override { return true; }
		B3D_EXPORT bool Close() override;

		/**
		 * Disowns the internal memory buffer, ensuring it wont be released when the stream goes out of scope.
		 * The caller becomes responsible for freeing the internal data buffer.
		 */
		uint8_t* DisownMemory()
		{
			mOwnsMemory = false;
			mDeleter = nullptr;
			return mData;
		}

	protected:
		B3D_EXPORT bool TryReadAt(u64 offset, void* outData, size_t byteCount, size_t& outBytesRead) const override;

		/** Makes the stream use @p memory, releasing it with @p deleter. The stream must not have a buffer yet. */
		B3D_EXPORT void WrapMemory(void* memory, size_t size, std::function<void(void*)> deleter);

		/** Reallocates the internal buffer making enough room for @p byteCount. */
		B3D_EXPORT void ReallocateBuffer(size_t byteCount);

		/** Detaches the stream from its current buffer, freeing it if owned, and resets the stream to its empty state. */
		B3D_EXPORT void ReleaseBuffer();

		/**
		 * Ensures the underlying buffer has enough space to store @p size bytes. This will be calculated starting from the current offset.
		 * If the new size exceeds current capacity and buffer supports resizing, it will be increased to fit the new size. If the buffer
		 * cannot be resized, the amount of bytes that fit into the current buffer will be returned by this method.
		 */
		B3D_EXPORT size_t EnsureEnoughSpace(size_t size);

		uint8_t* mData = nullptr;
		mutable uint8_t* mCursor = nullptr;
		uint8_t* mEnd = nullptr;
		size_t mCapacity = 0;

		bool mOwnsMemory = true;

		/** When set, releases the owned memory instead of the default allocator. Implies the buffer cannot be resized. */
		std::function<void(void*)> mDeleter;
	};

	/** Controls how a file is opened by FileSystem::OpenFile(). */
	enum class FileAccessFlag
	{
		Read = 1 << 0,  /**< File can be read from. */
		Write = 1 << 1, /**< File can be written to. */

		/**
		 * Opens the file for asynchronous reads via DataStream::ReadAsync(), enabling a native asynchronous path (e.g.
		 * overlapped IO on Windows) on platforms that support it. On other platforms ReadAsync() falls back to a
		 * synchronous implementation regardless. Intended to be combined with Read.
		 */
		Async = 1 << 2,

		/**
		 * Relaxes the exclusive sharing that a write-capable open normally takes. By default a write
		 * open is exclusive (no other handle to the same path is permitted) and a read-only open admits only other
		 * readers; this is what makes accidental concurrent access to the same file surface as a hard open error
		 * instead of silent corruption. Set this flag only for files that are *deliberately* shared with cooperating
		 * external processes - e.g. a log file that a CI harness tails at the same time the engine writes it.
		 * With this flag set other readers and writers may hold the same path open concurrently.
		 */
		Shared = 1 << 3,

		/**
		 * Bypasses the OS file cache, if the file system supports it. Use with Read and optionally Async for large,
		 * infrequently read regions. Cannot be combined with Write or Shared. Reads accept any offset, size and
		 * destination, but sector-aligned reads into aligned memory avoid a copy on supported platforms.
		 */
		Unbuffered = 1 << 4
	};

	using FileAccessFlags = Flags<FileAccessFlag>;
	B3D_FLAGS_OPERATORS(FileAccessFlag)

	/** @} */
} // namespace b3d
