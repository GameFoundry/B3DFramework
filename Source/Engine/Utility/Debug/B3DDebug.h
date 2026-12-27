//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Debug/B3DLog.h"

namespace b3d
{
	class Log;

	/** @addtogroup Debug
	 *  @{
	 */

	/** Type of the log that will be saved. */
	enum class SavedLogType
	{
		HTML = 0,
		Textual = 1
	};

	/**
	 * Utility class providing various debug functionality.
	 *
	 * @note	Thread safe.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Debug), Singleton(GetDebug)) Debug
	{
	public:
		B3D_EXPORT Debug();
		B3D_EXPORT ~Debug();

		/**
		 * Logs a new message.
		 *
		 * @param	message			The message describing the log entry.
		 * @param	verbosity		Verbosity of the message, determining its importance.
		 * @param	categoryName	Category of the message, determining which system is it relevant to.
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT void Log(String message, LogVerbosity verbosity, String categoryName);

		/**
		 * Removes all log entries for a specific category and/or verbosity level.
		 *
		 * @param	categoryName	Name of the category to clear. Specify null to clear all categories.
		 * @param	verbosity		Verbosity level to clear.
		 */
		B3D_SCRIPT_EXPORT()
		void ClearLog(const String& categoryName, LogVerbosity verbosity = LogVerbosity::Any) { return mLog.Clear(categoryName, verbosity); }

		/** Returns all existing log entries. */
		B3D_SCRIPT_EXPORT(Property(Getter), ExportName(LogEntries))
		Vector<LogEntry> GetLogEntries() { return mLog.GetEntries(); }

		/** Retrieves the Log used by the Debug instance. */
		class Log& GetLog() { return mLog; }

		/** Converts raw pixels into a BMP image and saves it as a file */
		B3D_EXPORT void WriteAsBmp(u8* rawPixels, u32 bytesPerPixel, u32 width, u32 height, const Path& filePath, bool overwrite = true) const;

		/**
		 * Saves a log about the current state of the application to the specified location.
		 *
		 * @param	path	Absolute path to the log filename.
		 * @param   type    Format of the saved log.
		 */
		B3D_EXPORT void SaveLog(const Path& path, SavedLogType type = SavedLogType::HTML) const;

		/**
		 * Saves a log about the current state of the application to the specified location as a HTML file.
		 *
		 * @param	path	Absolute path to the log filename.
		 */
		B3D_EXPORT void SaveHtmlLog(const Path& path) const;

		/**
		 * Saves a log about the current state of the application to the specified location as a text file.
		 *
		 * @param	path	Absolute path to the log filename.
		 */
		B3D_EXPORT void SaveTextLog(const Path& path) const;

		/**
		 * Triggered when a new entry in the log is added.
		 *
		 * @note	Main thread only.
		 */
		B3D_SCRIPT_EXPORT()
		Event<void(const LogEntry&)> OnLogEntryAdded;

		/**
		 * Triggered whenever one or multiple log entries were added or removed. Triggers only once per frame.
		 *
		 * @note	Main thread only.
		 */
		B3D_SCRIPT_EXPORT()
		Event<void()> OnLogModified;

		/** Synchronous filter on the logging thread. Return true to suppress all output, including history and tracing. */
		void SetLogCallback(
			std::function<bool(const String& message, LogVerbosity verbosity, const char* categoryName)> callback)
		{
			RecursiveLock lock(mCallbackMutex);
			mCustomLogCallback = std::move(callback);
			mHasCallback.store((bool)mCustomLogCallback, std::memory_order_release);
		}

	public: // ***** INTERNAL ******
		/** @name Internal
		 *  @{
		 */

		/**
		 * Triggers callbacks that notify external code that a log entry was added.
		 *
		 * @note	Main thread only.
		 */
		B3D_EXPORT void TriggerCallbacksInternal();

		/** When enabled, non-fatal entries wait for an explicit Log::Flush() call. Disabling it flushes pending entries. */
		B3D_EXPORT void SetLogRequiresExplicitFlush(bool requiresExplicitFlush);

#if B3D_PROFILING_ENABLED
		/** Signals that fatal output must be flushed before termination. Runs on the reporting thread. */
		Event<void()> OnFatalLog;
#endif

		/** @} */
	private:
		u64 mLogHash = 0;
		class Log mLog;
		std::atomic<bool> mLogRequiresExplicitFlush{false};
		std::atomic<bool> mHasCallback{false};
		RecursiveMutex mCallbackMutex;
		std::function<bool(const String& message, LogVerbosity verbosity, const char* categoryName)> mCustomLogCallback;
	};

	/** Returns the Debug class singleton. */
	B3D_EXPORT Debug& GetDebug();

