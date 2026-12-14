#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tj_dyn.h"
#include "udp_worker.h"

#ifdef XUDP_TEST_BUILD
#define XUDP_LOG(level, fmt, ...)                                      \
	do {                                                           \
		(void)(level);                                         \
		fprintf(stderr, "[OBS-xUDP] " fmt "\n", ##__VA_ARGS__); \
	} while (0)
#define XUDP_LOG_INFO  0
#define XUDP_LOG_WARN  1
#define XUDP_LOG_ERROR 2
#else
#include <util/base.h>
#define XUDP_LOG(level, fmt, ...) blog((level), "[OBS-xUDP] " fmt, ##__VA_ARGS__)
#define XUDP_LOG_INFO  LOG_INFO
#define XUDP_LOG_WARN  LOG_WARNING
#define XUDP_LOG_ERROR LOG_ERROR
#endif

typedef struct xudp_frame_slot {
	uint8_t *data;
	size_t cap;
	uint32_t width;
	uint32_t height;
} xudp_frame_slot_t;

struct xudp_worker {
	CRITICAL_SECTION lock;
	CONDITION_VARIABLE cv;
	HANDLE thread;
	bool stop;
	bool wsa_started;

	xudp_net_cfg_t cfg;
	bool has_frame;
	int caller_slot;
	int mailbox_slot;
	int worker_slot;
	xudp_frame_slot_t slots[3];

	tj_api_t tj;
	tjhandle tj_comp;
	bool tj_ready;

	uint8_t *jpeg_buf;
	unsigned long jpeg_buf_cap;
	uint32_t jpeg_w;
	uint32_t jpeg_h;
	int jpeg_subsamp;

	uint8_t *pkt_buf;
	size_t pkt_buf_cap;

	SOCKET sock;
	struct sockaddr_in addr;
	bool sock_ready;
	uint32_t active_net_gen;
	bool first_frame_logged;
};

static volatile LONG g_wsa_refcount = 0;

bool xudp_fps_should_capture(uint64_t now_ns, int max_fps,
			     uint64_t *next_capture_ns)
{
	if (!next_capture_ns)
		return true;
	if (max_fps <= 0)
		return true;

	uint64_t period_ns = 1000000000ULL / (uint64_t)max_fps;
	/* ~16.7% tolerance (>600 us @ 240 FPS) avoids halving on +/-300 us loop jitter */
	uint64_t jitter_tol_ns = period_ns / 6ULL;

	if (*next_capture_ns == 0) {
		*next_capture_ns = now_ns + period_ns;
		return true;
	}

	if (now_ns + jitter_tol_ns < *next_capture_ns)
		return false;

	*next_capture_ns += period_ns;
	if (*next_capture_ns + period_ns <= now_ns)
		*next_capture_ns = now_ns + period_ns;

	return true;
}

size_t xudp_calc_chunk_payload(uint32_t jpeg_size)
{
	if (jpeg_size <= (uint32_t)XUDP_MAX_RAW_JPEG)
		return (size_t)jpeg_size;

	size_t min_for_cap =
		((size_t)jpeg_size + (size_t)XUDP_MAX_CHUNKS - 1U) /
		(size_t)XUDP_MAX_CHUNKS;
	return (min_for_cap > (size_t)XUDP_MTU_PAYLOAD)
		       ? min_for_cap
		       : (size_t)XUDP_MTU_PAYLOAD;
}

size_t xudp_build_chunk_packet(uint8_t *dst, size_t dst_cap,
			       const uint8_t *jpeg, uint32_t total_size,
			       uint16_t chunk_idx, uint16_t total_chunks,
			       size_t chunk_payload)
{
	if (!dst || !jpeg || chunk_payload == 0 || chunk_idx >= total_chunks)
		return 0;

	size_t offset = (size_t)chunk_idx * chunk_payload;
	if (offset >= (size_t)total_size)
		return 0;

	size_t rem = (size_t)total_size - offset;
	size_t copy_len = (rem < chunk_payload) ? rem : chunk_payload;
	size_t pkt_len = (size_t)XUDP_CHUNK_HEADER_SIZE + copy_len;
	if (dst_cap < pkt_len)
		return 0;

	/* Little-endian <IHH header matching MousebotCppv1.5.1.exe */
	dst[0] = (uint8_t)(total_size & 0xFFU);
	dst[1] = (uint8_t)((total_size >> 8) & 0xFFU);
	dst[2] = (uint8_t)((total_size >> 16) & 0xFFU);
	dst[3] = (uint8_t)((total_size >> 24) & 0xFFU);
	dst[4] = (uint8_t)(chunk_idx & 0xFFU);
	dst[5] = (uint8_t)((chunk_idx >> 8) & 0xFFU);
	dst[6] = (uint8_t)(total_chunks & 0xFFU);
	dst[7] = (uint8_t)((total_chunks >> 8) & 0xFFU);

	memcpy(dst + XUDP_CHUNK_HEADER_SIZE, jpeg + offset, copy_len);
	return pkt_len;
}

bool xudp_parse_ipv4(const char *ip_str, uint32_t *out_ipv4_be)
{
	if (!ip_str || !out_ipv4_be)
		return false;
	struct in_addr addr;
	if (inet_pton(AF_INET, ip_str, &addr) != 1)
		return false;
	*out_ipv4_be = addr.s_addr;
	return true;
}

static void worker_close_socket(xudp_worker_t *w)
{
	if (w->sock != INVALID_SOCKET) {
		closesocket(w->sock);
		w->sock = INVALID_SOCKET;
	}
	w->sock_ready = false;
}

static void worker_configure_socket(xudp_worker_t *w, const xudp_net_cfg_t *cfg)
{
	worker_close_socket(w);
	w->active_net_gen = cfg->net_gen;

	if (!cfg->target_ip_valid || cfg->target_port == 0)
		return;

	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET) {
		XUDP_LOG(XUDP_LOG_ERROR, "socket() failed: %d",
			 WSAGetLastError());
		return;
	}

	int sndbuf = 4 * 1024 * 1024;
	setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&sndbuf,
		   sizeof(sndbuf));

	int bcast = 1;
	setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&bcast,
		   sizeof(bcast));

	u_long nonblock = 1;
	if (ioctlsocket(s, FIONBIO, &nonblock) != 0) {
		XUDP_LOG(XUDP_LOG_WARN, "ioctlsocket(FIONBIO) failed: %d",
			 WSAGetLastError());
	}

	ZeroMemory(&w->addr, sizeof(w->addr));
	w->addr.sin_family = AF_INET;
	w->addr.sin_port = htons(cfg->target_port);
	w->addr.sin_addr.s_addr = cfg->target_ipv4_be;

	w->sock = s;
	w->sock_ready = true;
}

