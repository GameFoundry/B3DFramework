//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DVulkanGpuQueue.h"
#include "B3DVulkanGpuCommandBuffer.h"
#include "B3DIVulkanRenderWindowSurface.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "B3DVulkanSwapChain.h"
#include "B3DVulkanFramebuffer.h"
#include "B3DVulkanTexture.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "Profiling/B3DRenderStats.h"

using namespace b3d;
using namespace b3d::render;

void VulkanGpuQueue::SubmitWorkBuffer::AddWait(VkSemaphore semaphore, u64 value, VkPipelineStageFlags stages)
{
	WaitSemaphores.Add(semaphore);
	WaitValues.Add(value);
	WaitStages.Add(stages);
}

void VulkanGpuQueue::SubmitWorkBuffer::AddSignal(VkSemaphore semaphore, u64 value)
{
	SignalSemaphores.Add(semaphore);
	SignalValues.Add(value);
}

void VulkanGpuQueue::SubmitWorkBuffer::Clear()
{
	WaitSemaphores.Clear();
	WaitValues.Clear();
	WaitStages.Clear();
	SignalSemaphores.Clear();
	SignalValues.Clear();
	CommandBuffers.Clear();
}

VulkanGpuQueue::VulkanGpuQueue(VulkanGpuDevice& device, GpuQueueType type, u32 index, VkQueue vulkanQueue)
	: GpuQueue(device, type, index), mQueue(vulkanQueue), mSubmissionFence(device)
{ }

void VulkanGpuQueue::SubmitCommandBuffer(const GpuSubmissionInformation& information)
{
	if (!B3D_ENSURE(information.CommandBuffer))
		return;

	VulkanGpuCommandBuffer& vulkanCommandBuffer = static_cast<VulkanGpuCommandBuffer&>(*information.CommandBuffer);
	if (!B3D_ENSURE(vulkanCommandBuffer.GetQueueType() == mType))
		return;

	if (vulkanCommandBuffer.GetState() == GpuCommandBufferState::Executing)
	{
		B3D_LOG(Error, LogRenderBackend, "Cannot submit a command buffer that's still executing.");
		return;
	}

	if (!B3D_ENSURE(!vulkanCommandBuffer.IsInRenderPass()))
		vulkanCommandBuffer.EndRenderPass();

	if (vulkanCommandBuffer.IsRecording())
		vulkanCommandBuffer.End();

	mGpuDevice.GetSubmitThread().QueueSubmit(information.CommandBuffer, *this, information.SyncMask, information.SignalFences);
}

void VulkanGpuQueue::WaitUntilIdle()
{
	mGpuDevice.GetSubmitThread().WaitUntilIdle(*this);
}

void VulkanGpuQueue::AppendQueueWaits(const GpuQueueFenceValues& waits, SubmitWorkBuffer& outWorkBuffer) const
{
	AssertIfNotSubmitThread();

	GetDevice().DoForEachQueue([this, &waits, &outWorkBuffer](GpuQueue& queue)
	{
		const GpuQueueId queueId = queue.GetId();
		const u64 waitValue = waits[queueId.Id];
		if(waitValue == 0 || queueId.Id == GetId().Id)
			return;

		// Deliberately also waits on values that have already signaled: ordering against finished queues is still
		// required so their barriers are issued before this submission.
		outWorkBuffer.AddWait(static_cast<VulkanGpuQueue&>(queue).GetSubmissionSemaphore(), waitValue);
	});
}

void VulkanGpuQueue::AppendFrameFenceWaits(const GpuQueueFenceValues& waits, SubmitWorkBuffer& outWorkBuffer)
{
	AssertIfNotSubmitThread();

	VulkanGpuDevice& device = GetDevice();
	const TArrayView<const u64> waitValues = device.GetSubmitThread().ConsumeFrameFence(*this);
	if(waitValues.IsEmpty())
		return;

	// A timeline wait at ALL_COMMANDS is a full execution and memory dependency on every command submitted before the
	// signal. Waiting on this queue's own timeline replaces a pipeline barrier, which AppendSyncMaskWaits() never adds.
	device.DoForEachQueue([this, &waits, waitValues, &outWorkBuffer](GpuQueue& queue)
	{
		const GpuQueueId queueId = queue.GetId();
		const u64 waitValue = waitValues[queueId.Id];
		if(waitValue == 0)
			return;

		if(queueId.Id != GetId().Id && waits[queueId.Id] >= waitValue)
			return;

		outWorkBuffer.AddWait(static_cast<VulkanGpuQueue&>(queue).GetSubmissionSemaphore(), waitValue);
	});
}

