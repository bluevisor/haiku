/*
 * Copyright 2023, Jérôme Duval, jerome.duval@gmail.com.
 * Distributed under the terms of the MIT License.
 */


#include <new>

#include <graphic_driver.h>

#include <bus/PCI.h>
#include <condition_variable.h>
#include <fs/select_sync_pool.h>
#include <kernel.h>
#include <lock.h>
#include <team.h>
#include <virtio.h>
#include <virtio_gpu_3d.h>
#include <virtio_info.h>
#include <vm/vm.h>

#include <util/AutoLock.h>
#include <util/DoublyLinkedList.h>

#include <debug.h>

#include "viogpu.h"


#define VIRTIO_GPU_DRIVER_MODULE_NAME "drivers/graphics/virtio_gpu/driver_v1"
#define VIRTIO_GPU_DEVICE_MODULE_NAME "drivers/graphics/virtio_gpu/device_v1"
#define VIRTIO_GPU_RENDER_MODULE_NAME "drivers/graphics/virtio_gpu/render_v1"
#define VIRTIO_GPU_DEVICE_ID_GENERATOR	"virtio_gpu/device_id"

// virtio PCI capability for shared memory regions (virtio 1.2, 4.1.4.7)
#define VIRTIO_PCI_CAP_SHARED_MEMORY_CFG	8

// Blob sizes and their offsets in the host-visible region are multiples of
// this, so that hosts with 16 KiB pages (macOS on Apple silicon) can map them.
#define VIRTIO_GPU_BLOB_ALIGNMENT	(16 * 1024)
#define VIRTIO_GPU_MAX_COMMAND_SIZE	(512 * 1024)
#define VIRTIO_GPU_MAX_CAPSETS		8
#define VIRTIO_GPU_MAX_RINGS		64
// The display resources count up from 1; keep the 3D ones well apart.
#define VIRTIO_GPU_FIRST_3D_RESOURCE_ID	0x100000
#define VIRTIO_GPU_COMMAND_TIMEOUT	10000000


struct virtio_gpu_request : DoublyLinkedListLinkImpl<virtio_gpu_request> {
	uint8*		buffer;			// the command, followed by its response
	size_t		commandSize;
	size_t		responseSize;
	uint64		fenceId;		// tracked fence, 0 if none
	bool		done;
	bool		async;			// freed by the completion thread
};

typedef struct {
	int						resourceId;
	uint32					framebufferWidth;
	uint32					framebufferHeight;
	area_id					framebufferArea;
	addr_t					framebuffer;
	size_t					framebufferSize;
	uint32					width;
	uint32					height;
} virtio_gpu_display_info;


typedef DoublyLinkedList<virtio_gpu_request> RequestList;


struct virtio_gpu_capset {
	uint32		id;
	uint32		maxVersion;
	uint32		maxSize;
};


struct virtio_gpu_hostmem_range
	: DoublyLinkedListLinkImpl<virtio_gpu_hostmem_range> {
	uint64		offset;
	uint64		size;
};

typedef DoublyLinkedList<virtio_gpu_hostmem_range> HostmemRangeList;


struct virtio_gpu_render_file;
typedef DoublyLinkedList<virtio_gpu_render_file> RenderFileList;


struct virtio_gpu_driver_info {
	device_node*			node;
	::virtio_device			virtio_device;
	virtio_device_interface*	virtio;

	uint64 					features;
	int32					initCount;

	::virtio_queue			controlQueue;
	::virtio_queue			cursorQueue;

	// Requests in flight on the control queue. A completion thread hands
	// out their responses; fenced 3D submissions stay in pendingFences until
	// the host signals them.
	mutex					requestLock;
	ConditionVariable		requestCondition;
	RequestList				pendingFences;
	RenderFileList			selectingFiles;
	uint64					lastFenceId;
	sem_id					completionSem;
	thread_id				completionThread;

	// released by the config interrupt on VIRTIO_GPU_EVENT_DISPLAY
	sem_id					displayChangeSem;

	// serializes the display commands
	mutex					commandLock;

	virtio_gpu_display_info*	displayInfo[VIRTIO_GPU_MAX_SCANOUTS];

	thread_id				updateThread;
	bool					updateThreadRunning;

	area_id					sharedArea;
	virtio_gpu_shared_info* sharedInfo;

	// 3D
	uint32					capsetCount;
	virtio_gpu_capset		capsets[VIRTIO_GPU_MAX_CAPSETS];
	int32					nextContextId;
	int32					nextResourceId;

	// the host-visible shared memory region that blobs get mapped into
	phys_addr_t				hostmemBase;
	uint64					hostmemSize;
	mutex					hostmemLock;
	HostmemRangeList		hostmemRanges;
};


typedef struct {
	virtio_gpu_driver_info*		info;
} virtio_gpu_handle;


struct virtio_gpu_blob {
	uint32					resourceId;
	uint32					blobMem;
	uint32					blobFlags;
	uint64					size;

	bool					hostMapped;
	uint64					hostOffset;
	uint32					mapInfo;

	area_id					area;		// mapping in the client team
	team_id					team;
	void*					address;
};


struct virtio_gpu_render_file
	: DoublyLinkedListLinkImpl<virtio_gpu_render_file> {
	virtio_gpu_driver_info*	info;

	mutex					lock;
	uint32					contextId;
	uint32					capsetId;
	virtio_gpu_blob**		blobs;		// indexed by handle - 1
	uint32					blobCapacity;

	// a file bound to a fence becomes readable once it signals
	bool					fenceBound;
	uint64					fenceId;
	select_sync_pool*		selectPool;
	bool					selecting;
};


#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <fs/devfs.h>

#define ROUND_TO_PAGE_SIZE(x) (((x) + (B_PAGE_SIZE) - 1) & ~((B_PAGE_SIZE) - 1))


#define DEVICE_NAME				"virtio_gpu"
#define ACCELERANT_NAME	"virtio_gpu.accelerant"
//#define TRACE_VIRTIO_GPU
#ifdef TRACE_VIRTIO_GPU
#	define TRACE(x...) dprintf(DEVICE_NAME ": " x)
#else
#	define TRACE(x...) ;
#endif
#define ERROR(x...)			dprintf("\33[33m" DEVICE_NAME ":\33[0m " x)
#define CALLED() 			TRACE("CALLED %s\n", __PRETTY_FUNCTION__)


static device_manager_info* sDeviceManager;
static mutex sInitLock = MUTEX_INITIALIZER("virtio_gpu init");


static void virtio_gpu_vqwait(void* driverCookie, void* cookie);


const char*
get_feature_name(uint64 feature)
{
	switch (feature) {
		case VIRTIO_GPU_F_VIRGL:
			return "virgl";
		case VIRTIO_GPU_F_EDID:
			return "edid";
		case VIRTIO_GPU_F_RESOURCE_UUID:
			return "res_uuid";
		case VIRTIO_GPU_F_RESOURCE_BLOB:
			return "res_blob";
		case VIRTIO_GPU_F_CONTEXT_INIT:
			return "context_init";
	}
	return NULL;
}


//	#pragma mark - control queue


static virtio_gpu_request*
virtio_gpu_request_create(size_t commandSize, size_t responseSize)
{
	virtio_gpu_request* request = new(std::nothrow) virtio_gpu_request;
	if (request == NULL)
		return NULL;

	request->buffer = (uint8*)malloc(commandSize + responseSize);
	if (request->buffer == NULL) {
		delete request;
		return NULL;
	}
	memset(request->buffer, 0, commandSize + responseSize);

	request->commandSize = commandSize;
	request->responseSize = responseSize;
	request->fenceId = 0;
	request->done = false;
	request->async = false;
	return request;
}


static void
virtio_gpu_request_delete(virtio_gpu_request* request)
{
	free(request->buffer);
	delete request;
}


static inline virtio_gpu_ctrl_hdr*
virtio_gpu_request_header(virtio_gpu_request* request)
{
	return (virtio_gpu_ctrl_hdr*)request->buffer;
}


static inline virtio_gpu_ctrl_hdr*
virtio_gpu_request_response(virtio_gpu_request* request)
{
	return (virtio_gpu_ctrl_hdr*)(request->buffer + request->commandSize);
}


/*!	Puts \a request on the control queue, waiting for room if it is full.
	A fenced request gets the next fence id here, so that fence ids are
	increasing in queue order, as the host expects.
	Must be called with the requestLock held.
*/
static status_t
virtio_gpu_queue_request_locked(virtio_gpu_driver_info* info,
	virtio_gpu_request* request, bigtime_t deadline)
{
	uint32 maxEntries = (request->commandSize + request->responseSize)
		/ B_PAGE_SIZE + 4;
	physical_entry* entries = (physical_entry*)malloc(
		sizeof(physical_entry) * maxEntries);
	if (entries == NULL)
		return B_NO_MEMORY;

	uint32 commandCount = maxEntries;
	status_t status = get_memory_map_etc(B_SYSTEM_TEAM, request->buffer,
		request->commandSize, entries, &commandCount);
	uint32 responseCount = maxEntries - commandCount;
	if (status == B_OK) {
		status = get_memory_map_etc(B_SYSTEM_TEAM,
			request->buffer + request->commandSize, request->responseSize,
			entries + commandCount, &responseCount);
	}
	if (status != B_OK) {
		free(entries);
		return status;
	}

	virtio_gpu_ctrl_hdr* header = virtio_gpu_request_header(request);
	bool fenced = (header->flags & VIRTIO_GPU_FLAG_FENCE) != 0;
	if (request->fenceId != 0)
		info->pendingFences.Add(request);

	while (true) {
		// Waiting for room drops the lock, so the id is taken right before
		// each attempt to keep ids increasing in queue order.
		if (fenced) {
			header->fence_id = ++info->lastFenceId;
			if (request->fenceId != 0)
				request->fenceId = header->fence_id;
		}

		status = info->virtio->queue_request_v(info->controlQueue, entries,
			commandCount, responseCount, request);
		if (status != B_BUSY)
			break;

		// The queue is full; completions make room.
		status = info->requestCondition.Wait(&info->requestLock,
			B_ABSOLUTE_TIMEOUT, deadline);
		if (status == B_TIMED_OUT) {
			// not queued, so unlike a response timeout the caller keeps it
			status = B_BUSY;
			break;
		}
	}
	free(entries);

	if (status != B_OK && request->fenceId != 0)
		info->pendingFences.Remove(request);
	return status;
}