static bool worker_ensure_jpeg_buf(xudp_worker_t *w, uint32_t width,
				   uint32_t height, int subsamp)
{
	if (w->jpeg_buf && w->jpeg_w == width && w->jpeg_h == height &&
	    w->jpeg_subsamp == subsamp)
		return true;

	unsigned long needed = w->tj.tjBufSize((int)width, (int)height, subsamp);
	if (needed == 0)
		return false;

	if (!w->jpeg_buf || needed > w->jpeg_buf_cap) {
		unsigned char *nb = w->tj.tjAlloc((int)needed);
		if (!nb)
			return false;
		if (w->jpeg_buf)
			w->tj.tjFree(w->jpeg_buf);
		w->jpeg_buf = nb;
		w->jpeg_buf_cap = needed;
	}

	w->jpeg_w = width;
	w->jpeg_h = height;
	w->jpeg_subsamp = subsamp;
	return true;
}

static void worker_send_jpeg(xudp_worker_t *w, const uint8_t *jpeg,
			     uint32_t jpeg_size)
{
	if (!w->sock_ready || !jpeg || jpeg_size == 0)
		return;

	if (jpeg_size <= (uint32_t)XUDP_MAX_RAW_JPEG) {
		sendto(w->sock, (const char *)jpeg, (int)jpeg_size, 0,
		       (const struct sockaddr *)&w->addr, sizeof(w->addr));
	} else {
		size_t chunk_payload = xudp_calc_chunk_payload(jpeg_size);
		uint16_t total_chunks = (uint16_t)(
			((size_t)jpeg_size + chunk_payload - 1U) /
			chunk_payload);
		size_t max_pkt = (size_t)XUDP_CHUNK_HEADER_SIZE + chunk_payload;
		if (max_pkt > w->pkt_buf_cap) {
			uint8_t *nb = (uint8_t *)realloc(w->pkt_buf, max_pkt);
			if (!nb)
				return;
			w->pkt_buf = nb;
			w->pkt_buf_cap = max_pkt;
		}

		for (uint16_t i = 0; i < total_chunks; i++) {
			size_t pkt_len = xudp_build_chunk_packet(
				w->pkt_buf, w->pkt_buf_cap, jpeg, jpeg_size, i,
				total_chunks, chunk_payload);
			if (pkt_len == 0)
				break;
			int sent = sendto(w->sock, (const char *)w->pkt_buf,
					  (int)pkt_len, 0,
					  (const struct sockaddr *)&w->addr,
					  sizeof(w->addr));
			if (sent == SOCKET_ERROR) {
				if (WSAGetLastError() == WSAEWOULDBLOCK)
					break;
			}
		}
	}

	if (!w->first_frame_logged) {
		w->first_frame_logged = true;
		XUDP_LOG(XUDP_LOG_INFO,
			 "First UDP frame streamed (%u bytes)", jpeg_size);
	}
}