void VulkanGpuQueue::RetainSemaphores(SubmissionRecord& outRecord, TArrayView<VulkanSemaphore* const> semaphores)
{
	AssertIfNotSubmitThread();

	for(VulkanSemaphore* semaphore : semaphores)
	{
		semaphore->NotifyBound();
		semaphore->NotifyUsed(GetId(), GpuAccessFlag::Read | GpuAccessFlag::Write);

		outRecord.RetainedSemaphores.Add(semaphore);
	}
}

VkSubmitInfo VulkanGpuQueue::BuildVkSubmitInfo(SubmitWorkBuffer& outWorkBuffer) const
{
	const u32 waitCount = (u32)outWorkBuffer.WaitSemaphores.Size();
	const u32 signalCount = (u32)outWorkBuffer.SignalSemaphores.Size();
	const u32 commandBufferCount = (u32)outWorkBuffer.CommandBuffers.Size();

	// Binary semaphores ignore their entries in the value arrays, so the timeline structure is chained unconditionally
	outWorkBuffer.TimelineSubmitInfo = {};
	outWorkBuffer.TimelineSubmitInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
	outWorkBuffer.TimelineSubmitInfo.waitSemaphoreValueCount = waitCount;
	outWorkBuffer.TimelineSubmitInfo.pWaitSemaphoreValues = waitCount > 0 ? outWorkBuffer.WaitValues.Data() : nullptr;
	outWorkBuffer.TimelineSubmitInfo.signalSemaphoreValueCount = signalCount;
	outWorkBuffer.TimelineSubmitInfo.pSignalSemaphoreValues = signalCount > 0 ? outWorkBuffer.SignalValues.Data() : nullptr;

	VkSubmitInfo submitInfo;
	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitInfo.pNext = &outWorkBuffer.TimelineSubmitInfo;
	submitInfo.waitSemaphoreCount = waitCount;
	submitInfo.pWaitSemaphores = waitCount > 0 ? outWorkBuffer.WaitSemaphores.Data() : nullptr;
	submitInfo.pWaitDstStageMask = waitCount > 0 ? outWorkBuffer.WaitStages.Data() : nullptr;
	submitInfo.commandBufferCount = commandBufferCount;
	submitInfo.pCommandBuffers = commandBufferCount > 0 ? outWorkBuffer.CommandBuffers.Data() : nullptr;
	submitInfo.signalSemaphoreCount = signalCount;
	submitInfo.pSignalSemaphores = signalCount > 0 ? outWorkBuffer.SignalSemaphores.Data() : nullptr;

	return submitInfo;
}