/*!	Sends \a request and waits for its response. If that times out, the
	request is left to the completion thread and B_TIMED_OUT is returned;
	the caller must not touch it anymore. In all other cases the caller
	owns the request.
*/
static status_t
virtio_gpu_send_request(virtio_gpu_driver_info* info,
	virtio_gpu_request* request)
{
	bigtime_t deadline = system_time() + VIRTIO_GPU_COMMAND_TIMEOUT;

	MutexLocker locker(info->requestLock);
	status_t status = virtio_gpu_queue_request_locked(info, request, deadline);
	if (status != B_OK)
		return status;

	while (!request->done) {
		status = info->requestCondition.Wait(&info->requestLock,
			B_ABSOLUTE_TIMEOUT, deadline);
		if (status == B_TIMED_OUT && !request->done) {
			ERROR("command %#" B_PRIx32 " timed out\n",
				virtio_gpu_request_header(request)->type);
			request->async = true;
			return B_TIMED_OUT;
		}
	}
	return B_OK;
}


static status_t
virtio_gpu_send_cmd(virtio_gpu_driver_info* info, const void* cmd,
	size_t cmdSize, void* response, size_t responseSize, bool fenced = true)
{
	virtio_gpu_request* request = virtio_gpu_request_create(cmdSize,
		responseSize);
	if (request == NULL)
		return B_NO_MEMORY;

	memcpy(request->buffer, cmd, cmdSize);
	if (fenced)
		virtio_gpu_request_header(request)->flags |= VIRTIO_GPU_FLAG_FENCE;

	status_t status = virtio_gpu_send_request(info, request);
	if (status == B_TIMED_OUT)
		return status;

	if (status == B_OK)
		memcpy(response, virtio_gpu_request_response(request), responseSize);
	virtio_gpu_request_delete(request);
	return status;
}


static bool
virtio_gpu_fence_signaled_locked(virtio_gpu_driver_info* info, uint64 fenceId)
{
	if (fenceId == 0 || fenceId > info->lastFenceId)
		return true;

	RequestList::Iterator iterator = info->pendingFences.GetIterator();
	while (virtio_gpu_request* request = iterator.Next()) {
		if (request->fenceId == fenceId)
			return false;
	}
	return true;
}


static void
virtio_gpu_notify_fence_selects_locked(virtio_gpu_driver_info* info)
{
	RenderFileList::Iterator iterator = info->selectingFiles.GetIterator();
	while (virtio_gpu_render_file* file = iterator.Next()) {
		if (file->fenceBound
			&& virtio_gpu_fence_signaled_locked(info, file->fenceId)) {
			notify_select_event_pool(file->selectPool, B_SELECT_READ);
		}
	}
}


static status_t
virtio_gpu_completion_thread(void* data)
{
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)data;

	while (acquire_sem(info->completionSem) == B_OK) {
		MutexLocker locker(info->requestLock);
		bool fenceSignaled = false;

		void* cookie;
		while (info->virtio->queue_dequeue(info->controlQueue, &cookie, NULL)) {
			virtio_gpu_request* request = (virtio_gpu_request*)cookie;
			if (request == NULL)
				continue;

			request->done = true;
			if (request->fenceId != 0) {
				info->pendingFences.Remove(request);
				fenceSignaled = true;
			}
			if (request->async) {
				virtio_gpu_ctrl_hdr* response
					= virtio_gpu_request_response(request);
				if (response->type >= VIRTIO_GPU_RESP_ERR_UNSPEC) {
					ERROR("command %#" B_PRIx32 " failed: %#" B_PRIx32 "\n",
						virtio_gpu_request_header(request)->type,
						response->type);
				}
				virtio_gpu_request_delete(request);
			}
		}

		info->requestCondition.NotifyAll();
		if (fenceSignaled)
			virtio_gpu_notify_fence_selects_locked(info);
	}
	return B_OK;
}


static void
virtio_gpu_vqwait(void* driverCookie, void* cookie)
{
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)cookie;

	release_sem_etc(info->completionSem, 1, B_DO_NOT_RESCHEDULE);
}


//	#pragma mark - display


status_t
virtio_gpu_get_display_info(virtio_gpu_driver_info* info)
{
	CALLED();
	struct virtio_gpu_ctrl_hdr hdr = {};
	struct virtio_gpu_resp_display_info displayInfo = {};

	hdr.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

	virtio_gpu_send_cmd(info, &hdr, sizeof(hdr), &displayInfo, sizeof(displayInfo));

	if (displayInfo.hdr.type != VIRTIO_GPU_RESP_OK_DISPLAY_INFO) {
		ERROR("failed getting display info\n");
		return B_ERROR;
	}

	bool anyPmodeEnabled = false;

	for(int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++) {
		if (anyPmodeEnabled == false)
			anyPmodeEnabled = displayInfo.pmodes[i].enabled;

		if (!displayInfo.pmodes[i].enabled) {
			if (info->displayInfo[i] != NULL) {
				free(info->displayInfo[i]);
				info->displayInfo[i] = NULL;
			}
			continue;
		}

		if (displayInfo.pmodes[i].enabled && info->displayInfo[i] == NULL) {
			info->displayInfo[i] = (virtio_gpu_display_info*)malloc(sizeof(virtio_gpu_display_info));
			if (info->displayInfo[i] == NULL) {
				return B_NO_MEMORY;
			}
			TRACE("enabled and allocated");
			info->displayInfo[i]->framebufferArea = -1;
		}

		info->displayInfo[i]->width = displayInfo.pmodes[i].r.width;
		info->displayInfo[i]->height = displayInfo.pmodes[i].r.height;
		TRACE("get_display_info width %" B_PRIu32 " height %" B_PRIu32 "\n",
			info->displayInfo[i]->width, info->displayInfo[i]->height);
	}

	if (!anyPmodeEnabled) {
		ERROR("all pmodes are disabled\n");
		return B_BAD_VALUE;
	}

	return B_OK;
}


status_t
virtio_gpu_get_edids(virtio_gpu_driver_info* info, int scanout)
{
	CALLED();
	struct virtio_gpu_cmd_get_edid getEdid = {};
	struct virtio_gpu_resp_edid response = {};
	getEdid.hdr.type = VIRTIO_GPU_CMD_GET_EDID;
	getEdid.scanout = scanout;

	virtio_gpu_send_cmd(info, &getEdid, sizeof(getEdid), &response, sizeof(response));

	if (response.hdr.type != VIRTIO_GPU_RESP_OK_EDID) {
		ERROR("failed getting edids %d\n", response.hdr.type);
		return B_ERROR;
	}

	info->sharedInfo->display_info[scanout].has_edid = true;
	memcpy(&info->sharedInfo->display_info[scanout].edid_raw, response.edid, sizeof(edid1_raw));
	TRACE("virtio_gpu_get_edids success\n");

	return B_OK;
}


