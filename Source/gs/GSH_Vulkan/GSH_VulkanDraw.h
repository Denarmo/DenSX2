#pragma once

#include <memory>
#include "GSH_VulkanContext.h"
#include "GSH_VulkanFrameCommandBuffer.h"
#include "GSH_VulkanPipelineCache.h"
#include "vulkan/ShaderModule.h"
#include "vulkan/Buffer.h"
#include "vulkan/Image.h"
#include "Convertible.h"
#include "../GsSpriteRegion.h"

namespace GSH_Vulkan
{
	class CDraw : public IFrameCommandBufferWriter
	{
	public:
		enum
		{
			MAX_FRAMES = CFrameCommandBuffer::MAX_FRAMES,
		};

		typedef uint64 PipelineCapsInt;

		enum PIPELINE_PRIMITIVE_TYPE
		{
			PIPELINE_PRIMITIVE_TRIANGLE = 0,
			PIPELINE_PRIMITIVE_LINE = 1,
			PIPELINE_PRIMITIVE_POINT = 2,
		};

		struct PIPELINE_CAPS : public convertible<PipelineCapsInt>
		{
			uint32 primitiveType : 2;

			uint32 hasTexture : 1;
			uint32 textureUseMemoryCopy : 1;
			uint32 textureHasAlpha : 1;
			uint32 textureBlackIsTransparent : 1;
			uint32 textureFunction : 2;
			uint32 textureUseLinearFiltering : 1;
			uint32 textureUseDynamicMipLOD : 1;
			uint32 texClampU : 2;
			uint32 texClampV : 2;

			uint32 hasFog : 1;

			uint32 maskColor : 1;
			uint32 writeDepth : 1;

			uint32 scanMask : 2;

			uint32 hasAlphaBlending : 1;
			uint32 alphaA : 2;
			uint32 alphaB : 2;
			uint32 alphaC : 2;
			uint32 alphaD : 2;
			uint32 colClamp : 1;
			uint32 fba : 1;

			uint32 depthTestFunction : 2;
			uint32 alphaTestFunction : 3;
			uint32 alphaTestFailAction : 2;

			uint32 hasDstAlphaTest : 1;
			uint32 dstAlphaTestRef : 1;

			uint32 textureFormat : 6;
			uint32 clutFormat : 6;
			uint32 framebufferFormat : 6;
			uint32 depthbufferFormat : 6;
		};
		static_assert(sizeof(PIPELINE_CAPS) <= sizeof(PipelineCapsInt), "PIPELINE_CAPS too big for PipelineCapsInt");

		struct PRIM_VERTEX
		{
			float x, y;
			uint32 z;
			uint32 color;
			float s, t, q;
			float f;
		};

		using MipBufs = std::array<std::pair<uint32, uint32>, 6>;

		CDraw(const ContextPtr&, const FrameCommandBufferPtr&);
		virtual ~CDraw();

		virtual void SetPipelineCaps(const PIPELINE_CAPS&);
		virtual void SetFramebufferParams(uint32, uint32, uint32);
		virtual void SetDepthbufferParams(uint32, uint32);
		void SetTextureParams(uint32, uint32, uint32, uint32, uint32, uint32);
		void SetMipParams(const MipBufs&, uint32, float, uint32);
		void SetClutBufferOffset(uint32);
		void SetTextureAlphaParams(uint32, uint32);
		void SetTextureClampParams(uint32, uint32, uint32, uint32);
		void SetFogParams(float, float, float);
		void SetAlphaBlendingParams(uint32);
		void SetAlphaTestParams(uint32);
		virtual void SetScissor(uint32, uint32, uint32, uint32);
		void SetMemoryCopyParams(uint32, uint32);

		void AddVertices(const PRIM_VERTEX*, const PRIM_VERTEX*);
		inline bool WillFlushOnReserve(uint32 amount) const
		{
			return (m_passVertexEnd + amount) > MAX_VERTEX_COUNT;
		}
		inline PRIM_VERTEX* GetCurrentVertexPtr() const
		{
			return m_curVertexBufferPtr + m_passVertexEnd;
		}
		inline uint32 GetCurrentVertexOffset() const
		{
			return m_passVertexEnd;
		}
		inline void RecordQuadCache(uint32 vertexStart, float x1, float y1, float x2, float y2)
		{
			if(!m_draw0QuadCache.valid && (vertexStart == m_passVertexStart))
			{
				m_draw0QuadCache.valid = true;
				m_draw0QuadCache.vertexStart = vertexStart;
				m_draw0QuadCache.rx0 = (x1 < x2) ? x1 : x2;
				m_draw0QuadCache.rx1 = (x1 > x2) ? x1 : x2;
				m_draw0QuadCache.ry0 = (y1 < y2) ? y1 : y2;
				m_draw0QuadCache.ry1 = (y1 > y2) ? y1 : y2;
			}
		}
		inline void InvalidateQuadCache()
		{
			m_draw0QuadCache.valid = false;
		}
		inline uint32 GetRemainingVertices() const
		{
			return MAX_VERTEX_COUNT - m_passVertexEnd;
		}
		inline void AdvanceVertices(uint32 amount)
		{
			m_passVertexEnd += amount;
		}
		inline PRIM_VERTEX* ReserveVertices(uint32 amount)
		{
			if((m_passVertexEnd + amount) > MAX_VERTEX_COUNT)
			{
				m_frameCommandBuffer->Flush();
				assert((m_passVertexEnd + amount) <= MAX_VERTEX_COUNT);
			}
			PRIM_VERTEX* dst = m_curVertexBufferPtr + m_passVertexEnd;
			m_passVertexEnd += amount;
			return dst;
		}
		inline void UpdateDrawBounds(float x, float y)
		{
			if(x < m_curDrawMinX) m_curDrawMinX = x;
			if(y < m_curDrawMinY) m_curDrawMinY = y;
			if(x > m_curDrawMaxX) m_curDrawMaxX = x;
			if(y > m_curDrawMaxY) m_curDrawMaxY = y;
		}
		inline bool IsMemoryCopyActive() const
		{
			return m_pipelineCaps.textureUseMemoryCopy != 0;
		}
		virtual void FlushVertices() = 0;
		virtual void FlushRenderPass() = 0;

