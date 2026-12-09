#pragma once

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "MIPS.h"
#include "BasicBlock.h"

#include "BlockLookupOneWay.h"
#include "BlockLookupTwoWay.h"

FRAMEWORK_MAYBE_UNUSED
static bool RangesOverlap(uint32 x1, uint32 x2, uint32 y1, uint32 y2)
{
	assert(x1 <= x2);
	assert(y1 <= y2);
	return (x1 <= y2) && (y1 <= x2);
}

typedef uint32 (*TranslateFunctionType)(CMIPS*, uint32);
typedef std::shared_ptr<CBasicBlock> BasicBlockPtr;

template <typename BlockLookupType, uint32 instructionSize = 4>
class CGenericMipsExecutor : public CMipsExecutor
{
public:
	enum
	{
		MAX_BLOCK_SIZE = 0x1000,
	};

	enum
	{
		RECYCLE_NOLINK_THRESHOLD = 16,
	};

	CGenericMipsExecutor(CMIPS& context, uint32 maxAddress, BLOCK_CATEGORY blockCategory)
	    : m_emptyBlock(std::make_shared<CBasicBlock>(context, MIPS_INVALID_PC, MIPS_INVALID_PC, blockCategory))
	    , m_context(context)
	    , m_maxAddress(maxAddress)
	    , m_addressMask(maxAddress - 1)
	    , m_blockCategory(blockCategory)
	    , m_blockLookup(m_emptyBlock.get(), maxAddress)
	    , m_pageBlocks(std::max<size_t>(1, (maxAddress + 4095U) >> 12))
	{
		m_emptyBlock->Compile();
		ResetBlockOutLinks(m_emptyBlock.get());

		assert(!context.m_emptyBlockHandler);
		context.m_emptyBlockHandler =
		    [&](CMIPS* context) {
			    uint32 address = m_context.m_State.nPC & m_addressMask;
			    PartitionFunction(address);
			    auto block = FindBlockStartingAt(address);
			    assert(!block->IsEmpty());
			    block->Execute();
		    };
	}

	virtual ~CGenericMipsExecutor()
	{
		if(m_blockLookup.GetCodeTable() && (m_context.m_blockCodeLookup == m_blockLookup.GetCodeTable()))
		{
			m_context.m_blockCodeLookup = nullptr;
			m_context.m_blockCodeLookupMask = 0;
		}
	}

	void EnableCodeTable()
	{
		if(m_context.m_fixedFrameExit && !m_blockLookup.GetCodeTable())
		{
			m_blockLookup.EnableCodeTable(m_context.m_fixedFrameExit);
			m_context.m_blockCodeLookup = m_blockLookup.GetCodeTable();
			m_context.m_blockCodeLookupMask = m_addressMask;
		}
	}

	int Execute(int cycles) override
	{
		m_context.m_State.cycleQuota = cycles;
#ifdef DEBUGGER_INCLUDED
		m_mustBreak = false;
		m_initQuota = cycles;
#endif
		if(auto entry = m_context.m_fixedFrameEntry; entry && m_blockLookup.GetCodeTable())
		{
			while(m_context.m_State.nHasException == 0)
			{
				uint32 address = m_context.m_State.nPC & m_addressMask;
				entry(&m_context, m_blockLookup.FindCodeAt(address));
			}
		}
		else if(auto entry = m_context.m_fixedFrameEntry)
		{
			while(m_context.m_State.nHasException == 0)
			{
				uint32 address = m_context.m_State.nPC & m_addressMask;
				entry(&m_context, reinterpret_cast<void*>(m_blockLookup.FindBlockAt(address)->GetCode()));
			}
		}
		else
		{
			while(m_context.m_State.nHasException == 0)
			{
				uint32 address = m_context.m_State.nPC & m_addressMask;
				m_blockLookup.FindBlockAt(address)->GetCode()(&m_context);
			}
		}
		m_context.m_State.nHasException &= ~MIPS_EXCEPTION_STATUS_QUOTADONE;
#ifdef DEBUGGER_INCLUDED
		if(m_context.m_State.nHasException == MIPS_EXCEPTION_BREAKPOINT)
		{
			m_mustBreak = true;
			m_context.m_State.nHasException = MIPS_EXCEPTION_NONE;
		}
		m_breakpointsDisabledOnce = false;
#endif
		return m_context.m_State.cycleQuota;
	}

