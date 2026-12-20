//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DGpuResourceData.h"
#include "RTTI/B3DGpuResourceDataRTTI.h"

using namespace b3d;

GpuResourceData::GpuResourceData(const GpuResourceData& copy)
	: mData(copy.GetData())
{ }

GpuResourceData::~GpuResourceData()
{
	FreeInternalBuffer();
}

GpuResourceData& GpuResourceData::operator=(const GpuResourceData& rhs)
{
	if(this != &rhs && mData != rhs.mData)
	{
		FreeInternalBuffer();

		mData = rhs.GetData();
		mOwnsData = false;
	}

	return *this;
}

void GpuResourceData::SetData(TUnique<u8[]>& data)
{
	if(!B3D_ENSURE(!IsLocked()))
		return;

	FreeInternalBuffer();

	mData = data.release();
	mOwnsData = true;
}

void GpuResourceData::AllocateInternalBuffer()
{
	AllocateInternalBuffer(GetInternalBufferSize());
}

void GpuResourceData::AllocateInternalBuffer(u32 size)
{
	if(!B3D_ENSURE(!IsLocked()))
		return;

	FreeInternalBuffer();

	mData = (u8*)B3DAllocate(size);
	mOwnsData = true;
}

void GpuResourceData::FreeInternalBuffer()
{
	B3D_ENSURE(!IsLocked());

	if(mData == nullptr || !mOwnsData)
		return;

	B3DFree(mData);
	mData = nullptr;
	mOwnsData = false;
}

void GpuResourceData::SetExternalBuffer(u8* data)
{
	if(!B3D_ENSURE(!IsLocked()))
		return;

	FreeInternalBuffer();

	mData = data;
	mOwnsData = false;
}

bool GpuResourceData::Lock(Access access) const
{
	if(access == Access::Write)
	{
		i32 expected = 0;
		return mAccessCount.compare_exchange_strong(expected, -1);
	}

	i32 count = mAccessCount.load();
	while(count >= 0)
	{
		if(mAccessCount.compare_exchange_weak(count, count + 1))
			return true;
	}

	return false;
}

void GpuResourceData::Unlock() const
{
	const i32 count = mAccessCount.load();
	if(!B3D_ENSURE(count != 0))
		return;

	if(count == -1)
		mAccessCount.store(0);
	else
		mAccessCount.fetch_sub(1);
}

/************************************************************************/
/* 								SERIALIZATION                      		*/
/************************************************************************/

RTTIType* GpuResourceData::GetRttiStatic()
{
	return GpuResourceDataRTTI::Instance();
}

RTTIType* GpuResourceData::GetRtti() const
{
	return GpuResourceData::GetRttiStatic();
}