void VulkanGpuQueue::ExecuteSubmitOnSubmitThread(const VulkanGpuCommandBufferSubmitInformation& submitInformation, const GpuQueueFenceValues& waits,
	TArrayView<const GpuTimelineFenceAndValue> waitFences, TArrayView<const GpuTimelineFenceAndValue> signalFences)
{
	AssertIfNotSubmitThread();

	if (!B3D_ENSURE(submitInformation.PrimaryCommandBuffer))
		return;

	SubmissionRecord record;
	RetainSemaphores(record, submitInformation.WaitSemaphores);

	SubmitWorkBuffer& transitionWorkBuffer = mSubmitWorkBuffers[0];
	SubmitWorkBuffer& primaryWorkBuffer = mSubmitWorkBuffers[1];
	transitionWorkBuffer.Clear();
	primaryWorkBuffer.Clear();

	// All waits attach to the first submitted command buffer, all signals to the last one
	const bool hasTransition = submitInformation.RestingTransitionCommandBuffer != nullptr;
	SubmitWorkBuffer& waitWorkBuffer = hasTransition ? transitionWorkBuffer : primaryWorkBuffer;

	for(VulkanSemaphore* semaphore : submitInformation.WaitSemaphores)
		waitWorkBuffer.AddWait(semaphore->GetHandle());

	AppendQueueWaits(waits, waitWorkBuffer);
	AppendFrameFenceWaits(waits, waitWorkBuffer);

	for(const GpuTimelineFenceAndValue& waitFence : waitFences)
	{
		if(!B3D_ENSURE(waitFence.Fence != nullptr))
			continue;

		VulkanGpuTimelineFence* vulkanFence = static_cast<VulkanGpuTimelineFence*>(waitFence.Fence.get());
		waitWorkBuffer.AddWait(vulkanFence->GetTimelineSemaphore(), waitFence.Value);

		record.RetainedFences.Add(waitFence.Fence);
	}

	for(VulkanSemaphore* semaphore : submitInformation.SignalSemaphores)
	{
		if(B3D_ENSURE(semaphore != nullptr))
			primaryWorkBuffer.AddSignal(semaphore->GetHandle());
	}

	for(const GpuTimelineFenceAndValue& signalFence : signalFences)
	{
		if(!B3D_ENSURE(signalFence.Fence != nullptr))
			continue;

		VulkanGpuTimelineFence* vulkanFence = static_cast<VulkanGpuTimelineFence*>(signalFence.Fence.get());
		primaryWorkBuffer.AddSignal(vulkanFence->GetTimelineSemaphore(), signalFence.Value);

		record.RetainedFences.Add(signalFence.Fence);
	}

	primaryWorkBuffer.AddSignal(GetSubmissionSemaphore(), mNextProgressValue);

	TInlineArray<VkSubmitInfo, 2> submitInfos;

	if(hasTransition)
	{
		const TShared<VulkanGpuCommandBuffer>& transitionCommandBuffer = submitInformation.RestingTransitionCommandBuffer;
		transitionCommandBuffer->SetIsSubmitted();
		transitionWorkBuffer.CommandBuffers.Add(transitionCommandBuffer->GetVulkanHandle());
		record.CommandBuffers.Add(transitionCommandBuffer);

		submitInfos.Add(BuildVkSubmitInfo(transitionWorkBuffer));
	}

	const TShared<VulkanGpuCommandBuffer>& primaryCommandBuffer = submitInformation.PrimaryCommandBuffer;
	primaryCommandBuffer->SetIsSubmitted();
	primaryWorkBuffer.CommandBuffers.Add(primaryCommandBuffer->GetVulkanHandle());
	record.CommandBuffers.Add(primaryCommandBuffer);

	submitInfos.Add(BuildVkSubmitInfo(primaryWorkBuffer));

	record.ProgressValue = mNextProgressValue;
	mActiveSubmissions.push_back(std::move(record));

	const VkResult result = vkQueueSubmit(mQueue, (u32)submitInfos.Size(), submitInfos.Data(), primaryCommandBuffer->GetFence());

	// A failed queue submit is unrecoverable: the submitted command buffer's fence will never signal, so any wait on
	// it (and any dependent read-back / frame-completion wait) would deadlock forever. The most common cause is
	// VK_ERROR_DEVICE_LOST from a GPU hang/TDR or page fault. Fail fast with a fatal error (which brings the
	// application down) rather than silently hanging.
	if(result != VK_SUCCESS)
	{
		B3D_LOG(Fatal, LogRenderBackend, "vkQueueSubmit failed with VkResult {0}{1}. The GPU device is in an unrecoverable state; aborting.",
			(i32)result, (result == VK_ERROR_DEVICE_LOST) ? " (VK_ERROR_DEVICE_LOST)" : "");
		return;
	}

	mLastSubmittedProgressValue = mNextProgressValue++;
}