	size_t GetActiveBlockCount() const
	{
		return m_blocks.size();
	}

	void DumpJitMap(const char* path) const
	{
		if(!path || !*path) return;
		FILE* f = fopen(path, "w");
		if(!f) return;
		for(const auto& blk : m_blocks)
		{
			if(!blk || blk->IsEmpty()) continue;
			auto code = reinterpret_cast<uintptr_t>(blk->GetCode());
			size_t sz = blk->GetCodeSize();
			if(code && sz)
			{
				fprintf(f, "%llx %zx ee_0x%08X_0x%08X\n",
				        static_cast<unsigned long long>(code), sz,
				        blk->GetBeginAddress(), blk->GetEndAddress());
			}
		}
		fclose(f);
	}

	CBasicBlock* FindBlockStartingAt(uint32 address) const
	{
		return m_blockLookup.FindBlockAt(address);
	}

	void Reset() override
	{
		m_blockLookup.Clear();
		m_blocks.clear();
		m_blockOutLinks.clear();
		for(auto& bucket : m_pageBlocks)
		{
			bucket.clear();
		}
#ifdef DEBUGGER_INCLUDED
		m_mustBreak = false;
#endif
	}

	void ClearActiveBlocksInRange(uint32 start, uint32 end, bool executing) override
	{
		CBasicBlock* currentBlock = nullptr;
		if(executing)
		{
			currentBlock = FindBlockStartingAt(m_context.m_State.nPC);
			assert(!currentBlock->IsEmpty());
		}
		ClearActiveBlocksInRangeInternal(start, end, currentBlock);
	}

#ifdef DEBUGGER_INCLUDED
	bool MustBreak() const override
	{
		return m_mustBreak;
	}

	void DisableBreakpointsOnce() override
	{
		m_breakpointsDisabledOnce = true;
	}

	bool FilterBreakpoint() override
	{
		return ((m_initQuota == m_context.m_State.cycleQuota) && m_breakpointsDisabledOnce);
	}
#endif

protected:
	typedef std::unordered_set<BasicBlockPtr> BlockStore;

	bool HasBlockAt(uint32 address) const
	{
		auto block = m_blockLookup.FindBlockAt(address);
		return !block->IsEmpty();
	}

	void AddBlockToPageBuckets(CBasicBlock* block)
	{
		uint32 begin = block->GetBeginAddress();
		uint32 end = block->GetEndAddress();
		if(begin <= end && end < m_maxAddress)
		{
			size_t firstPage = begin >> 12;
			size_t lastPage = std::min<size_t>(m_pageBlocks.size() - 1, end >> 12);
			for(size_t p = firstPage; p <= lastPage; p++)
			{
				m_pageBlocks[p].push_back(block);
			}
		}
	}

	void RemoveBlockFromPageBuckets(CBasicBlock* block)
	{
		uint32 begin = block->GetBeginAddress();
		uint32 end = block->GetEndAddress();
		if(begin <= end && end < m_maxAddress)
		{
			size_t firstPage = begin >> 12;
			size_t lastPage = std::min<size_t>(m_pageBlocks.size() - 1, end >> 12);
			for(size_t p = firstPage; p <= lastPage; p++)
			{
				auto& bucket = m_pageBlocks[p];
				for(size_t i = 0; i < bucket.size(); i++)
				{
					if(bucket[i] == block)
					{
						bucket[i] = bucket.back();
						bucket.pop_back();
						break;
					}
				}
			}
		}
	}

	bool HasCompiledBlockInRange(uint32 start, uint32 end) const
	{
		if(m_pageBlocks.empty() || start >= m_maxAddress) return false;
		size_t firstPage = start >> 12;
		size_t lastPage = std::min<size_t>(m_pageBlocks.size() - 1, end >> 12);
		for(size_t p = firstPage; p <= lastPage; p++)
		{
			for(const CBasicBlock* block : m_pageBlocks[p])
			{
				if(RangesOverlap(block->GetBeginAddress(), block->GetEndAddress(), start, end))
				{
					return true;
				}
			}
		}
		return false;
	}

	void CreateBlock(uint32 start, uint32 end)
	{
		assert(!HasBlockAt(start));
		auto block = BlockFactory(m_context, start, end);
		ResetBlockOutLinks(block.get());
		m_blockLookup.AddBlock(block.get());
		AddBlockToPageBuckets(block.get());
		m_blocks.insert(std::move(block));
	}

