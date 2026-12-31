#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"

class LatteQueryObjectVk : public LatteQueryObject
{
	friend class VulkanRenderer;

	LatteQueryObjectVk(VulkanRenderer* rendererVk) : m_rendererVk(rendererVk) 
	{

	};

	bool getResult(uint64& numSamplesPassed) override;
	void begin() override;
	void end() override;
	void beginFragment();
	void endFragment();
	void handleFinishedFragments();

	uint32 acquireQueryIndex();
	void releaseQueryIndex(uint32 queryIndex);

private:
	struct queryFragment 
	{
		uint32 queryIndex;
		uint64 m_finishCommandBuffer;
		bool isFinished;
	};

	VulkanRenderer* m_rendererVk;
	//sint32 m_queryIndex;
	std::vector<queryFragment> list_queryFragments;
	bool m_vkQueryEnded{};
	bool m_hasActiveQuery{};
	bool m_hasActiveFragment{};
	uint64 m_finishCommandBuffer;
	uint64 m_acccumulatedSum;
};

bool LatteQueryObjectVk::getResult(uint64& numSamplesPassed)
{
	if (!m_vkQueryEnded)
		return false;
	if (!m_rendererVk->HasCommandBufferFinished(m_finishCommandBuffer))
		return false;
	handleFinishedFragments();
	if (!list_queryFragments.empty())
	{
		// can only happen if the results are read directly from the query pool
		cemu_assert_debug(m_rendererVk->m_featureControl.queriesInsideRenderPass);
		return false;
	}
	numSamplesPassed = m_acccumulatedSum;
	//numSamplesPassed = m_rendererVk->m_occlusionQueries.ptrQueryResults[m_queryIndex];
	return true;
}

void LatteQueryObjectVk::beginFragment()
{
	const bool insideRenderPass = m_rendererVk->m_featureControl.queriesInsideRenderPass;
	if (!insideRenderPass)
		m_rendererVk->draw_endRenderPass(VulkanRenderer::RenderPassEndReason::Query);

	handleFinishedFragments();
	uint32 newQueryIndex = acquireQueryIndex();

	queryFragment qf{};
	qf.queryIndex = newQueryIndex;
	qf.isFinished = false;
	qf.m_finishCommandBuffer = 0;
	list_queryFragments.emplace_back(qf);


	// indices are only reused after the GPU has finished the previous query, so resetting on the host is safe
	if (insideRenderPass)
		vkResetQueryPoolEXT(m_rendererVk->m_logicalDevice, m_rendererVk->m_occlusionQueries.queryPool, newQueryIndex, 1);
	else
		vkCmdResetQueryPool(m_rendererVk->m_state.currentCommandBuffer, m_rendererVk->m_occlusionQueries.queryPool, newQueryIndex, 1);
	vkCmdBeginQuery(m_rendererVk->m_state.currentCommandBuffer, m_rendererVk->m_occlusionQueries.queryPool, newQueryIndex, VK_QUERY_CONTROL_PRECISE_BIT);
	// todo - we already synchronize with command buffers, should we also set wait bits?

	m_hasActiveFragment = true;
}

void LatteQueryObjectVk::begin()
{
	m_vkQueryEnded = false;
	m_hasActiveQuery = true;
	if (m_rendererVk->m_featureControl.queriesInsideRenderPass)
	{
		// the actual query is started by the next draw. See occlusionQuery_resumeInRenderPass()
		m_rendererVk->m_occlusionQueries.activeQuery = this;
		return;
	}
	beginFragment();
}

