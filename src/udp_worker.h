#ifndef XUDP_UDP_WORKER_H
#define XUDP_UDP_WORKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	XUDP_MAX_RAW_JPEG = 65000,
	XUDP_MTU_PAYLOAD = 1464,
	XUDP_MAX_CHUNKS = 1000,
	XUDP_CHUNK_HEADER_SIZE = 8
};

typedef struct xudp_worker xudp_worker_t;

typedef struct xudp_net_cfg {
	uint32_t target_ipv4_be;
	bool target_ip_valid;
	uint16_t target_port;
	int jpeg_quality;
	int chroma_subsampling; /* TJSAMP_422 (1) or TJSAMP_420 (2) */
	uint32_t net_gen;
} xudp_net_cfg_t;

bool xudp_fps_should_capture(uint64_t now_ns, int max_fps,
			     uint64_t *next_capture_ns);
size_t xudp_calc_chunk_payload(uint32_t jpeg_size);
size_t xudp_build_chunk_packet(uint8_t *dst, size_t dst_cap,
			       const uint8_t *jpeg, uint32_t total_size,
			       uint16_t chunk_idx, uint16_t total_chunks,
			       size_t chunk_payload);
bool xudp_parse_ipv4(const char *ip_str, uint32_t *out_ipv4_be);

xudp_worker_t *xudp_worker_create(const wchar_t *plugin_dir);
void xudp_worker_update_cfg(xudp_worker_t *w, const xudp_net_cfg_t *cfg);
void xudp_worker_submit_frame(xudp_worker_t *w, const uint8_t *bgra,
			      uint32_t width, uint32_t height,
			      uint32_t linesize);
void xudp_worker_destroy(xudp_worker_t *w);

#endif /* XUDP_UDP_WORKER_H */
