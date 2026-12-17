//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"

namespace b3d
{
	namespace detail
	{
		/** Queues constructed in different DLLs must never share a thread-local producer. */
		B3D_EXPORT u64 AllocateThreadEventQueueId();
	} // namespace detail

	/**
	 * Collects events from any number of threads. One consumer drains all published events, including those from threads
	 * that have exited. Order is preserved within each producer. Events must be move constructible and own their data.
	 *
	 * The allocator covers the queue registry, producer state and event blocks. It must support allocation and release
	 * on different threads. A producer can retain its current block until the thread exits, even after queue destruction.
	 */
	template<class T, class AllocatorTag = DefaultAllocatorTag>
	class TThreadEventQueue
	{
		static constexpr u32 kCapacity = 128;

		struct Block
		{
			Block() = default;

			TOptional<T> Events[kCapacity];
			std::atomic<u32> Published{0};
			std::atomic<Block*> Next{nullptr};
		};

		struct Queue
		{
			explicit Queue(u64 owner) : Owner(owner) { }

			~Queue()
			{
				while(First)
				{
					Block* next = First->Next.load(std::memory_order_relaxed);
					B3DDelete<Block, AllocatorTag>(First);
					First = next;
				}
			}

			const u64 Owner;
			Block* First = B3DNew<Block, AllocatorTag>();
			Block* Last = First;
			u32 Read = 0;
			u32 Written = 0;
			std::atomic<bool> Retired{false};
		};

		struct Producer
		{
			Producer() = default;
			~Producer() { Retire(); }

			void Retire()
			{
				if(Current)
					Current->Retired.store(true, std::memory_order_release);
			}

			TShared<Queue> Current;
		};

	public:
		TThreadEventQueue() = default;

		/** Publishes a complete event. A thread registers a producer on first use or when switching queues of the same type. */
		void Push(T&& event)
		{
			static thread_local Producer producer;
			if(!producer.Current || producer.Current->Owner != mId)
			{
				producer.Retire();
				producer.Current = B3DMakeShared<Queue, AllocatorTag>(mId);

				Lock lock(mMutex);
				mQueues.push_back(producer.Current);
			}

			Queue& queue = *producer.Current;
			if(queue.Written == kCapacity)
			{
				Block* next = B3DNew<Block, AllocatorTag>();
				queue.Last->Next.store(next, std::memory_order_release);
				queue.Last = next;
				queue.Written = 0;
			}

			queue.Last->Events[queue.Written++].emplace(std::move(event));
			queue.Last->Published.store(queue.Written, std::memory_order_release);
		}

		/** Appends pending events to @p outEvents. */
		template<class Container>
		void Drain(Container& outEvents)
		{
			Lock lock(mMutex);
			for(auto iterator = mQueues.begin(); iterator != mQueues.end();)
			{
				Queue& queue = **iterator;
				const bool retired = queue.Retired.load(std::memory_order_acquire);
				for(;;)
				{
					Block* block = queue.First;
					const u32 published = block->Published.load(std::memory_order_acquire);
					while(queue.Read < published)
					{
						TOptional<T>& event = block->Events[queue.Read++];
						outEvents.push_back(std::move(*event));
						event.reset();
					}

					Block* next = block->Next.load(std::memory_order_acquire);
					if(queue.Read != kCapacity || !next)
						break;

					queue.First = next;
					queue.Read = 0;
					B3DDelete<Block, AllocatorTag>(block);
				}

				if(retired)
					iterator = mQueues.erase(iterator);
				else
					++iterator;
			}
		}

	private:
		const u64 mId = detail::AllocateThreadEventQueueId();
		Mutex mMutex;
		Vector<TShared<Queue>, StdAlloc<TShared<Queue>, AllocatorTag>> mQueues;
	};
} // namespace b3d