	void ResetBlockOutLinks(CBasicBlock* block)
	{
		for(uint32 i = 0; i < LINK_SLOT_MAX; i++)
		{
			block->SetOutLink(static_cast<LINK_SLOT>(i), BLOCK_OUT_LINK_REF{});
		}
	}

	virtual BasicBlockPtr BlockFactory(CMIPS& context, uint32 start, uint32 end)
	{
		auto result = std::make_shared<CBasicBlock>(context, start, end, m_blockCategory);
		result->Compile();
		return result;
	}

	void SetupBlockLinks(uint32 startAddress, uint32 endAddress, uint32 branchAddress)
	{
		auto block = m_blockLookup.FindBlockAt(startAddress);

		auto insertOutLink = [&](LINK_SLOT linkSlot, uint32 targetAddress) {
			auto& entries = m_blockOutLinks[targetAddress].entries;
			uint32 idx = static_cast<uint32>(entries.size());
			entries.push_back(BLOCK_OUT_LINK{block, linkSlot, false});
			block->SetOutLink(linkSlot, BLOCK_OUT_LINK_REF{targetAddress, idx});

			auto targetBlock = m_blockLookup.FindBlockAt(targetAddress);
			if(!targetBlock->IsEmpty())
			{
				block->LinkBlock(linkSlot, targetBlock);
				entries[idx].live = true;
			}
		};

		if(block->HasLinkSlot(LINK_SLOT_NEXT))
		{
			uint32 nextBlockAddress = (endAddress + 4) & m_addressMask;
			insertOutLink(LINK_SLOT_NEXT, nextBlockAddress);
		}
		else
		{
			block->SetOutLink(LINK_SLOT_NEXT, BLOCK_OUT_LINK_REF{});
		}

		if((branchAddress != MIPS_INVALID_PC) && block->HasLinkSlot(LINK_SLOT_BRANCH))
		{
			branchAddress &= m_addressMask;
			insertOutLink(LINK_SLOT_BRANCH, branchAddress);
		}
		else
		{
			block->SetOutLink(LINK_SLOT_BRANCH, BLOCK_OUT_LINK_REF{});
		}

		//Resolve any block links that could be valid now that block has been created
		if(auto bucketIt = m_blockOutLinks.find(startAddress); bucketIt != m_blockOutLinks.end())
		{
			for(auto& blockLink : bucketIt->second.entries)
			{
				if(blockLink.live) continue;
				blockLink.srcBlock->LinkBlock(blockLink.slot, block);
				blockLink.live = true;
			}
		}
	}

	virtual void PartitionFunction(uint32 startAddress)
	{
		uint32 endAddress = startAddress + MAX_BLOCK_SIZE;
		uint32 branchAddress = MIPS_INVALID_PC;
		for(uint32 address = startAddress; address < endAddress; address += 4)
		{
			uint32 opcode = m_context.m_pMemoryMap->GetInstruction(address);
			auto branchType = m_context.m_pArch->IsInstructionBranch(&m_context, address, opcode);
			if(branchType == MIPS_BRANCH_NORMAL)
			{
				branchAddress = m_context.m_pArch->GetInstructionEffectiveAddress(&m_context, address, opcode);
				endAddress = address + 4;
				//Check if the instruction in the delay slot (at address + 4) is a branch
				//If it is, don't include it in this block. This will make the behavior coherent between linked and non-linked blocks.
				//Branch instructions don't modify registers, it should be ok not to execute them if they are in a delay slot
				{
					uint32 endOpcode = m_context.m_pMemoryMap->GetInstruction(endAddress);
					auto endBranchType = m_context.m_pArch->IsInstructionBranch(&m_context, endAddress, endOpcode);
					if(endBranchType == MIPS_BRANCH_NORMAL)
					{
						endAddress = address;
					}
				}
				break;
			}
			else if(branchType == MIPS_BRANCH_NODELAY)
			{
				endAddress = address;
				break;
			}
		}
		assert((endAddress - startAddress) <= MAX_BLOCK_SIZE);
		assert(endAddress <= m_maxAddress);
		CreateBlock(startAddress, endAddress);
		auto block = FindBlockStartingAt(startAddress);
		if(block->GetRecycleCount() < RECYCLE_NOLINK_THRESHOLD)
		{
			SetupBlockLinks(startAddress, endAddress, branchAddress);
		}
	}

