//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Threading/B3DThreadEventQueue.h"

namespace b3d
{
	/** @addtogroup Debug
	 *  @{
	 */

	/** Represents verbosity level at which a specific log message will be displayed. */
	enum class B3D_SCRIPT_EXPORT(DocumentationGroup(Debug)) LogVerbosity
	{
		/** Fatal error happened that application cannot recover from and will crash. */
		Fatal,
		/** An error happened that will not result in an immediate crash but may cause serious problems. */
		Error,
		/** Something went wrong but the application will not crash, although invalid behaviour might be observed. */
		Warning,
		/** An informational message will be logged, can be used for debugging and tracing. */
		Info,
		/** Same as Info, but the message will only be logged to the log file and not any console output. */
		Log,
		/**
		 * Messages that can provide additional information and warnings, but are too spammy to be displayed under normal
		 * circumstances.
		 */
		Verbose,
		/** Same as Verbose, but for even spammier messages. */
		VeryVerbose,
		/** Meta-type encompassing all verbosity types. Should not be used for logging directly. */
		Any
	};

	/** A single log entry, containing a message and a channel the message was recorded on. */
	class B3D_SCRIPT_EXPORT(ExportAsStruct(true), DocumentationGroup(Debug)) LogEntry
	{
	public:
		LogEntry() = default;

		B3D_SCRIPT_EXPORT(Exclude(true))
		B3D_EXPORT LogEntry(String message, LogVerbosity verbosity, String categoryName);

		String Message;
		LogVerbosity Verbosity = LogVerbosity::Info;
		String CategoryName;
		u64 LocalTime = 0; /**< Local time of message */

		B3D_SCRIPT_EXPORT(Exclude(true))
		u64 Timestamp = 0; /**< Monotonic time of the message, in nanoseconds. */
		B3D_SCRIPT_EXPORT(Exclude(true))
		u64 ThreadId = 0; /**< Identifies the thread that logged the message. */
	};

	/** Base class for all log categories. */
	struct LogCategoryBase
	{
	public:
		B3D_EXPORT LogCategoryBase(const char* name, LogVerbosity defaultMaximumVerbosity);
		B3D_EXPORT ~LogCategoryBase();

		/** Returns the name of the category. */
		const char* GetName() const { return mName; }

		/** Determines the maximum verbosity reported by this category. Verbosity levels higher than this will not be reported. */
		LogVerbosity GetMaximumVerbosity() const { return mMaximumVerbosity; }

		/** Returns true is the provided verbosity suppressed for this category. */
		bool IsVerbositySupressed(LogVerbosity verbosity)
		{
			return (u32)verbosity > (u32)mMaximumVerbosity.load(std::memory_order_relaxed);
		}

	private:
		friend class Log;

		/** @copydoc GetMaximumVerbosity */
		void SetMaximumVerbosity(LogVerbosity maximumVerbosity) { mMaximumVerbosity = maximumVerbosity; }

		const char* mName;
		std::atomic<LogVerbosity> mMaximumVerbosity;
	};

	/** Templated base class for a category with some particular default verbosity. */
	template <LogVerbosity DefaultRunTimeVerbosity, LogVerbosity CompileTimeVerbosity = LogVerbosity::Any>
	struct LogCategory : public LogCategoryBase
	{
		static constexpr LogVerbosity kCompileTimeVerbosity = CompileTimeVerbosity;

		B3D_FORCEINLINE LogCategory(const char* name)
			: LogCategoryBase(name, DefaultRunTimeVerbosity)
		{ }
	};

	/**
	 * Used for logging messages. Messages can be categorized and filtered by verbosity, the log can be saved to a file
	 * and send out callbacks when a new message is added.
	 *
	 * @note	Thread safe.
	 */
	class Log
	{
	public:
		Log() = default;
		B3D_EXPORT ~Log();

		/**
		 * Logs a new message.
		 *
		 * @param	message			The message describing the log entry.
		 * @param	verbosity		Verbosity of the message, determining its importance.
		 * @param	categoryName	Category of the message, determining which system is it relevant to.
		 */
		B3D_EXPORT void LogMessage(String message, LogVerbosity verbosity, String categoryName);

		/** Publishes queued entries to output destinations. Main-thread callbacks remain deferred until the next frame. */
		B3D_EXPORT void Flush();

		/** Removes all log entries. */
		B3D_EXPORT void Clear();

		/**
		 * Removes all log entries for a specific category and/or verbosity level.
		 *
		 * @param	categoryName	Name of the category to clear. Specify empty string to clear all categories.
		 * @param	verbosity		Verbosity level to clear.
		 */
		B3D_EXPORT void Clear(const String& categoryName, LogVerbosity verbosity = LogVerbosity::Any);

		/** Returns all existing log entries. */
		B3D_EXPORT Vector<LogEntry> GetEntries() const;

		/**
		 * Returns the latest unread entry from the log queue, and removes the entry from the unread entries list.
		 *
		 * @param	outEntry	Entry that was retrieved, or undefined if no entries exist.
		 * @return				True if an unread entry was retrieved, false otherwise.
		 */
		B3D_EXPORT bool GetUnreadEntry(LogEntry& outEntry);

		/**
		 * Returns the last available log entry.
		 *
		 * @param	outEntry	Entry that was retrieved, or undefined if no entries exist.
		 * @return				True if an entry was retrieved, false otherwise.
		 */
		B3D_EXPORT bool GetLastEntry(LogEntry& outEntry);

		/**
		 * Returns a hash value that is modified whenever entries in the log change. This can be used for
		 * checking for changes by external systems.
		 */
		u64 GetHash() const { return mHash; }

		/** Changes the maximum verbosity for a particular log category. Verbosity levels higher than specified verbosity will not be logged. */
		B3D_EXPORT static void SetCategoryMaximumVerbosity(const char* name, LogVerbosity maximumVerbosity);

		/**
		 * @name Internal
		 * @{
		 */

		/** Called on the collecting thread before an entry becomes readable. Do not call back into this log. */
		mutable Event<void(const LogEntry&)> OnEntryCollected;

		/** Registers the new category object. */
		B3D_EXPORT static void RegisterCategory(LogCategoryBase& category);

		/** Unregisters an existing category object. */
		B3D_EXPORT static void UnregisterCategory(LogCategoryBase& category);

		/** @} */

	private:
		friend class Debug;

		/** Returns a modifyable map containing all the log categories. */
		static UnorderedMultimap<const char*, LogCategoryBase*>& GetCategoriesMap();

		/** Returns all log entries, including those marked as unread. */
		Vector<LogEntry> GetAllEntries() const;

		/** Merges published entries into the unread list. Requires mMutex. */
		void Collect() const;

		Vector<LogEntry> mEntries;
		mutable TThreadEventQueue<LogEntry> mPending;
		mutable Vector<LogEntry> mCollected;
		mutable Queue<LogEntry> mUnreadEntries;
		std::atomic<u64> mHash{0};

		mutable RecursiveMutex mMutex;
	};

	/** @} */
} // namespace b3d
