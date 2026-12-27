//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Utility/B3DModule.h"

namespace b3d
{
	namespace
	{
		struct ModuleStateEntry
		{
			String Name;
			ModuleState State;
			ModuleStateEntry* Next = nullptr;
		};
	} // namespace

	ModuleState& ModuleState::FindOrCreate(const char* moduleName)
	{
		// Neither the mutex nor the entries are ever freed, as static destructors can still query modules while the process exits
		static Mutex& mutex = *B3DNew<Mutex>();
		static ModuleStateEntry* firstEntry = nullptr;

		Lock lock(mutex);
		for(ModuleStateEntry* entry = firstEntry; entry != nullptr; entry = entry->Next)
		{
			if(entry->Name == moduleName)
				return entry->State;
		}

		ModuleStateEntry* const newEntry = B3DNew<ModuleStateEntry>();
		newEntry->Name = moduleName; // Copied, as the library that provided the name can unload
		newEntry->Next = firstEntry;
		firstEntry = newEntry;

		return newEntry->State;
	}
} // namespace b3d