	//Unlink and remove block from all outgoing link buckets
	void OrphanBlock(CBasicBlock* block)
	{
		auto orphanBlockLinkSlot =
		    [&](LINK_SLOT linkSlot) {
			    auto ref = block->GetOutLink(linkSlot);
			    if(!ref.IsValid()) return;
			    block->SetOutLink(linkSlot, BLOCK_OUT_LINK_REF{});
			    auto bucketIt = m_blockOutLinks.find(ref.targetAddress);
			    if(bucketIt == m_blockOutLinks.end()) return;
			    auto& entries = bucketIt->second.entries;
			    assert(ref.entryIndex < entries.size());
			    if(entries[ref.entryIndex].live)
			    {
				    block->UnlinkBlock(linkSlot);
			    }
			    uint32 lastIndex = static_cast<uint32>(entries.size() - 1);
			    if(ref.entryIndex != lastIndex)
			    {
				    entries[ref.entryIndex] = entries[lastIndex];
				    entries[ref.entryIndex].srcBlock->SetOutLink(entries[ref.entryIndex].slot, ref);
			    }
			    entries.pop_back();
			    if(entries.empty())
			    {
				    m_blockOutLinks.erase(bucketIt);
			    }
		    };
		orphanBlockLinkSlot(LINK_SLOT_NEXT);
		orphanBlockLinkSlot(LINK_SLOT_BRANCH);
	}

	void UnlinkIncomingBlocks(CBasicBlock* block)
	{
		if(auto bucketIt = m_blockOutLinks.find(block->GetBeginAddress()); bucketIt != m_blockOutLinks.end())
		{
			for(auto& blockLink : bucketIt->second.entries)
			{
				if(!blockLink.live) continue;
				blockLink.srcBlock->UnlinkBlock(blockLink.slot);
				blockLink.live = false;
			}
		}
	}

	void ClearActiveBlocksInRangeInternal(uint32 start, uint32 end, CBasicBlock* protectedBlock)
	{
		if(m_pageBlocks.empty() || start >= m_maxAddress) return;
		uint32 inclusiveEnd = (end > start) ? (end - 1) : end;
		size_t firstPage = start >> 12;
		size_t lastPage = std::min<size_t>(m_pageBlocks.size() - 1, inclusiveEnd >> 12);

		std::vector<CBasicBlock*> clearedBlocks;
		for(size_t p = firstPage; p <= lastPage; p++)
		{
			for(CBasicBlock* block : m_pageBlocks[p])
			{
				if(block == protectedBlock) continue;
				if(!RangesOverlap(block->GetBeginAddress(), block->GetEndAddress(), start, inclusiveEnd)) continue;
				if(std::find(clearedBlocks.begin(), clearedBlocks.end(), block) == clearedBlocks.end())
				{
					clearedBlocks.push_back(block);
				}
			}
		}

		for(auto* block : clearedBlocks)
		{
			m_blockLookup.DeleteBlock(block);
			RemoveBlockFromPageBuckets(block);
			OrphanBlock(block);
		}

		//Undo all stale incoming links
		for(auto* block : clearedBlocks)
		{
			UnlinkIncomingBlocks(block);
		}

		if(!clearedBlocks.empty() && protectedBlock)
		{
			//Force exit from the fixed frame so any hardware-RAS return addresses into cleared callers are unwound.
			m_context.m_State.nHasException |= MIPS_EXCEPTION_STATUS_QUOTADONE;
		}

		for(auto* clearedBlock : clearedBlocks)
		{
			m_blocks.erase(clearedBlock->shared_from_this());
		}
	}

	BlockStore m_blocks;
	BasicBlockPtr m_emptyBlock;
	std::unordered_map<uint32, BLOCK_INCOMING_BUCKET> m_blockOutLinks;
	CMIPS& m_context;
	uint32 m_maxAddress = 0;
	uint32 m_addressMask = 0;
	BLOCK_CATEGORY m_blockCategory = BLOCK_CATEGORY_UNKNOWN;

	BlockLookupType m_blockLookup;
	std::vector<std::vector<CBasicBlock*>> m_pageBlocks;

#ifdef DEBUGGER_INCLUDED
	bool m_mustBreak = false;
	bool m_breakpointsDisabledOnce = false;
	int m_initQuota = 0;
#endif
};