		virtual void SyncMemoryForRead(uint32 /*address*/, uint32 /*size*/) {}
		virtual void SyncMemoryForWrite(uint32 /*address*/, uint32 /*size*/) {}
		virtual void FlushDirtyColorSlots() {}
		virtual void FlushAllResidentMemory() {}
		virtual void InvalidateAllResidentMemory() {}

		struct STATS
		{
			uint32 passes = 0;
			uint32 depthWritePasses = 0;
			uint32 draws = 0;
			uint32 vkDraws = 0;
			uint32 vkPipes = 0;
			uint32 dmPipe = 0;
			uint32 dmDesc = 0;
			uint32 dmTex = 0;
			uint32 dmOth = 0;
			uint64 dmXorKeys[64] = {};
			uint32 dmXorCnts[64] = {};
			uint32 verts = 0;
			uint64 pixels = 0;
			uint32 barriers = 0;
			uint32 barAlpha = 0;
			uint32 barDepthOnly = 0;
			uint32 barOther = 0;
			uint32 barOtherMask = 0;
			uint32 barOtherATest = 0;
			uint32 drawHwFast = 0;
			uint32 drawHwDual = 0;
			uint32 drawHwMask = 0;
			uint32 drawSwFb = 0;
			uint32 drawSwDepth = 0;
			uint32 drawSkipped = 0;
			uint32 abStd = 0;
			uint32 abAdd = 0;
			uint32 abFix = 0;
			uint32 abOther = 0;
			uint32 abModes[256] = {};
			uint32 flushCapsFmt = 0;
			uint32 flushCapsDepthOverlap = 0;
			uint32 flushCapsMemCopy = 0;
			uint32 flushFbAddr = 0;
			uint32 flushZbAddr = 0;
			uint32 flushScissor = 0;
			uint32 flushTexDepthOverlap = 0;
			uint32 flushOther = 0;
			uint32 drawDynMip = 0;
			uint32 drawStatMip = 0;
			uint32 drawLinear = 0;
			uint32 drawMemCopy = 0;
			uint32 drawTexOverlapsFb = 0;
			uint32 drawPoints = 0;
			uint32 drawLines = 0;
			uint32 drawAlphaBlend = 0;
			uint32 drawDstAlphaTest = 0;
			uint64 fbPsmMask = 0;
			uint64 zbPsmMask = 0;
			uint64 texPsmMask = 0;
			uint32 resColorLoads = 0;
			uint32 resColorStores = 0;
			uint32 resDepthLoads = 0;
			uint32 resDepthStores = 0;
			uint32 resDepthStoreEvict = 0;
			uint32 resDepthStoreOverlap = 0;
			uint32 resDepthStoreSyncW = 0;
			uint32 resDepthStoreSyncR = 0;
			uint32 resDepthStoreSelf = 0;
			uint32 resColorStoreEvict = 0;
			uint32 resColorStoreOverlap = 0;
			uint32 resColorStoreSyncW = 0;
			uint32 resColorStoreSyncR = 0;
		};

		virtual void SetStatsEnabled(bool)
		{
		}
		virtual STATS TakeStats()
		{
			return {};
		}

		//Whether a CLUT load into the given slot, reading the given GS memory range, can be recorded
		//before the draws waiting for the current render pass, which is then not cut.
		virtual bool CanLoadClutDuringPass(uint32 clutBufferOffset, uint32 address, uint32 size);
		//Whether a host-to-local transfer writing the given GS memory range can be recorded before
		//the draws waiting for the current render pass without cutting the pass.
		virtual bool CanHostTransferDuringPass(uint32 address, uint32 size);

		void PreFlushFrameCommandBuffer() override;
		void PostFlushFrameCommandBuffer() override;

	protected:
		enum
		{
			DRAW_AREA_SIZE = 2048
		};

		static constexpr uint32 MAX_VERTEX_COUNT = 1024 * 512;
		static constexpr uint32 MAX_MIPPARAMS_COUNT = 2048;