void LatteQueryObjectVk::endFragment()
{
	if (m_rendererVk->m_featureControl.queriesInsideRenderPass)
	{
		// always called within the same renderpass as beginFragment(). The result is read from the query pool once the command buffer has finished
		cemu_assert_debug(m_hasActiveFragment);
		cemu_assert_debug(m_rendererVk->m_state.activeRenderpassFBO);
		auto& fragment = list_queryFragments.back();
		vkCmdEndQuery(m_rendererVk->m_state.currentCommandBuffer, m_rendererVk->m_occlusionQueries.queryPool, fragment.queryIndex);
		fragment.m_finishCommandBuffer = m_rendererVk->GetCurrentCommandBufferId();
		fragment.isFinished = true;
		m_hasActiveFragment = false;
		m_rendererVk->m_renderPassSplitSkipped = true;
		return;
	}
	m_rendererVk->draw_endRenderPass(VulkanRenderer::RenderPassEndReason::Query);

	cemu_assert_debug(m_hasActiveFragment);
	uint32 queryIndex = list_queryFragments.back().queryIndex;
	vkCmdEndQuery(m_rendererVk->m_state.currentCommandBuffer, m_rendererVk->m_occlusionQueries.queryPool, queryIndex);

	vkCmdCopyQueryPoolResults(m_rendererVk->m_state.currentCommandBuffer, m_rendererVk->m_occlusionQueries.queryPool, queryIndex, 1, m_rendererVk->m_occlusionQueries.bufferQueryResults, queryIndex * sizeof(uint64), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
	if (m_rendererVk->m_occlusionQueries.requiresInvalidate)
		m_rendererVk->barrier_bufferRange<VulkanRenderer::TRANSFER_WRITE, VulkanRenderer::HOST_READ>(m_rendererVk->m_occlusionQueries.bufferQueryResults, queryIndex * sizeof(uint64), sizeof(uint64));
	list_queryFragments.back().m_finishCommandBuffer = m_rendererVk->GetCurrentCommandBufferId();
	list_queryFragments.back().isFinished = true;
	m_hasActiveFragment = false;
}

void LatteQueryObjectVk::handleFinishedFragments()
{
	// remove finished fragments and add to m_acccumulatedSum
	while (!list_queryFragments.empty())
	{
		auto& it = list_queryFragments.front();
		if (!it.isFinished)
			break;
		if (!m_rendererVk->HasCommandBufferFinished(it.m_finishCommandBuffer))
			break;
		if (m_rendererVk->m_featureControl.queriesInsideRenderPass)
		{
			uint64 result = 0;
			if (vkGetQueryPoolResults(m_rendererVk->m_logicalDevice, m_rendererVk->m_occlusionQueries.queryPool, it.queryIndex, 1, sizeof(result), &result, sizeof(result), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
				break; // not available yet, try again later
			m_acccumulatedSum += result;
			releaseQueryIndex(it.queryIndex);
			list_queryFragments.erase(list_queryFragments.begin());
			continue;
		}
		if (m_rendererVk->m_occlusionQueries.requiresInvalidate)
			m_rendererVk->memoryManager->InvalidateReadbackMemory(m_rendererVk->m_occlusionQueries.memoryQueryResults, it.queryIndex * sizeof(uint64), sizeof(uint64));
		m_acccumulatedSum += m_rendererVk->m_occlusionQueries.ptrQueryResults[it.queryIndex];
		releaseQueryIndex(it.queryIndex);
		list_queryFragments.erase(list_queryFragments.begin());
	}
}

uint32 LatteQueryObjectVk::acquireQueryIndex()
{
	if (m_rendererVk->m_occlusionQueries.list_availableQueryIndices.empty())
	{
		cemuLog_log(LogType::Force, "Vulkan-Error: Exhausted query pool");
		assert_dbg();
	}
	uint32 queryIndex = m_rendererVk->m_occlusionQueries.list_availableQueryIndices.back();
	m_rendererVk->m_occlusionQueries.list_availableQueryIndices.pop_back();
	return queryIndex;
}

void LatteQueryObjectVk::releaseQueryIndex(uint32 queryIndex)
{
	m_rendererVk->m_occlusionQueries.list_availableQueryIndices.emplace_back(queryIndex);
}

void LatteQueryObjectVk::end()
{
	const bool insideRenderPass = m_rendererVk->m_featureControl.queriesInsideRenderPass;
	cemu_assert_debug(insideRenderPass || !list_queryFragments.empty()); // without draws there are no fragments if queries are inside of renderpasses
	if(m_hasActiveFragment)
		endFragment();
	if (m_rendererVk->m_occlusionQueries.activeQuery == this)
		m_rendererVk->m_occlusionQueries.activeQuery = nullptr;
	m_vkQueryEnded = true;
	m_hasActiveQuery = false;
	m_finishCommandBuffer = m_rendererVk->GetCurrentCommandBufferId();
	m_rendererVk->m_occlusionQueries.m_lastCommandBuffer = m_finishCommandBuffer;
	m_rendererVk->RequestSubmitSoon(insideRenderPass); // make sure the current command buffer gets submitted soon
	m_rendererVk->RequestSubmitOnIdle();
}

LatteQueryObject* VulkanRenderer::occlusionQuery_create()
{
	// create query pool if it doesn't already exist
	if(m_occlusionQueries.queryPool == VK_NULL_HANDLE)
	{ 
		VkQueryPoolCreateInfo queryPoolCreateInfo{};
		queryPoolCreateInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		queryPoolCreateInfo.flags = 0;
		queryPoolCreateInfo.queryType = VK_QUERY_TYPE_OCCLUSION;
		queryPoolCreateInfo.queryCount = OCCLUSION_QUERY_POOL_SIZE;
		queryPoolCreateInfo.pipelineStatistics = 0;
		auto r = vkCreateQueryPool(m_logicalDevice, &queryPoolCreateInfo, nullptr, &m_occlusionQueries.queryPool);
		if (r != VK_SUCCESS)
		{
			cemuLog_log(LogType::Force, "Vulkan-Error: Failed to create query pool with error {}", (sint32)r);
			return nullptr;
		}
	}
	LatteQueryObjectVk* queryObjVk = nullptr;
	if (m_occlusionQueries.list_cachedQueries.empty())
	{
		queryObjVk = new LatteQueryObjectVk(this);
	}
	else
	{
		queryObjVk = m_occlusionQueries.list_cachedQueries.front();
		m_occlusionQueries.list_cachedQueries.erase(m_occlusionQueries.list_cachedQueries.begin()+0);
	}
	queryObjVk->queryEnded = false;
	queryObjVk->queryEventStart = 0;
	queryObjVk->queryEventEnd = 0;
	queryObjVk->m_vkQueryEnded = false;
	queryObjVk->m_acccumulatedSum = 0;
	cemu_assert_debug(queryObjVk->list_queryFragments.empty()); // query fragment list should always be cleared in _destroy()
	m_occlusionQueries.list_currentlyActiveQueries.emplace_back(queryObjVk);
	return queryObjVk;
}

void VulkanRenderer::occlusionQuery_destroy(LatteQueryObject* queryObj)
{
	LatteQueryObjectVk* queryObjVk = static_cast<LatteQueryObjectVk*>(queryObj);
	m_occlusionQueries.list_currentlyActiveQueries.erase(std::remove(m_occlusionQueries.list_currentlyActiveQueries.begin(), m_occlusionQueries.list_currentlyActiveQueries.end(), queryObj), m_occlusionQueries.list_currentlyActiveQueries.end());
	m_occlusionQueries.list_cachedQueries.emplace_back(queryObjVk);
	for (auto& it : queryObjVk->list_queryFragments)
		queryObjVk->releaseQueryIndex(it.queryIndex);
	queryObjVk->list_queryFragments.clear();
}

void VulkanRenderer::occlusionQuery_flush()
{
	WaitCommandBufferFinished(m_occlusionQueries.m_lastCommandBuffer);
}

void VulkanRenderer::occlusionQuery_updateState()
{
	// check for finished command buffers here since query states are tied to buffers
	ProcessFinishedCommandBuffers();
}

// called right before a draw, the renderpass is already active
void VulkanRenderer::occlusionQuery_resumeInRenderPass()
{
	LatteQueryObjectVk* query = m_occlusionQueries.activeQuery;
	if (query && !query->m_hasActiveFragment)
		query->beginFragment();
}

// called right before the renderpass ends. If the query is still active it will continue in the next renderpass
void VulkanRenderer::occlusionQuery_suspendInRenderPass()
{
	LatteQueryObjectVk* query = m_occlusionQueries.activeQuery;
	if (query && query->m_hasActiveFragment)
		query->endFragment();
}

void VulkanRenderer::occlusionQuery_notifyEndCommandBuffer()
{
	if (m_featureControl.queriesInsideRenderPass)
		return; // already handled by draw_endRenderPass()
	for (auto& it : m_occlusionQueries.list_currentlyActiveQueries)
		if(it->m_hasActiveQuery)
			it->endFragment();
}

void VulkanRenderer::occlusionQuery_notifyBeginCommandBuffer()
{
	if (m_featureControl.queriesInsideRenderPass)
		return;
	for (auto& it : m_occlusionQueries.list_currentlyActiveQueries)
		if (it->m_hasActiveQuery)
			it->beginFragment();
}