status_t
virtio_gpu_create_2d(virtio_gpu_driver_info* info, int resourceId, int width, int height)
{
	CALLED();
	struct virtio_gpu_resource_create_2d resource = {};
	struct virtio_gpu_ctrl_hdr response = {};

	resource.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
	resource.resource_id = resourceId;
#if __HAIKU_BIG_ENDIAN
	resource.format = VIRTIO_GPU_FORMAT_X8R8G8B8_UNORM;
#else
	resource.format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
#endif
	resource.width = width;
	resource.height = height;

	virtio_gpu_send_cmd(info, &resource, sizeof(resource), &response, sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("viogpu_create_2d: failed %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_gpu_unref(virtio_gpu_driver_info* info, int resourceId)
{
	CALLED();
	struct virtio_gpu_resource_unref resource = {};
	struct virtio_gpu_ctrl_hdr response = {};

	resource.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
	resource.resource_id = resourceId;

	virtio_gpu_send_cmd(info, &resource, sizeof(resource), &response, sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("virtio_gpu_unref: failed %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_gpu_attach_backing(virtio_gpu_driver_info* info, int scanout, int resourceId)
{
	CALLED();
	struct virtio_gpu_resource_attach_backing_entries {
		struct virtio_gpu_resource_attach_backing backing;
		struct virtio_gpu_mem_entry entries[16];
	} _PACKED backing = {};
	struct virtio_gpu_ctrl_hdr response = {};

	physical_entry entries[16] = {};
	status_t status = get_memory_map((void*)info->displayInfo[scanout]->framebuffer,
		info->displayInfo[scanout]->framebufferSize, entries, 16);
	if (status != B_OK) {
		ERROR("virtio_gpu_attach_backing get_memory_map failed: %s\n", strerror(status));
		return status;
	}

	backing.backing.hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
	backing.backing.resource_id = resourceId;
	for (int i = 0; i < 16; i++) {
		if (entries[i].size == 0)
			break;
		TRACE("virtio_gpu_attach_backing %d %" B_PRIxPHYSADDR " %" B_PRIxPHYSADDR "\n", i,
			entries[i].address, entries[i].size);
		backing.entries[i].addr = entries[i].address;
		backing.entries[i].length = entries[i].size;
		backing.backing.nr_entries++;
	}

	virtio_gpu_send_cmd(info, &backing, sizeof(backing), &response, sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("virtio_gpu_attach_backing failed: %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_gpu_detach_backing(virtio_gpu_driver_info* info, int resourceId)
{
	CALLED();
	struct virtio_gpu_resource_detach_backing backing = {};
	struct virtio_gpu_ctrl_hdr response = {};

	backing.hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
	backing.resource_id = resourceId;

	virtio_gpu_send_cmd(info, &backing, sizeof(backing), &response, sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("virtio_gpu_detach_backing failed: %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_gpu_set_scanout(virtio_gpu_driver_info* info, int scanoutId, int resourceId,
    uint32 width, uint32 height)
{
	CALLED();
	struct virtio_gpu_set_scanout set_scanout = {};
	struct virtio_gpu_ctrl_hdr response = {};

	set_scanout.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
	set_scanout.scanout_id = scanoutId;
	set_scanout.resource_id = resourceId;
	set_scanout.r.width = width;
	set_scanout.r.height = height;

	virtio_gpu_send_cmd(info, &set_scanout, sizeof(set_scanout), &response, sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("virtio_gpu_set_scanout failed %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_gpu_transfer_to_host_2d(virtio_gpu_driver_info* info, int resourceId,
    uint32 width, uint32 height)
{
	struct virtio_gpu_transfer_to_host_2d transferToHost = {};
	struct virtio_gpu_ctrl_hdr response = {};

	transferToHost.hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
	transferToHost.resource_id = resourceId;
	transferToHost.r.width = width;
	transferToHost.r.height = height;

	virtio_gpu_send_cmd(info, &transferToHost, sizeof(transferToHost), &response,
		sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("virtio_gpu_transfer_to_host_2d failed %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_gpu_flush_resource(virtio_gpu_driver_info* info, int resourceId, uint32 width,
    uint32 height)
{
	struct virtio_gpu_resource_flush resourceFlush = {};
	struct virtio_gpu_ctrl_hdr response = {};

	resourceFlush.hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
	resourceFlush.resource_id = resourceId;
	resourceFlush.r.width = width;
	resourceFlush.r.height = height;

	virtio_gpu_send_cmd(info, &resourceFlush, sizeof(resourceFlush), &response, sizeof(response));

	if (response.type != VIRTIO_GPU_RESP_OK_NODATA) {
		ERROR("virtio_gpu_flush_resource failed %d\n", response.type);
		return B_ERROR;
	}

	return B_OK;
}


status_t
virtio_update_thread(void *arg)
{
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)arg;

	while (info->updateThreadRunning) {
		bigtime_t start = system_time();
		MutexLocker commandLocker(&info->commandLock);
		for (int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++) {
			if (info->displayInfo[i] == NULL)
				continue;
			virtio_gpu_transfer_to_host_2d(info, info->displayInfo[i]->resourceId,
				info->displayInfo[i]->width, info->displayInfo[i]->height);
			virtio_gpu_flush_resource(info, info->displayInfo[i]->resourceId,
				info->displayInfo[i]->width, info->displayInfo[i]->height);
		}
		bigtime_t delay = system_time() - start;
		if (delay < 20000)
			snooze(20000 - delay);
	}
	return B_OK;
}


status_t
virtio_gpu_set_display_mode(virtio_gpu_driver_info* info, int scanout, display_mode *mode)
{
	CALLED();

	ASSERT(info->displayInfo[scanout] != NULL);
	virtio_gpu_display_info& displayInfo = *info->displayInfo[scanout];
	int newResourceId = displayInfo.resourceId + VIRTIO_GPU_MAX_SCANOUTS;

	// create framebuffer area
	TRACE("virtio_gpu_set_display_mode %" B_PRIu16 " %" B_PRIu16 "\n", mode->virtual_width,
		mode->virtual_height);

	status_t status = virtio_gpu_create_2d(info, newResourceId, mode->virtual_width, mode->virtual_height);
	if (status != B_OK)
		return status;

	status = virtio_gpu_attach_backing(info, scanout, newResourceId);
	if (status != B_OK)
		return status;

	status = virtio_gpu_unref(info, displayInfo.resourceId);
	if (status != B_OK)
		return status;

	displayInfo.resourceId = newResourceId;
	displayInfo.width = mode->virtual_width;
	displayInfo.height = mode->virtual_height;

	status = virtio_gpu_set_scanout(info, scanout, 0, 0, 0);
	if (status != B_OK)
		return status;

	status = virtio_gpu_set_scanout(info, scanout, displayInfo.resourceId,
		displayInfo.width, displayInfo.height);
	if (status != B_OK)
		return status;

	status = virtio_gpu_transfer_to_host_2d(info, displayInfo.resourceId,
		displayInfo.width, displayInfo.height);
	if (status != B_OK)
		return status;

	status = virtio_gpu_flush_resource(info, displayInfo.resourceId,
		displayInfo.width, displayInfo.height);
	if (status != B_OK)
		return status;

	{
		virtio_gpu_shared_info& sharedInfo = *info->sharedInfo;
		sharedInfo.display_info[scanout].frame_buffer_area = displayInfo.framebufferArea;
		sharedInfo.display_info[scanout].frame_buffer = (uint8*)displayInfo.framebuffer;
		sharedInfo.display_info[scanout].bytes_per_row = displayInfo.width * 4;
		sharedInfo.display_info[scanout].current_mode.virtual_width = displayInfo.width;
		sharedInfo.display_info[scanout].current_mode.virtual_height = displayInfo.height;
		sharedInfo.display_info[scanout].current_mode.space = B_RGB32;
		sharedInfo.display_info[scanout].current_mode.timing = mode->timing;
	}

	return B_OK;
}


//	#pragma mark - 3D setup


static status_t
virtio_gpu_init_capsets(virtio_gpu_driver_info* info)
{
	uint32 count = 0;
	status_t status = info->virtio->read_device_config(info->virtio_device,
		offsetof(struct virtio_gpu_config, num_capsets), &count, sizeof(count));
	if (status != B_OK)
		return status;

	info->capsetCount = 0;
	for (uint32 i = 0; i < count && info->capsetCount < VIRTIO_GPU_MAX_CAPSETS;
			i++) {
		struct virtio_gpu_get_capset_info getInfo = {};
		struct virtio_gpu_resp_capset_info response = {};
		getInfo.hdr.type = VIRTIO_GPU_CMD_GET_CAPSET_INFO;
		getInfo.capset_index = i;

		status = virtio_gpu_send_cmd(info, &getInfo, sizeof(getInfo),
			&response, sizeof(response), false);
		if (status != B_OK || response.hdr.type != VIRTIO_GPU_RESP_OK_CAPSET_INFO) {
			ERROR("failed getting capset %" B_PRIu32 " info\n", i);
			continue;
		}

		virtio_gpu_capset& capset = info->capsets[info->capsetCount++];
		capset.id = response.capset_id;
		capset.maxVersion = response.capset_max_version;
		capset.maxSize = response.capset_max_size;
		dprintf(DEVICE_NAME ": capset %" B_PRIu32 " version %" B_PRIu32
			" size %" B_PRIu32 "\n", capset.id, capset.maxVersion,
			capset.maxSize);
	}
	return B_OK;
}


static virtio_gpu_capset*
virtio_gpu_find_capset(virtio_gpu_driver_info* info, uint32 id)
{
	for (uint32 i = 0; i < info->capsetCount; i++) {
		if (info->capsets[i].id == id)
			return &info->capsets[i];
	}
	return NULL;
}


/*!	Finds the host-visible shared memory region. The virtio bus manager
	doesn't expose shared memory capabilities, so this reads them from the
	PCI device the virtio device sits on.
*/
static status_t
virtio_gpu_find_hostmem(virtio_gpu_driver_info* info)
{
	pci_device_module_info* pci = NULL;
	pci_device* device = NULL;

	device_node* node = sDeviceManager->get_parent_node(info->node);
	while (node != NULL) {
		const char* bus;
		if (sDeviceManager->get_attr_string(node, B_DEVICE_BUS, &bus, false)
				== B_OK && strcmp(bus, "pci") == 0) {
			sDeviceManager->get_driver(node, (driver_module_info**)&pci,
				(void**)&device);
			sDeviceManager->put_node(node);
			break;
		}
		device_node* parent = sDeviceManager->get_parent_node(node);
		sDeviceManager->put_node(node);
		node = parent;
	}
	if (pci == NULL || device == NULL)
		return B_ENTRY_NOT_FOUND;

	uint8 capabilityOffset;
	if (pci->find_pci_capability(device, PCI_cap_id_vendspec,
			&capabilityOffset) != B_OK) {
		return B_ENTRY_NOT_FOUND;
	}

	pci_info pciInfo;
	pci->get_pci_info(device, &pciInfo);

	while (capabilityOffset != 0) {
		uint32 header = pci->read_pci_config(device, capabilityOffset, 4);
		uint8 next = (header >> 8) & 0xff;
		uint8 length = (header >> 16) & 0xff;
		uint8 cfgType = header >> 24;

		// struct virtio_pci_cap64
		if ((header & 0xff) == PCI_cap_id_vendspec
			&& cfgType == VIRTIO_PCI_CAP_SHARED_MEMORY_CFG && length >= 24) {
			uint32 barAndId = pci->read_pci_config(device,
				capabilityOffset + 4, 4);
			uint8 bar = barAndId & 0xff;
			uint8 id = (barAndId >> 8) & 0xff;
			uint64 offset = pci->read_pci_config(device, capabilityOffset + 8, 4)
				| (uint64)pci->read_pci_config(device, capabilityOffset + 16, 4)
					<< 32;
			uint64 size = pci->read_pci_config(device, capabilityOffset + 12, 4)
				| (uint64)pci->read_pci_config(device, capabilityOffset + 20, 4)
					<< 32;

			if (id == VIRTIO_GPU_SHM_ID_HOST_VISIBLE && bar < 6) {
				phys_addr_t barAddress = pciInfo.u.h0.base_registers[bar];
				if ((pciInfo.u.h0.base_register_flags[bar] & PCI_address_type)
						== PCI_address_type_64 && bar < 5) {
					barAddress |= (uint64)pciInfo.u.h0.base_registers[bar + 1]
						<< 32;
				}
				if (barAddress == 0)
					return B_DEVICE_NOT_FOUND;

				info->hostmemBase = barAddress + offset;
				info->hostmemSize = size;
				dprintf(DEVICE_NAME ": host visible region %#" B_PRIxPHYSADDR
					", %" B_PRIu64 " MiB (BAR %u)\n", info->hostmemBase,
					size / (1024 * 1024), bar);
				return B_OK;
			}
		}
		capabilityOffset = next;
	}
	return B_ENTRY_NOT_FOUND;
}


static status_t
virtio_gpu_hostmem_alloc(virtio_gpu_driver_info* info, uint64 size,
	uint64* _offset)
{
	MutexLocker locker(info->hostmemLock);

	// first fit; the list is sorted by offset
	uint64 offset = 0;
	HostmemRangeList::Iterator iterator = info->hostmemRanges.GetIterator();
	virtio_gpu_hostmem_range* next = NULL;
	while ((next = iterator.Next()) != NULL) {
		if (next->offset - offset >= size)
			break;
		offset = next->offset + next->size;
	}
	if (offset + size > info->hostmemSize)
		return B_NO_MEMORY;

	virtio_gpu_hostmem_range* range
		= new(std::nothrow) virtio_gpu_hostmem_range;
	if (range == NULL)
		return B_NO_MEMORY;
	range->offset = offset;
	range->size = size;

	if (next != NULL)
		info->hostmemRanges.InsertBefore(next, range);
	else
		info->hostmemRanges.Add(range);

	*_offset = offset;
	return B_OK;
}


static void
virtio_gpu_hostmem_free(virtio_gpu_driver_info* info, uint64 offset)
{
	MutexLocker locker(info->hostmemLock);

	HostmemRangeList::Iterator iterator = info->hostmemRanges.GetIterator();
	while (virtio_gpu_hostmem_range* range = iterator.Next()) {
		if (range->offset == offset) {
			iterator.Remove();
			delete range;
			return;
		}
	}
}


static void
virtio_gpu_config_changed(void* cookie)
{
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)cookie;
	if (info->displayChangeSem >= 0)
		release_sem_etc(info->displayChangeSem, 1, B_DO_NOT_RESCHEDULE);
}


/*!	Reads the host's preferred size for scanout 0 without touching the
	current display state. Caller must hold commandLock.
*/
static status_t
virtio_gpu_query_display_size(virtio_gpu_driver_info* info, uint32* width,
	uint32* height)
{
	struct virtio_gpu_ctrl_hdr hdr = {};
	struct virtio_gpu_resp_display_info displayInfo = {};
	hdr.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

	virtio_gpu_send_cmd(info, &hdr, sizeof(hdr), &displayInfo,
		sizeof(displayInfo));
	if (displayInfo.hdr.type != VIRTIO_GPU_RESP_OK_DISPLAY_INFO
		|| !displayInfo.pmodes[0].enabled)
		return B_ERROR;

	*width = displayInfo.pmodes[0].r.width;
	*height = displayInfo.pmodes[0].r.height;
	return B_OK;
}


static status_t
virtio_gpu_init_hw(virtio_gpu_driver_info* info)
{
	MutexLocker initLocker(sInitLock);
	if (info->initCount++ > 0)
		return B_OK;

	device_node* parent = sDeviceManager->get_parent_node(info->node);
	sDeviceManager->get_driver(parent, (driver_module_info**)&info->virtio,
		(void**)&info->virtio_device);
	sDeviceManager->put_node(parent);

	info->virtio->negotiate_features(info->virtio_device,
		VIRTIO_GPU_F_EDID | VIRTIO_GPU_F_VIRGL | VIRTIO_GPU_F_RESOURCE_BLOB
			| VIRTIO_GPU_F_CONTEXT_INIT,
		 &info->features, &get_feature_name);

	// Setup queues
	::virtio_queue virtioQueues[2];
	status_t status = info->virtio->alloc_queues(info->virtio_device, 2,
		virtioQueues, NULL);
	if (status != B_OK) {
		ERROR("queue allocation failed (%s)\n", strerror(status));
		info->initCount--;
		return status;
	}

	info->controlQueue = virtioQueues[0];
	info->cursorQueue = virtioQueues[1];

	mutex_init(&info->commandLock, "virtio_gpu command lock");
	mutex_init(&info->requestLock, "virtio_gpu request lock");
	mutex_init(&info->hostmemLock, "virtio_gpu hostmem lock");
	info->requestCondition.Init(info, "virtio_gpu request");
	info->nextContextId = 1;
	info->nextResourceId = VIRTIO_GPU_FIRST_3D_RESOURCE_ID;

	info->completionSem = create_sem(0, "virtio_gpu completion");
	if (info->completionSem < B_OK) {
		status = info->completionSem;
		goto err1;
	}

	info->completionThread = spawn_kernel_thread(virtio_gpu_completion_thread,
		"virtio_gpu completion", B_URGENT_DISPLAY_PRIORITY, info);
	if (info->completionThread < B_OK) {
		status = info->completionThread;
		goto err2;
	}
	resume_thread(info->completionThread);

	// Setup interrupt
	info->displayChangeSem = create_sem(0, "virtio_gpu display change");
	status = info->virtio->setup_interrupt(info->virtio_device,
		virtio_gpu_config_changed, info);
	if (status != B_OK) {
		ERROR("interrupt setup failed (%s)\n", strerror(status));
		goto err3;
	}

	status = info->virtio->queue_setup_interrupt(info->controlQueue,
		virtio_gpu_vqwait, info);
	if (status != B_OK) {
		ERROR("queue interrupt setup failed (%s)\n", strerror(status));
		goto err4;
	}

	if ((info->features & VIRTIO_GPU_F_VIRGL) != 0)
		virtio_gpu_init_capsets(info);
	if ((info->features & VIRTIO_GPU_F_RESOURCE_BLOB) != 0
		&& virtio_gpu_find_hostmem(info) != B_OK) {
		dprintf(DEVICE_NAME ": no host visible region\n");
	}

	return B_OK;

err4:
	info->virtio->free_interrupts(info->virtio_device);
err3:
	delete_sem(info->displayChangeSem);
	info->displayChangeSem = -1;
	{
		delete_sem(info->completionSem);
		status_t result;
		wait_for_thread(info->completionThread, &result);
	}
	info->completionSem = -1;
err2:
	delete_sem(info->completionSem);
err1:
	mutex_destroy(&info->hostmemLock);
	mutex_destroy(&info->requestLock);
	mutex_destroy(&info->commandLock);
	info->virtio->free_queues(info->virtio_device);
	info->initCount--;
	return status;
}


static void
virtio_gpu_uninit_hw(virtio_gpu_driver_info* info)
{
	MutexLocker initLocker(sInitLock);
	if (--info->initCount > 0)
		return;

	info->virtio->free_interrupts(info->virtio_device);
	delete_sem(info->displayChangeSem);
	info->displayChangeSem = -1;

	delete_sem(info->completionSem);
	status_t result;
	wait_for_thread(info->completionThread, &result);
	info->completionSem = -1;

	while (virtio_gpu_hostmem_range* range = info->hostmemRanges.RemoveHead())
		delete range;

	mutex_destroy(&info->hostmemLock);
	mutex_destroy(&info->requestLock);
	mutex_destroy(&info->commandLock);
	info->virtio->free_queues(info->virtio_device);
}


//	#pragma mark - device module API


static status_t
virtio_gpu_init_device(void* _info, void** _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_info;

	status_t status = virtio_gpu_init_hw(info);
	if (status != B_OK)
		return status;

	*_cookie = info;
	return B_OK;
}


static void
virtio_gpu_uninit_device(void* _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_cookie;

	virtio_gpu_uninit_hw(info);
}


static void
virtio_gpu_delete_framebuffers(virtio_gpu_driver_info* info)
{
	// only the scanouts the host enabled have an entry
	for (int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++) {
		if (info->displayInfo[i] == NULL)
			continue;
		delete_area(info->displayInfo[i]->framebufferArea);
		info->displayInfo[i]->framebufferArea = -1;
	}
}


static status_t
virtio_gpu_open(void* _info, const char* path, int openMode, void** _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_info;
	status_t status;
	size_t sharedSize = (sizeof(virtio_gpu_shared_info) + 7) & ~7;
	MutexLocker commandLocker;

	virtio_gpu_handle* handle = (virtio_gpu_handle*)malloc(
		sizeof(virtio_gpu_handle));
	if (handle == NULL)
		return B_NO_MEMORY;

	// displayInfo[] is cleared in init_driver and kept across opens:
	// virtio_gpu_get_display_info() reuses the entries.
	info->sharedArea = -1;
	info->sharedArea = create_area("virtio_gpu shared info",
		(void**)&info->sharedInfo, B_ANY_KERNEL_ADDRESS,
		ROUND_TO_PAGE_SIZE(sharedSize), B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA);
	if (info->sharedArea < 0)
		goto error;
	memset(info->sharedInfo, 0, sizeof(virtio_gpu_shared_info));

	commandLocker.SetTo(&info->commandLock, false, true);

	status = virtio_gpu_get_display_info(info);
	if (status != B_OK)
		goto error;

	for (int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++) {
		if (info->displayInfo[i] == NULL)
			continue;

		if ((info->features & VIRTIO_GPU_F_EDID) != 0)
			virtio_gpu_get_edids(info, i);

		virtio_gpu_display_info& displayInfo = *info->displayInfo[i];
		// so we can fit every mode
		displayInfo.framebufferWidth = 3840;
		displayInfo.framebufferHeight = 2160;

		// create framebuffer area
		displayInfo.framebufferSize =
			4 * displayInfo.framebufferWidth * displayInfo.framebufferHeight;
		displayInfo.framebufferArea = create_area("virtio_gpu framebuffer",
			(void**)&displayInfo.framebuffer,
			B_ANY_KERNEL_ADDRESS, displayInfo.framebufferSize,
			B_FULL_LOCK | B_CONTIGUOUS, B_READ_AREA | B_WRITE_AREA);
		if (displayInfo.framebufferArea < B_OK) {
			status = displayInfo.framebufferArea;
			goto error;
		}

		displayInfo.resourceId = 1 + i;
		status = virtio_gpu_create_2d(info, displayInfo.resourceId,
			displayInfo.width, displayInfo.height);
		if (status != B_OK)
			goto error;

		status = virtio_gpu_attach_backing(info, i, displayInfo.resourceId);
		if (status != B_OK)
			goto error;

		status = virtio_gpu_set_scanout(info, i, displayInfo.resourceId,
			displayInfo.width, displayInfo.height);
		if (status != B_OK)
			goto error;

		{
			virtio_gpu_shared_info& sharedInfo = *info->sharedInfo;
			sharedInfo.display_info[i].frame_buffer_area = displayInfo.framebufferArea;
			sharedInfo.display_info[i].frame_buffer = (uint8*)displayInfo.framebuffer;
			sharedInfo.display_info[i].bytes_per_row = displayInfo.width * 4;
			sharedInfo.display_info[i].current_mode.virtual_width = displayInfo.width;
			sharedInfo.display_info[i].current_mode.virtual_height = displayInfo.height;
			sharedInfo.display_info[i].current_mode.space = B_RGB32;
		}
	}
	info->updateThreadRunning = true;
	info->updateThread = spawn_kernel_thread(virtio_update_thread, "virtio_gpu update",
		B_DISPLAY_PRIORITY, info);
	if (info->updateThread < B_OK)
		goto error;
	resume_thread(info->updateThread);

	handle->info = info;

	*_cookie = handle;
	return B_OK;

error:
	virtio_gpu_delete_framebuffers(info);
	delete_area(info->sharedArea);
	info->sharedArea = -1;
	free(handle);
	return B_ERROR;
}


static status_t
virtio_gpu_close(void* cookie)
{
	virtio_gpu_handle* handle = (virtio_gpu_handle*)cookie;
	CALLED();

	virtio_gpu_driver_info* info = handle->info;
	info->updateThreadRunning = false;

	return B_OK;
}


static status_t
virtio_gpu_free(void* cookie)
{
	CALLED();
	virtio_gpu_handle* handle = (virtio_gpu_handle*)cookie;

	virtio_gpu_driver_info* info = handle->info;
	int32 result;
	wait_for_thread(info->updateThread, &result);
	info->updateThread = -1;
	virtio_gpu_delete_framebuffers(info);
	delete_area(info->sharedArea);
	info->sharedArea = -1;
	free(handle);
	return B_OK;
}


static status_t
virtio_gpu_read(void* cookie, off_t pos, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
virtio_gpu_write(void* cookie, off_t pos, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
virtio_gpu_ioctl(void* cookie, uint32 op, void* buffer, size_t length)
{
	CALLED();
	virtio_gpu_handle* handle = (virtio_gpu_handle*)cookie;
	virtio_gpu_driver_info* info = handle->info;

	TRACE("ioctl(op = %" B_PRId32 ")\n", op);

	switch (op) {
		case B_GET_ACCELERANT_SIGNATURE:
			dprintf(DEVICE_NAME ": acc: %s\n", ACCELERANT_NAME);
			if (user_strlcpy((char*)buffer, ACCELERANT_NAME,
					B_FILE_NAME_LENGTH) < B_OK)
				return B_BAD_ADDRESS;

			return B_OK;

		case VIRTIO_GPU_GET_ENABLED_SCANOUTS:
		{
			if (length != sizeof(uint32))
				return B_BAD_VALUE;

			uint32 enabled = 0;
			for (int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++) {
				if (info->displayInfo[i] != NULL)
					enabled |= 1 << i;
			}
			return user_memcpy(buffer, &enabled, sizeof(enabled));
		}

		// needed to share data between kernel and accelerant
		case VIRTIO_GPU_GET_PRIVATE_DATA:
			return user_memcpy(buffer, &info->sharedArea, sizeof(area_id));

		case VIRTIO_GPU_SET_DISPLAY_MODE:
		{
			virtio_gpu_set_display_mode_params params;
			if (length != sizeof(params))
				return B_BAD_VALUE;

			if (user_memcpy(&params, buffer, sizeof(params)) != B_OK)
				return B_BAD_ADDRESS;
			if (params.scanout >= VIRTIO_GPU_MAX_SCANOUTS)
				return B_BAD_VALUE;

			MutexLocker commandLocker(&info->commandLock);
			if (info->displayInfo[params.scanout] == NULL)
				return B_BAD_VALUE;

			return virtio_gpu_set_display_mode(info, params.scanout, &params.mode);
		}
		default:
			ERROR("ioctl: unknown message %" B_PRIx32 "\n", op);
			break;
	}


	return B_DEV_INVALID_IOCTL;
}


//	#pragma mark - render node


static status_t
virtio_gpu_check_response(const virtio_gpu_ctrl_hdr& response,
	uint32 expected, const char* what)
{
	if (response.type == expected)
		return B_OK;

	ERROR("%s failed: %#" B_PRIx32 "\n", what, response.type);
	switch (response.type) {
		case VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY:
			return B_NO_MEMORY;
		case VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER:
		case VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID:
		case VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID:
			return B_BAD_VALUE;
	}
	return B_ERROR;
}


static status_t
virtio_gpu_simple_cmd(virtio_gpu_driver_info* info, const void* cmd,
	size_t cmdSize, const char* what)
{
	struct virtio_gpu_ctrl_hdr response = {};
	status_t status = virtio_gpu_send_cmd(info, cmd, cmdSize, &response,
		sizeof(response), false);
	if (status != B_OK)
		return status;
	return virtio_gpu_check_response(response, VIRTIO_GPU_RESP_OK_NODATA, what);
}


/*!	Copies \a size bytes of a client command stream behind a SUBMIT_3D
	header into a new request.
*/
static status_t
virtio_gpu_create_submit(uint32 contextId, uint64 command, uint32 size,
	virtio_gpu_request** _request)
{
	if (size > VIRTIO_GPU_MAX_COMMAND_SIZE)
		return B_BAD_VALUE;
	if (size > 0 && !IS_USER_ADDRESS((void*)(addr_t)command))
		return B_BAD_ADDRESS;

	virtio_gpu_request* request = virtio_gpu_request_create(
		sizeof(virtio_gpu_cmd_submit) + size, sizeof(virtio_gpu_ctrl_hdr));
	if (request == NULL)
		return B_NO_MEMORY;

	virtio_gpu_cmd_submit* submit = (virtio_gpu_cmd_submit*)request->buffer;
	submit->hdr.type = VIRTIO_GPU_CMD_SUBMIT_3D;
	submit->hdr.ctx_id = contextId;
	submit->size = size;
	if (size > 0 && user_memcpy(submit + 1, (void*)(addr_t)command, size)
			!= B_OK) {
		virtio_gpu_request_delete(request);
		return B_BAD_ADDRESS;
	}

	*_request = request;
	return B_OK;
}


static virtio_gpu_blob*
virtio_gpu_lookup_blob(virtio_gpu_render_file* file, uint32 handle)
{
	if (handle == 0 || handle > file->blobCapacity)
		return NULL;
	return file->blobs[handle - 1];
}


static status_t
virtio_gpu_add_blob(virtio_gpu_render_file* file, virtio_gpu_blob* blob,
	uint32* _handle)
{
	for (uint32 i = 0; i < file->blobCapacity; i++) {
		if (file->blobs[i] == NULL) {
			file->blobs[i] = blob;
			*_handle = i + 1;
			return B_OK;
		}
	}

	uint32 capacity = file->blobCapacity == 0 ? 64 : file->blobCapacity * 2;
	virtio_gpu_blob** blobs = (virtio_gpu_blob**)realloc(file->blobs,
		capacity * sizeof(virtio_gpu_blob*));
	if (blobs == NULL)
		return B_NO_MEMORY;
	memset(blobs + file->blobCapacity, 0,
		(capacity - file->blobCapacity) * sizeof(virtio_gpu_blob*));

	blobs[file->blobCapacity] = blob;
	*_handle = file->blobCapacity + 1;
	file->blobs = blobs;
	file->blobCapacity = capacity;
	return B_OK;
}


static void
virtio_gpu_unmap_blob_area(virtio_gpu_blob* blob)
{
	if (blob->area < 0)
		return;

	// fails harmlessly when the team is already gone
	vm_delete_area(blob->team, blob->area, true);
	blob->area = -1;
	blob->address = NULL;
}


static void
virtio_gpu_destroy_blob(virtio_gpu_render_file* file, virtio_gpu_blob* blob)
{
	virtio_gpu_driver_info* info = file->info;

	// The team's mapping has to go before the host takes the memory away.
	virtio_gpu_unmap_blob_area(blob);

	if (blob->hostMapped) {
		struct virtio_gpu_resource_unmap_blob unmap = {};
		unmap.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB;
		unmap.resource_id = blob->resourceId;
		if (virtio_gpu_simple_cmd(info, &unmap, sizeof(unmap), "unmap blob")
				== B_OK) {
			virtio_gpu_hostmem_free(info, blob->hostOffset);
		}
	}

	struct virtio_gpu_ctx_resource detach = {};
	detach.hdr.type = VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE;
	detach.hdr.ctx_id = file->contextId;
	detach.resource_id = blob->resourceId;
	virtio_gpu_simple_cmd(info, &detach, sizeof(detach), "detach resource");

	struct virtio_gpu_resource_unref unref = {};
	unref.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
	unref.resource_id = blob->resourceId;
	virtio_gpu_simple_cmd(info, &unref, sizeof(unref), "unref resource");

	delete blob;
}


static status_t
virtio_gpu_render_getparam(virtio_gpu_render_file* file,
	virtio_gpu_3d_getparam& args)
{
	virtio_gpu_driver_info* info = file->info;

	switch (args.param) {
		case VIRTIO_GPU_3D_PARAM_3D_FEATURES:
			args.value = (info->features & VIRTIO_GPU_F_VIRGL) != 0;
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_CAPSET_QUERY_FIX:
		case VIRTIO_GPU_3D_PARAM_EXPLICIT_DEBUG_NAME:
			args.value = 1;
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_RESOURCE_BLOB:
			args.value = (info->features & VIRTIO_GPU_F_RESOURCE_BLOB) != 0;
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_HOST_VISIBLE:
			args.value = info->hostmemSize != 0;
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_CROSS_DEVICE:
			args.value = 0;
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_CONTEXT_INIT:
			args.value = (info->features & VIRTIO_GPU_F_CONTEXT_INIT) != 0;
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_SUPPORTED_CAPSET_IDS:
			args.value = 0;
			for (uint32 i = 0; i < info->capsetCount; i++) {
				if (info->capsets[i].id < 64)
					args.value |= 1ULL << info->capsets[i].id;
			}
			return B_OK;
		case VIRTIO_GPU_3D_PARAM_BLOB_ALIGNMENT:
			args.value = VIRTIO_GPU_BLOB_ALIGNMENT;
			return B_OK;
	}
	return B_BAD_VALUE;
}


static status_t
virtio_gpu_render_get_caps(virtio_gpu_render_file* file,
	const virtio_gpu_3d_get_caps& args)
{
	virtio_gpu_driver_info* info = file->info;

	virtio_gpu_capset* capset = virtio_gpu_find_capset(info, args.cap_set_id);
	if (capset == NULL || args.cap_set_ver > capset->maxVersion)
		return B_BAD_VALUE;
	if (!IS_USER_ADDRESS((void*)(addr_t)args.addr))
		return B_BAD_ADDRESS;

	virtio_gpu_request* request = virtio_gpu_request_create(
		sizeof(virtio_gpu_get_capset),
		sizeof(virtio_gpu_resp_capset) + capset->maxSize);
	if (request == NULL)
		return B_NO_MEMORY;

	virtio_gpu_get_capset* get = (virtio_gpu_get_capset*)request->buffer;
	get->hdr.type = VIRTIO_GPU_CMD_GET_CAPSET;
	get->capset_id = capset->id;
	get->capset_version = args.cap_set_ver;

	status_t status = virtio_gpu_send_request(info, request);
	if (status == B_TIMED_OUT)
		return status;

	virtio_gpu_resp_capset* response
		= (virtio_gpu_resp_capset*)virtio_gpu_request_response(request);
	if (status == B_OK) {
		status = virtio_gpu_check_response(response->hdr,
			VIRTIO_GPU_RESP_OK_CAPSET, "get capset");
	}
	if (status == B_OK) {
		status = user_memcpy((void*)(addr_t)args.addr, response->capset_data,
			min_c(args.size, capset->maxSize));
	}
	virtio_gpu_request_delete(request);
	return status;
}


static status_t
virtio_gpu_render_context_init(virtio_gpu_render_file* file,
	const virtio_gpu_3d_context_init& args)
{
	virtio_gpu_driver_info* info = file->info;

	virtio_gpu_3d_context_set_param params[8];
	if (args.num_params > B_COUNT_OF(params))
		return B_BAD_VALUE;
	if (!IS_USER_ADDRESS((void*)(addr_t)args.ctx_set_params)
		|| user_memcpy(params, (void*)(addr_t)args.ctx_set_params,
			args.num_params * sizeof(params[0])) != B_OK) {
		return B_BAD_ADDRESS;
	}

	uint32 capsetId = 0;
	char name[64] = {};
	for (uint32 i = 0; i < args.num_params; i++) {
		switch (params[i].param) {
			case VIRTIO_GPU_3D_CONTEXT_PARAM_CAPSET_ID:
				capsetId = params[i].value;
				break;
			case VIRTIO_GPU_3D_CONTEXT_PARAM_NUM_RINGS:
				if (params[i].value > VIRTIO_GPU_MAX_RINGS)
					return B_BAD_VALUE;
				break;
			case VIRTIO_GPU_3D_CONTEXT_PARAM_POLL_RINGS_MASK:
				// fences are always waited for through the driver
				break;
			case VIRTIO_GPU_3D_CONTEXT_PARAM_DEBUG_NAME:
				if (!IS_USER_ADDRESS((void*)(addr_t)params[i].value)
					|| user_strlcpy(name, (const char*)(addr_t)params[i].value,
						sizeof(name)) < B_OK) {
					return B_BAD_ADDRESS;
				}
				break;
			default:
				return B_BAD_VALUE;
		}
	}

	if (capsetId != 0 && (virtio_gpu_find_capset(info, capsetId) == NULL
			|| (info->features & VIRTIO_GPU_F_CONTEXT_INIT) == 0)) {
		return B_BAD_VALUE;
	}
	if (name[0] == '\0') {
		snprintf(name, sizeof(name), "team %" B_PRId32,
			team_get_current_team_id());
	}

	MutexLocker locker(file->lock);
	if (file->contextId != 0)
		return B_BUSY;

	uint32 contextId = atomic_add(&info->nextContextId, 1);

	struct virtio_gpu_ctx_create create = {};
	create.hdr.type = VIRTIO_GPU_CMD_CTX_CREATE;
	create.hdr.ctx_id = contextId;
	create.context_init = capsetId & VIRTIO_GPU_CONTEXT_INIT_CAPSET_ID_MASK;
	create.nlen = strnlen(name, sizeof(create.debug_name));
	memcpy(create.debug_name, name, create.nlen);

	status_t status = virtio_gpu_simple_cmd(info, &create, sizeof(create),
		"create context");
	if (status != B_OK)
		return status;

	file->contextId = contextId;
	file->capsetId = capsetId;
	return B_OK;
}


static status_t
virtio_gpu_render_create_blob(virtio_gpu_render_file* file,
	virtio_gpu_3d_resource_create_blob& args)
{
	virtio_gpu_driver_info* info = file->info;

	if ((info->features & VIRTIO_GPU_F_RESOURCE_BLOB) == 0)
		return B_NOT_SUPPORTED;
	// Only host memory for now: Venus allocates everything that way.
	if (args.blob_mem != VIRTIO_GPU_BLOB_MEM_HOST3D)
		return B_NOT_SUPPORTED;
	if (args.size == 0 || args.size % VIRTIO_GPU_BLOB_ALIGNMENT != 0)
		return B_BAD_VALUE;
	if ((args.blob_flags & ~(VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE
			| VIRTIO_GPU_BLOB_FLAG_USE_SHAREABLE)) != 0) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(file->lock);
	if (file->contextId == 0)
		return B_BAD_VALUE;

	status_t status;
	if (args.cmd_size > 0) {
		// The command creates the host memory that blob_id refers to.
		virtio_gpu_request* request;
		status = virtio_gpu_create_submit(file->contextId, args.cmd,
			args.cmd_size, &request);
		if (status != B_OK)
			return status;

		status = virtio_gpu_send_request(info, request);
		if (status == B_TIMED_OUT)
			return status;
		if (status == B_OK) {
			status = virtio_gpu_check_response(
				*virtio_gpu_request_response(request),
				VIRTIO_GPU_RESP_OK_NODATA, "blob command");
		}
		virtio_gpu_request_delete(request);
		if (status != B_OK)
			return status;
	}

	virtio_gpu_blob* blob = new(std::nothrow) virtio_gpu_blob;
	if (blob == NULL)
		return B_NO_MEMORY;
	blob->resourceId = atomic_add(&info->nextResourceId, 1);
	blob->blobMem = args.blob_mem;
	blob->blobFlags = args.blob_flags;
	blob->size = args.size;
	blob->hostMapped = false;
	blob->hostOffset = 0;
	blob->mapInfo = 0;
	blob->area = -1;
	blob->team = -1;
	blob->address = NULL;

	struct virtio_gpu_resource_create_blob create = {};
	create.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
	create.hdr.ctx_id = file->contextId;
	create.resource_id = blob->resourceId;
	create.blob_mem = args.blob_mem;
	create.blob_flags = args.blob_flags;
	create.blob_id = args.blob_id;
	create.size = args.size;
	status = virtio_gpu_simple_cmd(info, &create, sizeof(create), "create blob");
	if (status != B_OK) {
		delete blob;
		return status;
	}

	struct virtio_gpu_ctx_resource attach = {};
	attach.hdr.type = VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE;
	attach.hdr.ctx_id = file->contextId;
	attach.resource_id = blob->resourceId;
	status = virtio_gpu_simple_cmd(info, &attach, sizeof(attach),
		"attach resource");

	uint32 handle = 0;
	if (status == B_OK)
		status = virtio_gpu_add_blob(file, blob, &handle);
	if (status != B_OK) {
		struct virtio_gpu_resource_unref unref = {};
		unref.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
		unref.resource_id = blob->resourceId;
		virtio_gpu_simple_cmd(info, &unref, sizeof(unref), "unref resource");
		delete blob;
		return status;
	}

	args.bo_handle = handle;
	args.res_handle = blob->resourceId;
	return B_OK;
}


static status_t
virtio_gpu_render_map(virtio_gpu_render_file* file, virtio_gpu_3d_map& args)
{
	virtio_gpu_driver_info* info = file->info;

	MutexLocker locker(file->lock);
	virtio_gpu_blob* blob = virtio_gpu_lookup_blob(file, args.handle);
	if (blob == NULL)
		return B_BAD_VALUE;
	if ((blob->blobFlags & VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE) == 0
		|| info->hostmemSize == 0) {
		return B_NOT_ALLOWED;
	}

	team_id team = team_get_current_team_id();
	if (blob->area >= 0) {
		if (blob->team != team)
			return B_BUSY;
		args.area = blob->area;
		args.address = (addr_t)blob->address;
		return B_OK;
	}

	if (!blob->hostMapped) {
		uint64 offset;
		status_t status = virtio_gpu_hostmem_alloc(info, blob->size, &offset);
		if (status != B_OK)
			return status;

		struct virtio_gpu_resource_map_blob map = {};
		struct virtio_gpu_resp_map_info response = {};
		map.hdr.type = VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB;
		map.hdr.ctx_id = file->contextId;
		map.resource_id = blob->resourceId;
		map.offset = offset;
		status = virtio_gpu_send_cmd(info, &map, sizeof(map), &response,
			sizeof(response), false);
		if (status == B_OK) {
			status = virtio_gpu_check_response(response.hdr,
				VIRTIO_GPU_RESP_OK_MAP_INFO, "map blob");
		}
		if (status != B_OK) {
			if (status != B_TIMED_OUT)
				virtio_gpu_hostmem_free(info, offset);
			return status;
		}

		blob->hostMapped = true;
		blob->hostOffset = offset;
		blob->mapInfo = response.map_info;
	}

	// Device memory (the uncached default) would fault on unaligned
	// accesses, which memcpy() does all the time; write combining is the
	// closest normal memory type.
	uint32 memoryType = B_WRITE_BACK_MEMORY;
	switch (blob->mapInfo & VIRTIO_GPU_MAP_CACHE_MASK) {
		case VIRTIO_GPU_MAP_CACHE_UNCACHED:
		case VIRTIO_GPU_MAP_CACHE_WC:
			memoryType = B_WRITE_COMBINING_MEMORY;
			break;
	}

	// B_SHARED_AREA: fork() copies every other area copy-on-write, which
	// would detach the parent from the host memory (the Venus ring stalls)
	// and leave device pages in a private cache (the kernel hangs on exit).
	void* address = NULL;
	area_id area = vm_map_physical_memory(team, "virtio_gpu blob", &address,
		B_ANY_ADDRESS | memoryType, blob->size,
		B_READ_AREA | B_WRITE_AREA | B_SHARED_AREA,
		info->hostmemBase + blob->hostOffset, false);
	if (area < 0)
		return area;

	blob->area = area;
	blob->team = team;
	blob->address = address;

	args.area = area;
	args.address = (addr_t)address;
	return B_OK;
}


static status_t
virtio_gpu_render_execbuffer(virtio_gpu_render_file* file,
	virtio_gpu_3d_execbuffer& args)
{
	virtio_gpu_driver_info* info = file->info;

	if ((args.flags & ~(VIRTIO_GPU_3D_EXECBUF_FENCE
			| VIRTIO_GPU_3D_EXECBUF_RING_IDX)) != 0) {
		return B_BAD_VALUE;
	}
	if ((args.flags & VIRTIO_GPU_3D_EXECBUF_RING_IDX) != 0
		&& args.ring_idx >= VIRTIO_GPU_MAX_RINGS) {
		return B_BAD_VALUE;
	}

	uint32 contextId;
	{
		MutexLocker locker(file->lock);
		contextId = file->contextId;
	}
	if (contextId == 0)
		return B_BAD_VALUE;

	virtio_gpu_request* request;
	status_t status = virtio_gpu_create_submit(contextId, args.command,
		args.size, &request);
	if (status != B_OK)
		return status;

	virtio_gpu_ctrl_hdr* header = virtio_gpu_request_header(request);
	if ((args.flags & VIRTIO_GPU_3D_EXECBUF_FENCE) != 0) {
		header->flags = VIRTIO_GPU_FLAG_FENCE;
		if ((args.flags & VIRTIO_GPU_3D_EXECBUF_RING_IDX) != 0) {
			header->flags |= VIRTIO_GPU_FLAG_INFO_RING_IDX;
			header->ring_idx = args.ring_idx;
		}
		// marks it as tracked; the queue assigns the real id
		request->fenceId = 1;
	}
	request->async = true;

	MutexLocker locker(info->requestLock);
	status = virtio_gpu_queue_request_locked(info, request,
		system_time() + VIRTIO_GPU_COMMAND_TIMEOUT);
	if (status != B_OK) {
		virtio_gpu_request_delete(request);
		return status;
	}

	// The completion thread may free the request once the lock is released.
	args.fence_id = request->fenceId;
	return B_OK;
}


static status_t
virtio_gpu_render_fence_wait(virtio_gpu_render_file* file,
	const virtio_gpu_3d_fence& args)
{
	virtio_gpu_driver_info* info = file->info;

	uint32 flags = B_CAN_INTERRUPT;
	bigtime_t deadline = 0;
	if (args.timeout >= 0) {
		flags |= B_ABSOLUTE_TIMEOUT;
		deadline = system_time() + args.timeout;
	}

	MutexLocker locker(info->requestLock);
	while (!virtio_gpu_fence_signaled_locked(info, args.fence_id)) {
		if (args.timeout == 0)
			return B_TIMED_OUT;
		status_t status = info->requestCondition.Wait(&info->requestLock,
			flags, deadline);
		if (status == B_TIMED_OUT || status == B_INTERRUPTED) {
			if (virtio_gpu_fence_signaled_locked(info, args.fence_id))
				break;
			return status;
		}
	}
	return B_OK;
}


static status_t
virtio_gpu_render_init_device(void* _info, void** _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_info;

	status_t status = virtio_gpu_init_hw(info);
	if (status != B_OK)
		return status;

	*_cookie = info;
	return B_OK;
}


static status_t
virtio_gpu_render_open(void* _info, const char* path, int openMode,
	void** _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_info;

	virtio_gpu_render_file* file = new(std::nothrow) virtio_gpu_render_file;
	if (file == NULL)
		return B_NO_MEMORY;

	file->info = info;
	mutex_init(&file->lock, "virtio_gpu render file");
	file->contextId = 0;
	file->capsetId = 0;
	file->blobs = NULL;
	file->blobCapacity = 0;
	file->fenceBound = false;
	file->fenceId = 0;
	file->selectPool = NULL;
	file->selecting = false;

	*_cookie = file;
	return B_OK;
}


static status_t
virtio_gpu_render_close(void* cookie)
{
	return B_OK;
}


static status_t
virtio_gpu_render_free(void* cookie)
{
	virtio_gpu_render_file* file = (virtio_gpu_render_file*)cookie;
	virtio_gpu_driver_info* info = file->info;

	{
		MutexLocker locker(info->requestLock);
		if (file->selecting) {
			info->selectingFiles.Remove(file);
			file->selecting = false;
		}
		if (file->selectPool != NULL) {
			delete_select_sync_pool(file->selectPool);
			file->selectPool = NULL;
		}
	}

	for (uint32 i = 0; i < file->blobCapacity; i++) {
		if (file->blobs[i] != NULL)
			virtio_gpu_destroy_blob(file, file->blobs[i]);
	}
	free(file->blobs);

	if (file->contextId != 0) {
		struct virtio_gpu_ctx_destroy destroy = {};
		destroy.hdr.type = VIRTIO_GPU_CMD_CTX_DESTROY;
		destroy.hdr.ctx_id = file->contextId;
		virtio_gpu_simple_cmd(info, &destroy, sizeof(destroy),
			"destroy context");
	}

	mutex_destroy(&file->lock);
	delete file;
	return B_OK;
}


template<typename Args>
static status_t
virtio_gpu_copy_args(Args& args, void* buffer, size_t length)
{
	if (length != sizeof(Args) || !IS_USER_ADDRESS(buffer))
		return B_BAD_VALUE;
	return user_memcpy(&args, buffer, sizeof(Args));
}


static status_t
virtio_gpu_render_ioctl(void* cookie, uint32 op, void* buffer, size_t length)
{
	virtio_gpu_render_file* file = (virtio_gpu_render_file*)cookie;
	virtio_gpu_driver_info* info = file->info;
	status_t status;

	switch (op) {
		case VIRTIO_GPU_3D_GETPARAM:
		{
			virtio_gpu_3d_getparam args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			if ((status = virtio_gpu_render_getparam(file, args)) != B_OK)
				return status;
			return user_memcpy(buffer, &args, sizeof(args));
		}

		case VIRTIO_GPU_3D_GET_CAPS:
		{
			virtio_gpu_3d_get_caps args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			return virtio_gpu_render_get_caps(file, args);
		}

		case VIRTIO_GPU_3D_CONTEXT_INIT:
		{
			virtio_gpu_3d_context_init args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			return virtio_gpu_render_context_init(file, args);
		}

		case VIRTIO_GPU_3D_RESOURCE_CREATE_BLOB:
		{
			virtio_gpu_3d_resource_create_blob args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			if ((status = virtio_gpu_render_create_blob(file, args)) != B_OK)
				return status;
			return user_memcpy(buffer, &args, sizeof(args));
		}

		case VIRTIO_GPU_3D_RESOURCE_INFO:
		{
			virtio_gpu_3d_resource_info args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;

			MutexLocker locker(file->lock);
			virtio_gpu_blob* blob = virtio_gpu_lookup_blob(file, args.bo_handle);
			if (blob == NULL)
				return B_BAD_VALUE;
			args.res_handle = blob->resourceId;
			args.size = blob->size;
			args.blob_mem = blob->blobMem;
			locker.Unlock();
			return user_memcpy(buffer, &args, sizeof(args));
		}

		case VIRTIO_GPU_3D_MAP:
		{
			virtio_gpu_3d_map args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			if ((status = virtio_gpu_render_map(file, args)) != B_OK)
				return status;
			return user_memcpy(buffer, &args, sizeof(args));
		}

		case VIRTIO_GPU_3D_UNMAP:
		case VIRTIO_GPU_3D_CLOSE_HANDLE:
		{
			virtio_gpu_3d_handle args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;

			MutexLocker locker(file->lock);
			virtio_gpu_blob* blob = virtio_gpu_lookup_blob(file, args.handle);
			if (blob == NULL)
				return B_BAD_VALUE;
			if (op == VIRTIO_GPU_3D_UNMAP) {
				virtio_gpu_unmap_blob_area(blob);
				return B_OK;
			}
			file->blobs[args.handle - 1] = NULL;
			virtio_gpu_destroy_blob(file, blob);
			return B_OK;
		}

		case VIRTIO_GPU_3D_EXECBUFFER:
		{
			virtio_gpu_3d_execbuffer args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			if ((status = virtio_gpu_render_execbuffer(file, args)) != B_OK)
				return status;
			return user_memcpy(buffer, &args, sizeof(args));
		}

		case VIRTIO_GPU_3D_FENCE_BIND:
		{
			virtio_gpu_3d_fence args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;

			MutexLocker locker(info->requestLock);
			file->fenceBound = true;
			file->fenceId = args.fence_id;
			if (file->selectPool != NULL
				&& virtio_gpu_fence_signaled_locked(info, file->fenceId)) {
				notify_select_event_pool(file->selectPool, B_SELECT_READ);
			}
			return B_OK;
		}

		case VIRTIO_GPU_3D_FENCE_WAIT:
		{
			virtio_gpu_3d_fence args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;
			return virtio_gpu_render_fence_wait(file, args);
		}

		case VIRTIO_GPU_3D_WAIT_DISPLAY:
		{
			virtio_gpu_3d_wait_display args;
			if ((status = virtio_gpu_copy_args(args, buffer, length)) != B_OK)
				return status;

			args.changed = 0;
			if (args.timeout >= 0) {
				status = acquire_sem_etc(info->displayChangeSem, 1,
					B_CAN_INTERRUPT | B_RELATIVE_TIMEOUT, args.timeout);
				if (status == B_INTERRUPTED)
					return status;
				if (status == B_OK) {
					// Coalesce a burst of resize events into one answer.
					int32 count;
					if (get_sem_count(info->displayChangeSem, &count) == B_OK
						&& count > 0) {
						acquire_sem_etc(info->displayChangeSem, count,
							B_RELATIVE_TIMEOUT, 0);
					}
					args.changed = 1;
				}
			}

			uint32 events = 0;
			info->virtio->read_device_config(info->virtio_device,
				offsetof(struct virtio_gpu_config, events_read), &events,
				sizeof(events));
			if (events != 0) {
				info->virtio->write_device_config(info->virtio_device,
					offsetof(struct virtio_gpu_config, events_clear), &events,
					sizeof(events));
			}

			{
				MutexLocker commandLocker(&info->commandLock);
				status = virtio_gpu_query_display_size(info, &args.width,
					&args.height);
			}
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &args, sizeof(args));
		}
	}

	return B_DEV_INVALID_IOCTL;
}


static status_t
virtio_gpu_render_select(void* cookie, uint8 event, selectsync* sync)
{
	virtio_gpu_render_file* file = (virtio_gpu_render_file*)cookie;
	virtio_gpu_driver_info* info = file->info;

	if (event != B_SELECT_READ)
		return B_BAD_VALUE;

	MutexLocker locker(info->requestLock);
	status_t status = add_select_sync_pool_entry(&file->selectPool, sync,
		event);
	if (status != B_OK)
		return status;

	if (!file->selecting) {
		info->selectingFiles.Add(file);
		file->selecting = true;
	}
	if (file->fenceBound
		&& virtio_gpu_fence_signaled_locked(info, file->fenceId)) {
		notify_select_event(sync, event);
	}
	return B_OK;
}


static status_t
virtio_gpu_render_deselect(void* cookie, uint8 event, selectsync* sync)
{
	virtio_gpu_render_file* file = (virtio_gpu_render_file*)cookie;
	virtio_gpu_driver_info* info = file->info;

	MutexLocker locker(info->requestLock);
	remove_select_sync_pool_entry(&file->selectPool, sync, event);
	if (file->selectPool == NULL && file->selecting) {
		info->selectingFiles.Remove(file);
		file->selecting = false;
	}
	return B_OK;
}


//	#pragma mark - driver module API


static float
virtio_gpu_supports_device(device_node* parent)
{
	CALLED();
	const char* bus;
	uint16 deviceType;

	// make sure parent is really the Virtio bus manager
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false))
		return -1;

	if (strcmp(bus, "virtio"))
		return 0.0;

	// check whether it's really a Virtio GPU device
	if (sDeviceManager->get_attr_uint16(parent, VIRTIO_DEVICE_TYPE_ITEM,
			&deviceType, true) != B_OK || deviceType != VIRTIO_DEVICE_ID_GPU)
		return 0.0;

	TRACE("Virtio gpu device found!\n");

	return 0.6;
}


static status_t
virtio_gpu_register_device(device_node* node)
{
	CALLED();

	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE, {.string = "Virtio GPU"} },
		{ NULL }
	};

	return sDeviceManager->register_node(node, VIRTIO_GPU_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
virtio_gpu_init_driver(device_node* node, void** cookie)
{
	CALLED();

	virtio_gpu_driver_info* info
		= new(std::nothrow) virtio_gpu_driver_info();
	if (info == NULL)
		return B_NO_MEMORY;

	for (int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++)
		info->displayInfo[i] = NULL;
	info->sharedArea = -1;
	info->completionSem = -1;

	info->node = node;

	*cookie = info;
	return B_OK;
}


static void
virtio_gpu_uninit_driver(void* _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_cookie;
	for (int i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; i++)
		free(info->displayInfo[i]);
	delete info;
}


static status_t
virtio_gpu_register_child_devices(void* _cookie)
{
	CALLED();
	virtio_gpu_driver_info* info = (virtio_gpu_driver_info*)_cookie;
	status_t status;

	int32 id = sDeviceManager->create_id(VIRTIO_GPU_DEVICE_ID_GENERATOR);
	if (id < 0)
		return id;

	char name[64];
	snprintf(name, sizeof(name), "graphics/virtio/%" B_PRId32, id);

	status = sDeviceManager->publish_device(info->node, name,
		VIRTIO_GPU_DEVICE_MODULE_NAME);
	if (status != B_OK) {
		sDeviceManager->free_id(VIRTIO_GPU_DEVICE_ID_GENERATOR, id);
		return status;
	}

	// The render node for 3D clients; failing to publish it leaves the
	// display working.
	snprintf(name, sizeof(name), "%s/%" B_PRId32,
		VIRTIO_GPU_RENDER_DEVICE_DIR + strlen("/dev/"), id);
	if (sDeviceManager->publish_device(info->node, name,
			VIRTIO_GPU_RENDER_MODULE_NAME) != B_OK) {
		ERROR("could not publish %s\n", name);
	}
	return B_OK;
}


//	#pragma mark -


module_dependency module_dependencies[] = {
	{B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager},
	{}
};

struct device_module_info sVirtioGpuDevice = {
	{
		VIRTIO_GPU_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	virtio_gpu_init_device,
	virtio_gpu_uninit_device,
	NULL, // remove,

	virtio_gpu_open,
	virtio_gpu_close,
	virtio_gpu_free,
	virtio_gpu_read,
	virtio_gpu_write,
	NULL,	// io
	virtio_gpu_ioctl,

	NULL,	// select
	NULL,	// deselect
};

struct device_module_info sVirtioGpuRenderDevice = {
	{
		VIRTIO_GPU_RENDER_MODULE_NAME,
		0,
		NULL
	},

	virtio_gpu_render_init_device,
	virtio_gpu_uninit_device,
	NULL, // remove,

	virtio_gpu_render_open,
	virtio_gpu_render_close,
	virtio_gpu_render_free,
	virtio_gpu_read,
	virtio_gpu_write,
	NULL,	// io
	virtio_gpu_render_ioctl,

	virtio_gpu_render_select,
	virtio_gpu_render_deselect,
};

struct driver_module_info sVirtioGpuDriver = {
	{
		VIRTIO_GPU_DRIVER_MODULE_NAME,
		0,
		NULL
	},

	virtio_gpu_supports_device,
	virtio_gpu_register_device,
	virtio_gpu_init_driver,
	virtio_gpu_uninit_driver,
	virtio_gpu_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};

module_info* modules[] = {
	(module_info*)&sVirtioGpuDriver,
	(module_info*)&sVirtioGpuDevice,
	(module_info*)&sVirtioGpuRenderDevice,
	NULL
};