#ifndef B3D_LOG_VERBOSITY
#	if B3D_DEBUG
#		define B3D_LOG_VERBOSITY LogVerbosity::Log
#	else
#		define B3D_LOG_VERBOSITY LogVerbosity::Warning
#	endif
#endif

/** Defines a new log category to use with B3D_LOG. A matching call to B3D_LOG_CATEGORY must be done in the implementation file. */
#define B3D_LOG_CATEGORY_EXTERN(Name, DefaultRunTimeVerbosity)											\
	extern struct LogCategory##Name : public b3d::LogCategory<b3d::LogVerbosity::DefaultRunTimeVerbosity> \
	{																									\
		B3D_FORCEINLINE LogCategory##Name()																\
			: LogCategory(#Name) {}																		\
	} LogCategory##Name##Instance;

/** Defines a new log category to use with B3D_LOG. A matching call to B3D_LOG_CATEGORY_EXTERN must be done in the header file. */
#define B3D_LOG_CATEGORY(Name) LogCategory##Name LogCategory##Name##Instance;

/** Defines a new log category to use with B3D_LOG. Can only be used in implementation files. Category is only valid for a single implementation file. */
#define B3D_LOG_CATEGORY_STATIC(Name, DefaultRunTimeVerbosity)												\
	static  struct LogCategory##Name : public b3d::LogCategory<b3d::LogVerbosity::DefaultRunTimeVerbosity>	\
	{																										\
		B3D_FORCEINLINE LogCategory##Name()																	\
			: LogCategory(#Name) {}																			\
	} LogCategory##Name##Instance;

#define B3D_LOG_STRINGIFY_INTERNAL(value) #value
#define B3D_LOG_STRINGIFY(value) B3D_LOG_STRINGIFY_INTERNAL(value)

#define B3D_LOG(Verbosity, Category, Message, ...)                                                                                                                                                                           \
	do                                                                                                                                                                                                                       \
	{                                                                                                                                                                                                                        \
		using namespace ::b3d;                                                                                                                                                                                                \
		if((i32)LogVerbosity::Verbosity <= (i32)LogCategory##Category::kCompileTimeVerbosity && !LogCategory##Category##Instance.IsVerbositySupressed(LogVerbosity::Verbosity))                                              \
		{                                                                                                                                                                                                                    \
			GetDebug().Log(StringUtility::Format(Message "\n\t\t in ", ##__VA_ARGS__) + __PRETTY_FUNCTION__ + " [" __FILE__ ":" B3D_LOG_STRINGIFY(__LINE__) "]\n", LogVerbosity::Verbosity, LogCategory##Category##Instance.GetName());	 \
		}                                                                                                                                                                                                                    \
		if constexpr ((i32)LogVerbosity::Verbosity == (i32)LogVerbosity::Fatal)                                                                                                                                              \
		{                                                                                                                                                                                                                    \
			GetCrashHandler().ReportCrash(LogCategory##Category##Instance.GetName(), "Fatal error - see log for details", __PRETTY_FUNCTION__, __FILE__, __LINE__);                                                          \
			PlatformUtility::Terminate(true);                                                                                                                                                                                \
		}                                                                                                                                                                                                                    \
	}                                                                                                                                                                                                                        \
	while(0)

	// Same as B3D_LOG, except Message is expected to be String rather than const char*.
#define B3D_LOG_STRING(Verbosity, Category, Message, ...)                                                                                                                                                                           \
	do                                                                                                                                                                                                                       \
	{                                                                                                                                                                                                                        \
		using namespace ::b3d;                                                                                                                                                                                                \
		if((i32)LogVerbosity::Verbosity <= (i32)LogCategory##Category::kCompileTimeVerbosity && !LogCategory##Category##Instance.IsVerbositySupressed(LogVerbosity::Verbosity))                                              \
		{                                                                                                                                                                                                                    \
			GetDebug().Log(StringUtility::Format(Message + "\n\t\t in ", ##__VA_ARGS__) + __PRETTY_FUNCTION__ + " [" __FILE__ ":" B3D_LOG_STRINGIFY(__LINE__) "]\n", LogVerbosity::Verbosity, LogCategory##Category##Instance.GetName());	 \
		}                                                                                                                                                                                                                    \
		if constexpr ((i32)LogVerbosity::Verbosity == (i32)LogVerbosity::Fatal)                                                                                                                                              \
		{                                                                                                                                                                                                                    \
			GetCrashHandler().ReportCrash(LogCategory##Category##Instance.GetName(), "Fatal error - see log for details", __PRETTY_FUNCTION__, __FILE__, __LINE__);                                                          \
			PlatformUtility::Terminate(true);                                                                                                                                                                                \
		}                                                                                                                                                                                                                    \
	}                                                                                                                                                                                                                        \
	while(0)

	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogUncategorized, Log)
	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogFileSystem, Log)
	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogRTTI, Log)
	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogGeneric, Log)
	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogPlatform, Log)
	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogSerialization, Log)
	B3D_EXPORT B3D_LOG_CATEGORY_EXTERN(LogUnitTest, Log)

	// Ensure that our ensure macro implementation is correctly not inlined on MSVC
	template <typename ReturnType = void, class Function>
	ReturnType B3D_FORCENOINLINE B3D_CODE_SECTION(".debug.") ExecuteEnsureCallback(Function&& function)
	{
		return function();
	}

	/**
	 * Logs an error about a failed ensure check, together with its location.
	 *
	 * @param	message		Message describing the failure. Can be empty.
	 * @param	function	Name of the function containing the check.
	 * @param	file		Path to the file containing the check.
	 * @param	line		Line the check is on.
	 * @return				True if the caller should break into the debugger.
	 */
	B3D_EXPORT bool ReportEnsureFailure(const String& message, const char* function, const char* file, u32 line);

	// Ensure macros evaluate the expression exactly once and return its result in all build types, but failures are only reported in
	// development builds
#if B3D_BUILD_TYPE_DEVELOPMENT
	#define B3D_ENSURE_BREAK() ([]() { B3D_BREAK(); }(), false)

	// Evaluates to true only the first time it's executed
	#define B3D_ENSURE_IS_FIRST_FAILURE() \
		(::b3d::ExecuteEnsureCallback<bool>([]() B3D_FORCENOINLINE B3D_CODE_SECTION(".debug.") { \
			static std::atomic<bool> sHasFailureBeenReported{false}; \
			return !sHasFailureBeenReported.exchange(true); }))

	#define B3D_ENSURE_REPORT() ::b3d::ReportEnsureFailure(::b3d::StringUtility::kBlank, __PRETTY_FUNCTION__, __FILE__, __LINE__)

	// Message is formatted in a separate function so the formatting code isn't inlined at the location of the check
	#define B3D_ENSURE_REPORT_LOG(InFormat, ...) \
		::b3d::ReportEnsureFailure(::b3d::ExecuteEnsureCallback<::b3d::String>([&]() B3D_FORCENOINLINE B3D_CODE_SECTION(".debug.") { \
			return ::b3d::StringUtility::Format(InFormat, ##__VA_ARGS__); }), __PRETTY_FUNCTION__, __FILE__, __LINE__)

	#define B3D_ENSURE(InExpression) (B3D_LIKELY(!!(InExpression)) || (B3D_ENSURE_REPORT() && B3D_ENSURE_BREAK()))
	#define B3D_ENSURE_LOG(InExpression, InFormat, ...) (B3D_LIKELY(!!(InExpression)) || (B3D_ENSURE_REPORT_LOG(InFormat, ##__VA_ARGS__) && B3D_ENSURE_BREAK()))
	#define B3D_ENSURE_ONCE(InExpression) (B3D_LIKELY(!!(InExpression)) || (B3D_ENSURE_IS_FIRST_FAILURE() && B3D_ENSURE_REPORT() && B3D_ENSURE_BREAK()))
	#define B3D_ENSURE_ONCE_LOG(InExpression, InFormat, ...) (B3D_LIKELY(!!(InExpression)) || (B3D_ENSURE_IS_FIRST_FAILURE() && B3D_ENSURE_REPORT_LOG(InFormat, ##__VA_ARGS__) && B3D_ENSURE_BREAK()))
#else
	#define B3D_ENSURE(InExpression) (!!(InExpression))
	#define B3D_ENSURE_LOG(InExpression, ...) (!!(InExpression))
	#define B3D_ENSURE_ONCE(InExpression) (!!(InExpression))
	#define B3D_ENSURE_ONCE_LOG(InExpression, ...) (!!(InExpression))
#endif


	/** @} */
} // namespace b3d
