#pragma once

void LatteBufferCache_init(size_t bufferSize);
void LatteBufferCache_UnloadAll();

uint32 LatteBufferCache_retrieveDataInCache(MPTR physAddress, uint32 size);
void LatteBufferCache_copyStreamoutDataToCache(MPTR physAddress, uint32 size, uint32 streamoutBufferOffset);
void LatteBufferCache_invalidate(MPTR physAddress, uint32 size);

void LatteBufferCache_notifyDCFlush(MPTR address, uint32 size);
void LatteBufferCache_processDCFlushQueue();

void LatteBufferCache_processDeallocations();
void LatteBufferCache_incrementalCleanup();

void LatteBufferCache_getStats(uint32& heapSize, uint32& allocationSize, uint32& allocNum);

void LatteBufferCache_notifySwapTVScanBuffer();

// counts updates of data which is in use by the commands that are currently being recorded
struct LatteBufferCacheRelocationStats
{
	uint32 relocated; // moved to a new location
	// not moved because of:
	uint32 streamoutPage; // page contains streamout data
	uint32 streamoutNode; // another page of the same node contains streamout data
	uint32 nodeTooLarge;
	uint32 pendingModification; // other pages are modified in RAM, but not flushed yet
	uint32 outOfMemory;
};
extern LatteBufferCacheRelocationStats g_bufferCacheRelocationStats;