VkResult VulkanGpuQueue::Present(VulkanSwapChain* swapChain, u32 swapChainImageIndex, GpuQueueMask syncMask, TArrayView<VulkanSemaphore* const> waitSemaphores)
{
	AssertIfNotSubmitThread();

	// vkQueuePresentKHR can only wait on binary semaphores, so all present dependencies (acquire semaphores and
	// inter-queue timeline waits) and the Present transition are routed through the bridge submission.
	VulkanSemaphore* const presentSemaphore = swapChain->GetPresentBridgeSemaphore(swapChainImageIndex);

	GpuCommandBufferPool& commandBufferPool = GetDevice().GetSubmitThread().GetCommandBufferPool(GetType());
	const TShared<VulkanGpuCommandBuffer> bridgeCommandBuffer = std::static_pointer_cast<VulkanGpuCommandBuffer>(commandBufferPool.FindOrCreate(GpuCommandBufferCreateInformation::Create("Present synchronization")));
	VulkanGpuCommandBufferSubmitInformation bridgeSubmitInformation;

	// The command buffers that rendered to the image left it at rest. The present transition takes it out of rest, and the next
	// submission that uses the image brings it back. Swapchain destruction/recreation waits for device idle, including this bridge submission.
	VulkanImage& image = static_cast<VulkanImage&>(*swapChain->GetFramebufferForImage(swapChainImageIndex)->GetColorAttachments()[0].Image);
	const GpuAccessState restingState = GpuBackendUtility::GetWindowColorRestingState(GetType());

	VkPipelineStageFlags sourceStages;
	VkAccessFlags sourceAccess;
	VulkanUtility::GetPipelineStageAndAccessMask(GetDevice(), restingState.Stages, restingState.Access, sourceStages, sourceAccess);

	const GpuTextureSubresourceRange range(0, 1, 0, 1, GpuTextureAspectFlag::Color);
	const VkImageLayout restingLayout = (VkImageLayout)image.GetNativeLayout(0, 0, GpuTextureAspectFlag::Color);

	VulkanBarrierBatch presentBarrier(GetDevice());
	presentBarrier.AddImageBarrier(image.GetVulkanHandle(), VulkanUtility::ToVkImageSubresourceRange(range), sourceStages, sourceAccess, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, restingLayout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	presentBarrier.Execute(bridgeCommandBuffer->GetVulkanHandle());
	bridgeCommandBuffer->End();

	image.SetNativeLayout(range, (u32)VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

	image.RequestRestingTransition(GpuImageLayout::ColorAttachment);

	bridgeSubmitInformation.PrimaryCommandBuffer = bridgeCommandBuffer;
	bridgeSubmitInformation.WaitSemaphores.Append(waitSemaphores.begin(), waitSemaphores.end());
	bridgeSubmitInformation.SignalSemaphores.Add(presentSemaphore);

	// The bridge waits on the latest work of every other queue in the sync mask
	GpuQueueFenceValues waits = {};
	GetDevice().DoForEachQueue([this, syncMask, &waits](GpuQueue& queue)
	{
		if(queue.GetId().Id != GetId().Id && syncMask.IsSet(queue.GetId()))
			waits[queue.GetId().Id] = static_cast<VulkanGpuQueue&>(queue).GetLastSubmittedProgressValue();
	});

	ExecuteSubmitOnSubmitThread(bridgeSubmitInformation, waits, {}, {});

	SubmitWorkBuffer& workBuffer = mSubmitWorkBuffers[0];
	workBuffer.Clear();
	workBuffer.AddWait(presentSemaphore->GetHandle());

	VkSwapchainKHR vulkanSwapChain = swapChain->GetHandle();

	VkPresentInfoKHR presentInfo;
	presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	presentInfo.pNext = nullptr;
	presentInfo.swapchainCount = 1;
	presentInfo.pSwapchains = &vulkanSwapChain;
	presentInfo.pImageIndices = &swapChainImageIndex;
	presentInfo.pResults = nullptr;
	presentInfo.waitSemaphoreCount = (u32)workBuffer.WaitSemaphores.Size();
	presentInfo.pWaitSemaphores = workBuffer.WaitSemaphores.Empty() ? nullptr : workBuffer.WaitSemaphores.Data();

	const VkResult result = vkQueuePresentKHR(mQueue, &presentInfo);
	B3D_ASSERT(result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR);

	return result;
}

void VulkanGpuQueue::RefreshCompletionStateInternal(u64 lastFenceValue)
{
	WaitGroup waitGroup;
	while(!mActiveSubmissions.empty() && mActiveSubmissions.front().ProgressValue <= lastFenceValue)
	{
		SubmissionRecord& record = mActiveSubmissions.front();

		// The queue timeline may be signalled before the submission's VkFence. Wait before the owner resets it.
		const VkFence fence = record.CommandBuffers.Back()->GetFence();
		const VkResult result = vkWaitForFences(GetDevice().GetLogical(), 1, &fence, VK_TRUE, UINT64_MAX);
		if(result != VK_SUCCESS)
			B3D_LOG(Fatal, LogRenderBackend, "vkWaitForFences failed while retiring a submission, error {0}.", (i32)result);

		if(!record.RetainedSemaphores.Empty())
		{
			record.CommandBuffers.Front()->GetPool().PostCommand([semaphoresToRelease = std::move(record.RetainedSemaphores), queueId = GetId()]()
			{
				for(VulkanSemaphore* semaphore : semaphoresToRelease)
					semaphore->NotifyDone(queueId, GpuAccessFlag::Read | GpuAccessFlag::Write);
			});
		}

		for(const TShared<VulkanGpuCommandBuffer>& commandBuffer : record.CommandBuffers)
		{
			waitGroup.Increment();
			commandBuffer->GetPool().PostCommand([commandBuffer, &waitGroup]()
			{
				commandBuffer->NotifyExecutionCompleted();
				commandBuffer->Reset();

				waitGroup.NotifyDone();
			}, "CommandBufferCompleteCallback");
		}

		mActiveSubmissions.pop_front();
	}

	waitGroup.Wait();
}
