#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include "GSH_VulkanContext.h"

namespace GSH_Vulkan
{
	class IFrameCommandBufferWriter
	{
	public:
		virtual ~IFrameCommandBufferWriter() = default;
		virtual void PreFlushFrameCommandBuffer() = 0;
		virtual void PostFlushFrameCommandBuffer() = 0;
	};

	class CFrameCommandBuffer
	{
	public:
		enum
		{
			MAX_FRAMES = 3,
			MAX_CHUNKS_PER_FRAME = 4,
		};

		CFrameCommandBuffer(const ContextPtr&);
		~CFrameCommandBuffer();

		void RegisterWriter(IFrameCommandBufferWriter*);

		void BeginFrame();
		void EndFrame();
		void Flush();
		bool CanSubmitChunk() const;
		void SubmitChunk();
		void WaitAllSubmitsDispatched();

		uint32 GetFlushCount() const;
		void ResetFlushCount();
		uint64 TakeFenceWaitNs();

		VkCommandBuffer GetCommandBuffer();
		uint32 GetCurrentFrame() const;

	private:
		struct FRAMECONTEXT
		{
			VkCommandBuffer chunks[MAX_CHUNKS_PER_FRAME] = {};
			uint32 chunkIndex = 0;
			uint64 lastSubmitSeq = 0;
			VkFence execCompleteFence = VK_NULL_HANDLE;
		};

		struct SUBMIT_JOB
		{
			VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
			VkFence fence = VK_NULL_HANDLE;
			uint64 seq = 0;
		};

		void WaitSubmitSeq(uint64 seq);
		void SubmitWorkerProc();

		ContextPtr m_context;

		std::vector<IFrameCommandBufferWriter*> m_writers;

		FRAMECONTEXT m_frames[MAX_FRAMES];
		uint32 m_currentFrame = 0;

		std::thread m_submitThread;
		std::mutex m_submitMutex;
		std::condition_variable m_submitCond;
		std::condition_variable m_submitDoneCond;
		std::deque<SUBMIT_JOB> m_submitQueue;
		uint64 m_enqueuedSubmitSeq = 0;
		std::atomic<uint64> m_dispatchedSubmitSeq{0};
		bool m_submitStop = false;

		uint32 m_flushCount = 0;
		uint64 m_fenceWaitNs = 0;
	};

	typedef std::shared_ptr<CFrameCommandBuffer> FrameCommandBufferPtr;
}