		typedef uint32 DescriptorSetCapsInt;

		struct DESCRIPTORSET_CAPS : public convertible<DescriptorSetCapsInt>
		{
			uint32 hasTexture : 1;
			uint32 textureFormat : 6;
			uint32 textureUseDynamicMipLOD : 1;
			uint32 framebufferFormat : 6;
			uint32 depthbufferFormat : 6;
			uint32 frameNumber : 2;
			uint32 colorSlot : 3;
			uint32 depthSlot : 3;
			uint32 inputLayoutGeneral : 1;
		};
		static_assert(sizeof(DESCRIPTORSET_CAPS) == sizeof(DescriptorSetCapsInt));
		typedef std::unordered_map<DescriptorSetCapsInt, VkDescriptorSet> DescriptorSetCache;

		typedef CPipelineCache<PipelineCapsInt> PipelineCache;

		struct DRAW_PIPELINE_PUSHCONSTANTS
		{
			//fbDepthParams
			uint32 fbBufAddr = 0;
			uint32 fbBufWidth = 0;
			uint32 depthBufAddr = 0;
			uint32 depthBufWidth = 0;

			//texParams0
			uint32 texBufAddr = 0;
			uint32 texBufWidth = 0;
			uint32 texWidth = 0;
			uint32 texHeight = 0;

			//texParams1
			uint32 texMipLevel = 0;
			uint32 texCsa = 0;
			uint32 texA0 = 0;
			uint32 texA1 = 0;

			//texParams2
			uint32 clampMin[2];
			uint32 clampMax[2];

			//alphaFbParams
			uint32 fbWriteMask = 0;
			uint32 alphaFix = 0;
			uint32 alphaRef = 0;
			uint32 alphaFbParamsReserved = 0;

			//fogColor
			float fogColor[4];
		};
		static_assert(sizeof(DRAW_PIPELINE_PUSHCONSTANTS) <= 128, "Push constants size can't exceed 128 bytes.");

		struct DRAW_PIPELINE_MIPPARAMS_UNIFORMS
		{
			//mipParams0-mipParams2
			MipBufs mipBufs;

			//mipParams3
			uint32 maxMip;
			uint32 lodL;
			uint32 unused1[2];

			//mipParams4
			float lodK;
			uint32 unused2[3];

			//padding
			uint32 unused3[44];
		};
		//Needs to accomodate minUniformBufferOffsetAlignment, which seems to be at most 0x100 in the wild
		static_assert((sizeof(DRAW_PIPELINE_MIPPARAMS_UNIFORMS) & 0xFF) == 0);

		struct FRAMECONTEXT
		{
			Framework::Vulkan::CBuffer vertexBuffer;
			PRIM_VERTEX* vertexBufferPtr = nullptr;

			Framework::Vulkan::CBuffer mipParamsBuffer;
			DRAW_PIPELINE_MIPPARAMS_UNIFORMS* mipParamsBufferPtr = nullptr;
		};

		static std::vector<VkVertexInputAttributeDescription> GetVertexAttributes();
		Framework::Vulkan::CShaderModule CreateVertexShader(const PIPELINE_CAPS&);

		static constexpr float DEPTH_MAX = 4294967296.0f;

		ContextPtr m_context;
		FrameCommandBufferPtr m_frameCommandBuffer;
		PipelineCache m_pipelineCache;
		DescriptorSetCache m_descriptorSetCache;

		FRAMECONTEXT m_frames[MAX_FRAMES];
		PRIM_VERTEX* m_curVertexBufferPtr = nullptr;

		uint32 m_passVertexStart = 0;
		uint32 m_passVertexEnd = 0;
		bool m_renderPassBegun = false;

		struct DRAW0_QUAD_CACHE
		{
			bool valid = false;
			uint32 vertexStart = 0;
			float rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
		};
		DRAW0_QUAD_CACHE m_draw0QuadCache;

		float m_curDrawMinX = 3.402823466e+38f;
		float m_curDrawMinY = 3.402823466e+38f;
		float m_curDrawMaxX = -3.402823466e+38f;
		float m_curDrawMaxY = -3.402823466e+38f;

		uint32 m_mipParamsIndex = 0;
		bool m_mipParamsSlot0Valid = false;
		DRAW_PIPELINE_MIPPARAMS_UNIFORMS m_lastMipParams = {};
		std::vector<DRAW_PIPELINE_MIPPARAMS_UNIFORMS> m_mipParamsCpuCache;

		PIPELINE_CAPS m_pipelineCaps;
		DRAW_PIPELINE_PUSHCONSTANTS m_pushConstants;
		uint32 m_scissorX = 0;
		uint32 m_scissorY = 0;
		uint32 m_scissorWidth = 0;
		uint32 m_scissorHeight = 0;
		uint32 m_clutBufferOffset = 0;
		uint32 m_memoryCopyAddress = 0;
		uint32 m_memoryCopySize = 0;

		CGsSpriteRegion m_memoryCopyRegion;
	};

	typedef std::shared_ptr<CDraw> DrawPtr;
}