static DWORD WINAPI worker_thread_proc(LPVOID param)
{
	xudp_worker_t *w = (xudp_worker_t *)param;

	for (;;) {
		xudp_net_cfg_t cfg_snap;
		uint32_t width = 0;
		uint32_t height = 0;
		const uint8_t *bgra = NULL;

		EnterCriticalSection(&w->lock);
		while (!w->stop && !w->has_frame &&
		       w->cfg.net_gen == w->active_net_gen) {
			SleepConditionVariableCS(&w->cv, &w->lock, INFINITE);
		}

		if (w->stop) {
			LeaveCriticalSection(&w->lock);
			break;
		}

		cfg_snap = w->cfg;
		if (w->has_frame) {
			int tmp = w->worker_slot;
			w->worker_slot = w->mailbox_slot;
			w->mailbox_slot = tmp;
			w->has_frame = false;

			xudp_frame_slot_t *slot = &w->slots[w->worker_slot];
			bgra = slot->data;
			width = slot->width;
			height = slot->height;
		}
		LeaveCriticalSection(&w->lock);

		if (cfg_snap.net_gen != w->active_net_gen)
			worker_configure_socket(w, &cfg_snap);

		if (!bgra || width == 0 || height == 0 || !w->tj_ready ||
		    !w->sock_ready)
			continue;

		int subsamp = (cfg_snap.chroma_subsampling == TJSAMP_420)
				      ? TJSAMP_420
				      : TJSAMP_422;
		int quality = cfg_snap.jpeg_quality;
		if (quality < 1)
			quality = 1;
		if (quality > 100)
			quality = 100;

		if (!worker_ensure_jpeg_buf(w, width, height, subsamp))
			continue;

		unsigned char *jpeg_ptr = w->jpeg_buf;
		unsigned long jpeg_size = w->jpeg_buf_cap;
		int rc = w->tj.tjCompress2(
			w->tj_comp, bgra, (int)width, (int)(width * 4U),
			(int)height, TJPF_BGRX, &jpeg_ptr, &jpeg_size, subsamp,
			quality, TJFLAG_FASTDCT | TJFLAG_NOREALLOC);
		if (rc == 0 && jpeg_size > 0)
			worker_send_jpeg(w, jpeg_ptr, (uint32_t)jpeg_size);
	}

	worker_close_socket(w);
	return 0;
}

