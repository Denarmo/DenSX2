#include "GSH_VulkanFrameCommandBuffer.h"
#include "vulkan/StructDefs.h"
#include "ThreadUtils.h"
#include "../../ThreadAffinity.h"
#include <chrono>

using namespace GSH_Vulkan;

CFrameCommandBuffer::CFrameCommandBuffer(const ContextPtr& context)
    : m_context(context)
{
	auto result = VK_SUCCESS;

	for(auto& frame : m_frames)
	{
		for(uint32 c = 0; c < MAX_CHUNKS_PER_FRAME; c++)
		{
			frame.chunks[c] = m_context->commandBufferPool.AllocateBuffer();
		}
		frame.chunkIndex = 0;
		frame.lastSubmitSeq = 0;

		{
			auto fenceCreateInfo = Framework::Vulkan::FenceCreateInfo();
			fenceCreateInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
			result = m_context->device.vkCreateFence(m_context->device, &fenceCreateInfo, nullptr, &frame.execCompleteFence);
			CHECKVULKANERROR(result);
		}
	}

	m_submitThread = std::thread([this]() { SubmitWorkerProc(); });
	Framework::ThreadUtils::SetThreadName(m_submitThread, "VK Submit Thread");
}

CFrameCommandBuffer::~CFrameCommandBuffer()
{
	WaitAllSubmitsDispatched();
	{
		std::lock_guard<std::mutex> lock(m_submitMutex);
		m_submitStop = true;
	}
	m_submitCond.notify_all();
	if(m_submitThread.joinable())
	{
		m_submitThread.join();
	}
	for(auto& frame : m_frames)
	{
		m_context->device.vkDestroyFence(m_context->device, frame.execCompleteFence, nullptr);
	}
}

void CFrameCommandBuffer::SubmitWorkerProc()
{
	ThreadAffinity::ApplyCurrentThread(ThreadAffinity::Role::BigWorker);
	while(true)
	{
		SUBMIT_JOB job;
		{
			std::unique_lock<std::mutex> lock(m_submitMutex);
			m_submitCond.wait(lock, [this]() { return m_submitStop || !m_submitQueue.empty(); });
			if(m_submitStop && m_submitQueue.empty()) break;
			job = m_submitQueue.front();
			m_submitQueue.pop_front();
		}
		auto submitInfo = Framework::Vulkan::SubmitInfo();
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &job.commandBuffer;
		auto result = m_context->device.vkQueueSubmit(m_context->queue, 1, &submitInfo, job.fence);
		CHECKVULKANERROR(result);
		{
			std::lock_guard<std::mutex> lock(m_submitMutex);
			m_dispatchedSubmitSeq.store(job.seq, std::memory_order_release);
		}
		m_submitDoneCond.notify_all();
	}
}

void CFrameCommandBuffer::WaitSubmitSeq(uint64 seq)
{
	if(m_dispatchedSubmitSeq.load(std::memory_order_acquire) >= seq)
	{
		return;
	}
	std::unique_lock<std::mutex> lock(m_submitMutex);
	m_submitDoneCond.wait(lock, [this, seq]() { return m_dispatchedSubmitSeq.load(std::memory_order_acquire) >= seq; });
}

void CFrameCommandBuffer::WaitAllSubmitsDispatched()
{
	uint64 seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_submitMutex);
		seq = m_enqueuedSubmitSeq;
	}
	WaitSubmitSeq(seq);
}

void CFrameCommandBuffer::RegisterWriter(IFrameCommandBufferWriter* writer)
{
	m_writers.push_back(writer);
}

