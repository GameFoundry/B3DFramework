//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "FileSystem/B3DFileSystem.h"
#include "FileSystem/B3DDataStream.h"
#include "Debug/B3DDebug.h"
#include "Utility/B3DUUID.h"

using namespace b3d;

u32 FileSystem::mReferenceCount = 0;
bool FileSystem::mIsShutDown = false;

void FileSystem::StartUp()
{
	if(mIsShutDown)
		B3D_LOG(Fatal, LogFileSystem, "Cannot restart filesystem services after final shutdown.");

	if(mReferenceCount++ == 0)
		PlatformStartUp();
}

void FileSystem::ShutDown()
{
	if(mReferenceCount == 0)
		B3D_LOG(Fatal, LogFileSystem, "Filesystem shutdown requires a matching startup.");

	if(--mReferenceCount == 0)
	{
		PlatformShutDown();
		mIsShutDown = true;
	}
}

TShared<DataStream> FileSystem::OpenFile(const Path& fullPath, FileAccessFlags access)
{
	if(!Exists(fullPath) || !IsFile(fullPath))
	{
		B3D_LOG(Warning, LogFileSystem, "Failed to open file at path '{0}'. File doesn't exist.", fullPath);
		return nullptr;
	}

	return CreateFileStream(fullPath, access);
}

TShared<DataStream> FileSystem::CreateAndOpenFile(const Path& fullPath, FileAccessFlags access)
{
	return CreateFileStream(fullPath, access);
}

bool FileSystem::Copy(const Path& oldPath, const Path& newPath, bool overwriteExisting)
{
	Stack<std::tuple<Path, Path>> todo;
	todo.push(std::make_tuple(oldPath, newPath));

	bool anyFailed = false;
	while(!todo.empty())
	{
		auto current = todo.top();
		todo.pop();

		Path sourcePath = std::get<0>(current);
		if(!FileSystem::Exists(sourcePath))
			continue;

		bool srcIsFile = FileSystem::IsFile(sourcePath);
		Path destinationPath = std::get<1>(current);
		bool destExists = FileSystem::Exists(destinationPath);

		if(destExists)
		{
			if(FileSystem::IsFile(destinationPath))
			{
				if(overwriteExisting)
				{
					if(!FileSystem::Remove(destinationPath))
						anyFailed = true;
				}
				else
				{
					B3D_LOG(Warning, LogFileSystem, "Copy operation failed because another file already exists at the new path: \"{0}\"", destinationPath);
					anyFailed = true;
					continue;
				}
			}
		}

		if(srcIsFile)
		{
			if(!FileSystem::CopyFile(sourcePath, destinationPath))
				anyFailed = true;
		}
		else
		{
			if(!destExists)
			{
				if(!FileSystem::CreateFolder(destinationPath))
				{
					anyFailed = true;
					continue;
				}
			}

			Vector<Path> files;
			Vector<Path> directories;
			GetChildren(sourcePath, files, directories);

			for(auto& file : files)
			{
				Path fileDestPath = destinationPath;
				fileDestPath.Append(file.GetTail());

				todo.push(std::make_tuple(file, fileDestPath));
			}

			for(auto& dir : directories)
			{
				Path dirDestPath = destinationPath;
				dirDestPath.Append(dir.GetTail());

				todo.push(std::make_tuple(dir, dirDestPath));
			}
		}
	}

	return !anyFailed;
}

bool FileSystem::Remove(const Path& path, bool recursively)
{
	if(!FileSystem::Exists(path))
		return true;

	bool anyFailed = false;
	if(recursively && IsFolder(path))
	{
		Vector<Path> files;
		Vector<Path> directories;

		GetChildren(path, files, directories);

		for(auto& file : files)
		{
			if(!Remove(file, false))
				anyFailed = true;
		}

		for(auto& dir : directories)
		{
			if(!Remove(dir, true))
				anyFailed = true;
		}
	}

	return FileSystem::RemoveFile(path) && !anyFailed;
}

bool FileSystem::Move(const Path& oldPath, const Path& newPath, bool overwriteExisting)
{
	if(!FileSystem::Exists(oldPath))
	{
		B3D_LOG(Error, LogFileSystem, "Move operation failed because there is no file or folder at the old path: \"{0}\"", oldPath);
		return false;
	}

	if(oldPath.Equals(newPath, true))
		return true;

	if(!FileSystem::Exists(newPath))
		return FileSystem::MoveFile(oldPath, newPath);

	if(!overwriteExisting)
	{
		B3D_LOG(Warning, LogFileSystem, "Move operation failed because another file already exists at the new path: \"{0}\"", newPath);
		return false;
	}

	// Rename the existing file or folder instead of removing it, so it can be put back if the move fails
	const Path backupPath = Path::Combine(newPath.GetParent(), Path(newPath.GetTail() + "." + UUIDGenerator::GenerateRandom().ToString() + ".backup"));
	if(!FileSystem::MoveFile(newPath, backupPath))
		return false;

	// Renaming the new path also takes away the old one if both are the same file, or if the old one is inside of the new one
	const bool isOldPathMissing = !FileSystem::Exists(oldPath);
	if(!isOldPathMissing && FileSystem::MoveFile(oldPath, newPath))
	{
		if(!FileSystem::Remove(backupPath))
			B3D_LOG(Warning, LogFileSystem, "Failed to remove \"{0}\", which holds the replaced contents of \"{1}\".", backupPath, newPath);

		return true;
	}

	// A failed move to another file system can leave an incomplete copy behind
	if(FileSystem::Exists(newPath))
		FileSystem::Remove(newPath);

	if(!FileSystem::MoveFile(backupPath, newPath))
	{
		B3D_LOG(Error, LogFileSystem, "Failed to restore \"{0}\". Its previous contents are at \"{1}\".", newPath, backupPath);
		return false;
	}

	if(!isOldPathMissing)
		return false;

	// Paths that differ only in letter case are the same file on some file systems, which the restore has just renamed
	if(oldPath == newPath)
		return true;

	B3D_LOG(Error, LogFileSystem, "Move operation failed because \"{0}\" is inside of \"{1}\".", oldPath, newPath);
	return false;
}

Path FileSystem::ResolveSourceTreePath(const Path& path)
{
	if(Exists(path))
		return path;

	const Path hostRoot = GetHostFileSystemRoot();
	if(hostRoot.IsEmpty())
		return path;

	return Path(hostRoot.ToString() + path.ToString());
}

Mutex FileScheduler::mMutex;
