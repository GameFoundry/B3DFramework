//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Debug/B3DDebug.h"

namespace b3d
{
	/** @addtogroup System
	 *  @{
	 */

	/** Lifetime state of a single module, shared by all libraries in the process. Can only be accessed through Module. */
	class ModuleState
	{
		template <class T>
		friend class Module;

		/**
		 * Returns the state of the module with the specified name. If the name wasn't used before, the returned state is that of a module that
		 * was never started. The reference remains valid until the process exits.
		 *
		 * @param	moduleName	Name that identifies the module. Must be the same in all libraries, and unique to the module.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT static ModuleState& FindOrCreate(const char* moduleName);

		void* mInstance = nullptr;
		bool mIsStartedUp = false; /**< True once the module was started. Stays true after it is shut down. */
		bool mIsDestroyed = false; /**< True while the module is shut down. Reset when it is started again. */
	};

	/**
	 * Represents one engine module. Essentially it is a specialized type of singleton. Module must be manually started up
	 * and shut down before and after use.
	 *
	 * @note	Modules are identified by the full name of @p T, which must be unique in the process. Types with the same name in different
	 *			libraries share one instance, so don't use types from anonymous namespaces.
	 */
	template <class T>
	class Module
	{
	public:
		/**
		 * Returns a reference to the module instance. Module has to have been started up first otherwise an exception will
		 * be thrown.
		 */
		static T& Instance()
		{
			return *InstancePtr();
		}

		/**
		 * Returns a pointer to the module instance. Module has to have been started up first otherwise an exception will
		 * be thrown.
		 */
		static T* InstancePtr()
		{
			const ModuleState& state = GetState();
			if(!state.mIsStartedUp)
				B3D_LOG(Fatal, LogGeneric, "Trying to access a module but it hasn't been started up yet.");

			if(state.mIsDestroyed)
				B3D_LOG(Fatal, LogGeneric, "Trying to access a destroyed module.");

			return static_cast<T*>(state.mInstance);
		}

		/** Constructs and starts the module using the specified parameters. A module that was shut down can be started again. */
		template <class... Args>
		static void StartUp(Args&&... args)
		{
			ModuleState& state = GetState();
			if(state.mIsStartedUp && !state.mIsDestroyed)
				B3D_LOG(Fatal, LogGeneric, "Trying to start an already started module.");

			T* const instance = B3DNew<T>(std::forward<Args>(args)...);
			state.mInstance = instance;
			state.mIsStartedUp = true;
			state.mIsDestroyed = false;

			((Module*)instance)->OnStartUp();
		}

		/**
		 * Constructs and starts a specialized type of the module. Provided type must derive from type the Module is
		 * initialized with. A module that was shut down can be started again.
		 */
		template <class SubType, class... Args>
		static void StartUp(Args&&... args)
		{
			static_assert(std::is_base_of<T, SubType>::value, "Provided type is not derived from type the Module is initialized with.");

			ModuleState& state = GetState();
			if(state.mIsStartedUp && !state.mIsDestroyed)
				B3D_LOG(Fatal, LogGeneric, "Trying to start an already started module.");

			T* const instance = B3DNew<SubType>(std::forward<Args>(args)...);
			state.mInstance = instance;
			state.mIsStartedUp = true;
			state.mIsDestroyed = false;

			((Module*)instance)->OnStartUp();
		}

		/** Shuts down this module and frees any resources it is using. */
		static void ShutDown()
		{
			ModuleState& state = GetState();
			if(state.mIsDestroyed)
				B3D_LOG(Fatal, LogGeneric, "Trying to shut down an already shut down module.");

			if(!state.mIsStartedUp)
				B3D_LOG(Fatal, LogGeneric, "Trying to shut down a module which was never started.");

			T* const instance = static_cast<T*>(state.mInstance);
			((Module*)instance)->OnShutDown();

			B3DDelete(instance);
			state.mIsDestroyed = true;
		}

		/** Query if the module has been started. */
		static bool IsStarted()
		{
			const ModuleState& state = GetState();
			return state.mIsStartedUp && !state.mIsDestroyed;
		}

	protected:
		Module() = default;

		virtual ~Module() = default;

		/*
		 * The notion of copying or moving a singleton is rather nonsensical.
		 */
		Module(Module&&) = delete;
		Module(const Module&) = delete;
		Module& operator=(Module&&) = delete;
		Module& operator=(const Module&) = delete;

		/**
		 * Override if you want your module to be notified once it has been constructed and started.
		 *
		 * @note	Useful when your module is polymorphic and you cannot perform some implementation specific
		 *			initialization in constructor itself.
		 */
		virtual void OnStartUp() {}

		/**
		 * Override if you want your module to be notified just before it is deleted.
		 *
		 * @note	Useful when your module is polymorphic and you might want to perform some kind of clean up perhaps
		 *			overriding that of a base class.
		 */
		virtual void OnShutDown() {}

		/**
		 * Checks has the Module been shut down.
		 *
		 * @note	If module was never even started, this will return false.
		 */
		static bool IsDestroyed() { return GetState().mIsDestroyed; }

	private:
		/** Returns the state of this module. */
		static ModuleState& GetState()
		{
			// Every library that uses the module has its own copy of this variable, so it only caches a pointer to the shared state
			static std::atomic<ModuleState*> cachedState{nullptr};

			ModuleState* state = cachedState.load(std::memory_order_acquire);
			if(state == nullptr)
			{
				state = &ModuleState::FindOrCreate(__PRETTY_FUNCTION__);
				cachedState.store(state, std::memory_order_release);
			}

			return *state;
		}
	};

	/** @} */
} // namespace b3d