void CFrameCommandBuffer::BeginFrame()
{
	auto& frame = m_frames[m_currentFrame];
	WaitSubmitSeq(frame.lastSubmitSeq);

	auto result = VK_SUCCESS;

	auto waitStart = std::chrono::steady_clock::now();
	result = m_context->device.vkWaitForFences(m_context->device, 1, &frame.execCompleteFence, VK_TRUE, UINT64_MAX);
	CHECKVULKANERROR(result);
	m_fenceWaitNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - waitStart).count();

	result = m_context->device.vkResetFences(m_context->device, 1, &frame.execCompleteFence);
	CHECKVULKANERROR(result);

	frame.chunkIndex = 0;
	result = m_context->device.vkResetCommandBuffer(frame.chunks[0], 0);
	CHECKVULKANERROR(result);

	auto commandBufferBeginInfo = Framework::Vulkan::CommandBufferBeginInfo();
	commandBufferBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = m_context->device.vkBeginCommandBuffer(frame.chunks[0], &commandBufferBeginInfo);
	CHECKVULKANERROR(result);
}

bool CFrameCommandBuffer::CanSubmitChunk() const
{
	return (m_frames[m_currentFrame].chunkIndex + 1U) < MAX_CHUNKS_PER_FRAME;
}

void CFrameCommandBuffer::SubmitChunk()
{
	auto& frame = m_frames[m_currentFrame];
	assert((frame.chunkIndex + 1U) < MAX_CHUNKS_PER_FRAME);

	VkCommandBuffer cmdBuf = frame.chunks[frame.chunkIndex];
	auto result = m_context->device.vkEndCommandBuffer(cmdBuf);
	CHECKVULKANERROR(result);

	{
		std::lock_guard<std::mutex> lock(m_submitMutex);
		m_submitQueue.push_back({cmdBuf, VK_NULL_HANDLE, ++m_enqueuedSubmitSeq});
	}
	m_submitCond.notify_one();

	frame.chunkIndex++;
	VkCommandBuffer nextBuf = frame.chunks[frame.chunkIndex];
	result = m_context->device.vkResetCommandBuffer(nextBuf, 0);
	CHECKVULKANERROR(result);

	auto commandBufferBeginInfo = Framework::Vulkan::CommandBufferBeginInfo();
	commandBufferBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = m_context->device.vkBeginCommandBuffer(nextBuf, &commandBufferBeginInfo);
	CHECKVULKANERROR(result);
}

void CFrameCommandBuffer::EndFrame()
{
	for(const auto& writer : m_writers)
	{
		writer->PreFlushFrameCommandBuffer();
	}

	auto result = VK_SUCCESS;
	auto& frame = m_frames[m_currentFrame];
	VkCommandBuffer cmdBuf = frame.chunks[frame.chunkIndex];

	result = m_context->device.vkEndCommandBuffer(cmdBuf);
	CHECKVULKANERROR(result);

	uint64 submitSeq = 0;
	{
		std::lock_guard<std::mutex> lock(m_submitMutex);
		submitSeq = ++m_enqueuedSubmitSeq;
		frame.lastSubmitSeq = submitSeq;
		m_submitQueue.push_back({cmdBuf, frame.execCompleteFence, submitSeq});
	}
	m_submitCond.notify_one();

	for(const auto& writer : m_writers)
	{
		writer->PostFlushFrameCommandBuffer();
	}

	m_currentFrame++;
	m_currentFrame %= MAX_FRAMES;
}

void CFrameCommandBuffer::Flush()
{
	EndFrame();
	BeginFrame();
	m_flushCount++;
}

uint32 CFrameCommandBuffer::GetFlushCount() const
{
	return m_flushCount;
}

void CFrameCommandBuffer::ResetFlushCount()
{
	m_flushCount = 0;
}

uint64 CFrameCommandBuffer::TakeFenceWaitNs()
{
	uint64 value = m_fenceWaitNs;
	m_fenceWaitNs = 0;
	return value;
}

VkCommandBuffer CFrameCommandBuffer::GetCommandBuffer()
{
	const auto& frame = m_frames[m_currentFrame];
	return frame.chunks[frame.chunkIndex];
}

uint32 CFrameCommandBuffer::GetCurrentFrame() const
{
	return m_currentFrame;
}