xudp_worker_t *xudp_worker_create(const wchar_t *plugin_dir)
{
	xudp_worker_t *w = (xudp_worker_t *)calloc(1, sizeof(*w));
	if (!w)
		return NULL;

	w->sock = INVALID_SOCKET;
	w->caller_slot = 0;
	w->mailbox_slot = 1;
	w->worker_slot = 2;

	InitializeCriticalSection(&w->lock);
	InitializeConditionVariable(&w->cv);

	WSADATA wsa;
	if (InterlockedIncrement(&g_wsa_refcount) == 1) {
		if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
			XUDP_LOG(XUDP_LOG_ERROR, "WSAStartup failed: %d",
				 WSAGetLastError());
	} else {
		/* Ensure Winsock is initialized even if another creator is mid-init */
		WSAStartup(MAKEWORD(2, 2), &wsa);
		WSACleanup();
	}
	w->wsa_started = true;

	wchar_t loaded_path[MAX_PATH];
	if (tj_load_dll(&w->tj, plugin_dir, loaded_path, MAX_PATH)) {
		w->tj_comp = w->tj.tjInitCompress();
		if (w->tj_comp) {
			w->tj_ready = true;
			XUDP_LOG(XUDP_LOG_INFO, "Loaded TurboJPEG: %ls",
				 loaded_path);
		} else {
			XUDP_LOG(XUDP_LOG_ERROR, "tjInitCompress failed");
		}
	} else {
		XUDP_LOG(XUDP_LOG_ERROR,
			 "turbojpeg.dll not found; UDP JPEG encoding disabled");
	}

	w->thread = CreateThread(NULL, 0, worker_thread_proc, w, 0, NULL);
	if (!w->thread) {
		XUDP_LOG(XUDP_LOG_ERROR, "CreateThread failed: %lu",
			 GetLastError());
	} else {
		SetThreadPriority(w->thread, THREAD_PRIORITY_ABOVE_NORMAL);
	}

	return w;
}

void xudp_worker_update_cfg(xudp_worker_t *w, const xudp_net_cfg_t *cfg)
{
	if (!w || !cfg)
		return;

	EnterCriticalSection(&w->lock);
	w->cfg = *cfg;
	WakeConditionVariable(&w->cv);
	LeaveCriticalSection(&w->lock);
}

void xudp_worker_submit_frame(xudp_worker_t *w, const uint8_t *bgra,
			      uint32_t width, uint32_t height,
			      uint32_t linesize)
{
	if (!w || !bgra || width == 0 || height == 0 || linesize < width * 4U)
		return;

	EnterCriticalSection(&w->lock);
	bool active = w->cfg.target_ip_valid && w->tj_ready && !w->stop;
	LeaveCriticalSection(&w->lock);
	if (!active)
		return;

	size_t row_bytes = (size_t)width * 4U;
	size_t total_bytes = row_bytes * (size_t)height;
	xudp_frame_slot_t *slot = &w->slots[w->caller_slot];

	if (total_bytes > slot->cap) {
		uint8_t *nb = (uint8_t *)realloc(slot->data, total_bytes);
		if (!nb)
			return;
		slot->data = nb;
		slot->cap = total_bytes;
	}

	if (linesize == row_bytes) {
		memcpy(slot->data, bgra, total_bytes);
	} else {
		const uint8_t *src = bgra;
		uint8_t *dst = slot->data;
		for (uint32_t y = 0; y < height; y++) {
			memcpy(dst, src, row_bytes);
			src += linesize;
			dst += row_bytes;
		}
	}

	slot->width = width;
	slot->height = height;

	EnterCriticalSection(&w->lock);
	int tmp = w->caller_slot;
	w->caller_slot = w->mailbox_slot;
	w->mailbox_slot = tmp;
	w->has_frame = true;
	WakeConditionVariable(&w->cv);
	LeaveCriticalSection(&w->lock);
}

void xudp_worker_destroy(xudp_worker_t *w)
{
	if (!w)
		return;

	EnterCriticalSection(&w->lock);
	w->stop = true;
	WakeConditionVariable(&w->cv);
	LeaveCriticalSection(&w->lock);

	if (w->thread) {
		WaitForSingleObject(w->thread, INFINITE);
		CloseHandle(w->thread);
		w->thread = NULL;
	}

	worker_close_socket(w);

	if (w->jpeg_buf && w->tj.tjFree)
		w->tj.tjFree(w->jpeg_buf);
	if (w->tj_comp && w->tj.tjDestroy)
		w->tj.tjDestroy(w->tj_comp);
	tj_unload_dll(&w->tj);

	free(w->pkt_buf);
	for (int i = 0; i < 3; i++)
		free(w->slots[i].data);

	DeleteCriticalSection(&w->lock);

	if (w->wsa_started) {
		if (InterlockedDecrement(&g_wsa_refcount) == 0)
			WSACleanup();
	}

	free(w);
}
