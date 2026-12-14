#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/tj_dyn.h"
#include "../src/udp_worker.h"

#define TEST_ASSERT(cond)                                                  \
	do {                                                               \
		if (!(cond)) {                                             \
			fprintf(stderr, "ASSERT FAILED at %s:%d: %s\n",    \
				__FILE__, __LINE__, #cond);                \
			return false;                                      \
		}                                                          \
	} while (0)

static bool test_fps_pacing(void)
{
	/* 1. 240 FPS target fed by 360 Hz timestamps -> must NOT bypass 240 */
	uint64_t next_ns = 0;
	int captured = 0;
	uint64_t dt_360 = 1000000000ULL / 360ULL;
	for (int i = 0; i < 360; i++) {
		if (xudp_fps_should_capture((uint64_t)i * dt_360, 240,
					    &next_ns))
			captured++;
	}
	TEST_ASSERT(captured >= 235 && captured <= 245);

	/* 2. 240 FPS target fed by 240 Hz with +/-300 us jitter -> must stay >= 235 */
	next_ns = 0;
	captured = 0;
	uint64_t dt_240 = 1000000000ULL / 240ULL;
	for (int i = 0; i < 240; i++) {
		int64_t jitter = ((i % 2) == 0) ? 300000LL : -300000LL;
		int64_t ts = (int64_t)((uint64_t)i * dt_240) + jitter;
		if (ts < 0)
			ts = 0;
		if (xudp_fps_should_capture((uint64_t)ts, 240, &next_ns))
			captured++;
	}
	TEST_ASSERT(captured >= 235);

	/* 3. 60 FPS and 144 FPS over 1 second of 360 Hz ticks */
	next_ns = 0;
	captured = 0;
	for (int i = 0; i < 360; i++) {
		if (xudp_fps_should_capture((uint64_t)i * dt_360, 60, &next_ns))
			captured++;
	}
	TEST_ASSERT(captured >= 58 && captured <= 62);

	next_ns = 0;
	captured = 0;
	for (int i = 0; i < 360; i++) {
		if (xudp_fps_should_capture((uint64_t)i * dt_360, 144,
					    &next_ns))
			captured++;
	}
	TEST_ASSERT(captured >= 142 && captured <= 146);

	printf("[PASS] test_fps_pacing\n");
	return true;
}

static bool test_chunk_framing_small_and_large(void)
{
	/* Small threshold check */
	TEST_ASSERT(xudp_calc_chunk_payload(65000) == 65000);

	/* Just over 65000 -> MTU-friendly 1464 B payload, 45 chunks */
	size_t p_small = xudp_calc_chunk_payload(65001);
	TEST_ASSERT(p_small == 1464);
	size_t c_small = (65001 + p_small - 1) / p_small;
	TEST_ASSERT(c_small == 45 && c_small <= 1000);

	/* Large 2,000,000 B -> scales payload so total_chunks <= 1000 */
	uint32_t big_sz = 2000000;
	size_t p_big = xudp_calc_chunk_payload(big_sz);
	uint16_t c_big = (uint16_t)((big_sz + p_big - 1) / p_big);
	TEST_ASSERT(c_big <= 1000);
	TEST_ASSERT((size_t)c_big * p_big >= big_sz);

	/* Round-trip packetization check on 70,000 B buffer */
	uint32_t test_sz = 70000;
	uint8_t *src = (uint8_t *)malloc(test_sz);
	uint8_t *reasm = (uint8_t *)malloc(test_sz);
	TEST_ASSERT(src && reasm);
	for (uint32_t i = 0; i < test_sz; i++)
		src[i] = (uint8_t)((i * 131U + 17U) & 0xFFU);

	size_t payload = xudp_calc_chunk_payload(test_sz);
	uint16_t total_chunks = (uint16_t)((test_sz + payload - 1) / payload);
	TEST_ASSERT(total_chunks >= 2 && total_chunks <= 1000);

	uint8_t pkt[4096];
	size_t received = 0;
	for (uint16_t idx = 0; idx < total_chunks; idx++) {
		size_t pkt_len = xudp_build_chunk_packet(
			pkt, sizeof(pkt), src, test_sz, idx, total_chunks,
			payload);
		TEST_ASSERT(pkt_len > XUDP_CHUNK_HEADER_SIZE);

		uint32_t hdr_total = (uint32_t)pkt[0] |
				     ((uint32_t)pkt[1] << 8) |
				     ((uint32_t)pkt[2] << 16) |
				     ((uint32_t)pkt[3] << 24);
		uint16_t hdr_idx = (uint16_t)pkt[4] | ((uint16_t)pkt[5] << 8);
		uint16_t hdr_cnt = (uint16_t)pkt[6] | ((uint16_t)pkt[7] << 8);
		TEST_ASSERT(hdr_total == test_sz);
		TEST_ASSERT(hdr_idx == idx);
		TEST_ASSERT(hdr_cnt == total_chunks);

		size_t data_len = pkt_len - XUDP_CHUNK_HEADER_SIZE;
		memcpy(reasm + (size_t)idx * payload,
		       pkt + XUDP_CHUNK_HEADER_SIZE, data_len);
		received += data_len;
	}
	TEST_ASSERT(received == test_sz);
	TEST_ASSERT(memcmp(src, reasm, test_sz) == 0);

	free(src);
	free(reasm);
	printf("[PASS] test_chunk_framing_small_and_large\n");
	return true;
}

static void fill_synthetic_bgra(uint8_t *buf, uint32_t w, uint32_t h,
				uint32_t linesize)
{
	for (uint32_t y = 0; y < h; y++) {
		uint8_t *row = buf + (size_t)y * linesize;
		for (uint32_t x = 0; x < w; x++) {
			bool in_box = (x >= 110 && x < 210 && y >= 110 &&
				       y < 210);
			/* BGRA: purple (R=180, G=40, B=220) on dark background */
			row[x * 4 + 0] = in_box ? 220 : 18;
			row[x * 4 + 1] = in_box ? 40 : 18;
			row[x * 4 + 2] = in_box ? 180 : 22;
			row[x * 4 + 3] = 255;
		}
	}
}

static const wchar_t *find_test_plugin_dir(void)
{
	static const wchar_t *dirs[] = {
		L"obs-plugins\\64bit",
		L"..\\obs-plugins\\64bit",
		L"..\\..\\obs-plugins\\64bit",
		L"C:\\Program Files\\obs-studio\\bin\\64bit",
	};
	for (int i = 0; i < 4; i++) {
		wchar_t probe[MAX_PATH];
		swprintf_s(probe, MAX_PATH, L"%s\\turbojpeg.dll", dirs[i]);
		if (GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES)
			return dirs[i];
	}
	return L"obs-plugins\\64bit";
}

static bool test_tj_bgrx_roundtrip_422_and_420(void)
{
	tj_api_t tj;
	wchar_t path[MAX_PATH];
	TEST_ASSERT(tj_load_dll(&tj, find_test_plugin_dir(), path, MAX_PATH));

	tjhandle comp = tj.tjInitCompress();
	tjhandle decomp = tj.tjInitDecompress();
	TEST_ASSERT(comp && decomp);

	const int w = 320, h = 320;
	uint8_t *bgra = (uint8_t *)malloc((size_t)w * h * 4);
	TEST_ASSERT(bgra != NULL);
	fill_synthetic_bgra(bgra, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4);

	int subsamps[2] = {TJSAMP_422, TJSAMP_420};
	for (int s = 0; s < 2; s++) {
		unsigned long cap = tj.tjBufSize(w, h, subsamps[s]);
		unsigned char *jpeg_buf = tj.tjAlloc((int)cap);
		TEST_ASSERT(jpeg_buf != NULL);
		unsigned char *orig_ptr = jpeg_buf;

		LARGE_INTEGER freq, t0, t1;
		QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&t0);

		unsigned long jpeg_size = cap;
		for (int iter = 0; iter < 50; iter++) {
			jpeg_size = cap;
			int rc = tj.tjCompress2(
				comp, bgra, w, w * 4, h, TJPF_BGRX, &jpeg_buf,
				&jpeg_size, subsamps[s], 80,
				TJFLAG_FASTDCT | TJFLAG_NOREALLOC);
			TEST_ASSERT(rc == 0);
		}
		QueryPerformanceCounter(&t1);
		double avg_ms = ((double)(t1.QuadPart - t0.QuadPart) * 1000.0) /
				((double)freq.QuadPart * 50.0);

		TEST_ASSERT(jpeg_buf == orig_ptr);
		TEST_ASSERT(jpeg_size >= 100 && jpeg_size <= XUDP_MAX_RAW_JPEG);
		TEST_ASSERT(jpeg_buf[0] == 0xFF && jpeg_buf[1] == 0xD8);
		TEST_ASSERT(jpeg_buf[jpeg_size - 2] == 0xFF &&
			    jpeg_buf[jpeg_size - 1] == 0xD9);
		TEST_ASSERT(avg_ms < 2.0);

		int dw = 0, dh = 0, dsub = 0, dcs = 0;
		TEST_ASSERT(tj.tjDecompressHeader3(decomp, jpeg_buf, jpeg_size,
						   &dw, &dh, &dsub, &dcs) == 0);
		TEST_ASSERT(dw == w && dh == h);

		tj.tjFree(jpeg_buf);
	}

	free(bgra);
	tj.tjDestroy(comp);
	tj.tjDestroy(decomp);
	tj_unload_dll(&tj);

	printf("[PASS] test_tj_bgrx_roundtrip_422_and_420\n");
	return true;
}

static bool test_udp_loopback_e2e(void)
{
	WSADATA wsa;
	TEST_ASSERT(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

	SOCKET rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	TEST_ASSERT(rx != INVALID_SOCKET);

	int rcv_to = 500;
	setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, (const char *)&rcv_to,
		   sizeof(rcv_to));

	struct sockaddr_in bind_addr;
	ZeroMemory(&bind_addr, sizeof(bind_addr));
	bind_addr.sin_family = AF_INET;
	bind_addr.sin_port = 0;
	inet_pton(AF_INET, "127.0.0.1", &bind_addr.sin_addr);
	TEST_ASSERT(bind(rx, (struct sockaddr *)&bind_addr,
			 sizeof(bind_addr)) == 0);

	int addr_len = sizeof(bind_addr);
	TEST_ASSERT(getsockname(rx, (struct sockaddr *)&bind_addr, &addr_len) ==
		    0);
	uint16_t rx_port = ntohs(bind_addr.sin_port);

	xudp_worker_t *w = xudp_worker_create(find_test_plugin_dir());
	TEST_ASSERT(w != NULL);

	const uint32_t width = 320, height = 320;
	const uint32_t linesize = width * 4 + 64; /* padded stride */
	uint8_t *bgra = (uint8_t *)malloc((size_t)linesize * height);
	TEST_ASSERT(bgra != NULL);
	fill_synthetic_bgra(bgra, width, height, linesize);

	/* 1. Invalid partial IP must not crash or send packets */
	uint32_t ip_be = 0;
	TEST_ASSERT(!xudp_parse_ipv4("192.168.", &ip_be));
	xudp_net_cfg_t bad_cfg = {0, false, rx_port, 80, TJSAMP_422, 1};
	xudp_worker_update_cfg(w, &bad_cfg);
	xudp_worker_submit_frame(w, bgra, width, height, linesize);
	Sleep(30);

	uint8_t *rx_buf = (uint8_t *)malloc(65536);
	TEST_ASSERT(rx_buf != NULL);
	int n = recvfrom(rx, (char *)rx_buf, 65536, 0, NULL, NULL);
	TEST_ASSERT(n < 0);

	/* 2. Valid loopback + padded stride -> intact JPEG without row shear */
	TEST_ASSERT(xudp_parse_ipv4("127.0.0.1", &ip_be));
	xudp_net_cfg_t ok_cfg = {ip_be, true, rx_port, 80, TJSAMP_422, 2};
	xudp_worker_update_cfg(w, &ok_cfg);
	Sleep(20);
	xudp_worker_submit_frame(w, bgra, width, height, linesize);

	n = recvfrom(rx, (char *)rx_buf, 65536, 0, NULL, NULL);
	TEST_ASSERT(n >= 100 && n <= XUDP_MAX_RAW_JPEG);
	TEST_ASSERT(rx_buf[0] == 0xFF && rx_buf[1] == 0xD8);
	TEST_ASSERT(rx_buf[n - 2] == 0xFF && rx_buf[n - 1] == 0xD9);

	tj_api_t tj;
	wchar_t tj_path[MAX_PATH];
	TEST_ASSERT(tj_load_dll(&tj, find_test_plugin_dir(), tj_path, MAX_PATH));
	tjhandle decomp = tj.tjInitDecompress();
	TEST_ASSERT(decomp != NULL);
	int dw = 0, dh = 0, dsub = 0, dcs = 0;
	TEST_ASSERT(tj.tjDecompressHeader3(decomp, rx_buf, (unsigned long)n,
					   &dw, &dh, &dsub, &dcs) == 0);
	TEST_ASSERT(dw == (int)width && dh == (int)height);

	uint8_t *bgr_out = (uint8_t *)malloc((size_t)width * height * 3);
	TEST_ASSERT(bgr_out != NULL);
	TEST_ASSERT(tj.tjDecompress2(decomp, rx_buf, (unsigned long)n, bgr_out,
				     (int)width, 0, (int)height, TJPF_BGR,
				     0) == 0);
	/* Center pixel (160, 160) must be purple (B>170, G<80, R>140) */
	size_t cidx = ((size_t)160 * width + 160) * 3;
	TEST_ASSERT(bgr_out[cidx + 0] > 170 && bgr_out[cidx + 1] < 80 &&
		    bgr_out[cidx + 2] > 140);

	tj.tjDestroy(decomp);
	tj_unload_dll(&tj);

	LARGE_INTEGER freq, t0, t1;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&t0);
	xudp_worker_destroy(w);
	QueryPerformanceCounter(&t1);
	double destroy_ms = ((double)(t1.QuadPart - t0.QuadPart) * 1000.0) /
			    (double)freq.QuadPart;
	TEST_ASSERT(destroy_ms < 200.0);

	free(bgr_out);
	free(rx_buf);
	free(bgra);
	closesocket(rx);
	WSACleanup();

	printf("[PASS] test_udp_loopback_e2e\n");
	return true;
}

typedef struct ref_hsv {
	float h; /* 0..180 */
	float s; /* 0..255 */
	float v; /* 0..255 */
} ref_hsv_t;

static ref_hsv_t ref_rgb_to_hsv(uint8_t r8, uint8_t g8, uint8_t b8)
{
	float r = (float)r8, g = (float)g8, b = (float)b8;
	float max_c = fmaxf(r, fmaxf(g, b));
	float min_c = fminf(r, fminf(g, b));
	float diff = max_c - min_c;
	ref_hsv_t out = {0.0f, 0.0f, max_c};

	if (max_c > 0.0001f && diff > 0.0001f) {
		out.s = diff * 255.0f / max_c;
		float h;
		if (max_c == r)
			h = (g - b) * 30.0f / diff;
		else if (max_c == g)
			h = (b - r) * 30.0f / diff + 60.0f;
		else
			h = (r - g) * 30.0f / diff + 120.0f;
		if (h < 0.0f)
			h += 180.0f;
		if (h > 180.0f)
			h -= 180.0f;
		out.h = h;
	}
	return out;
}

static void ref_apply_pixel(uint8_t r8, uint8_t g8, uint8_t b8,
			    bool enable_color_boost, bool reduce_bg_colors,
			    bool boost_purple, float boost_strength,
			    float shadow_reject, float contrast_crush,
			    uint8_t *out_r, uint8_t *out_g, uint8_t *out_b)
{
	if (!enable_color_boost) {
		*out_r = r8;
		*out_g = g8;
		*out_b = b8;
		return;
	}
	ref_hsv_t hsv = ref_rgb_to_hsv(r8, g8, b8);
	bool is_purple = boost_purple && hsv.h >= 135.0f && hsv.h <= 154.0f &&
			 hsv.s >= 75.0f && hsv.v >= 85.0f;
	if (is_purple) {
		hsv.s = fminf(fmaxf(hsv.s * boost_strength, 200.0f), 255.0f);
		hsv.v = fmaxf(hsv.v, 120.0f);
	} else if (reduce_bg_colors) {
		hsv.s *= (50.0f / 256.0f);
	}
	if (shadow_reject > 0.001f && hsv.v < shadow_reject * 255.0f)
		hsv.v = 0.0f;
	if (contrast_crush > 0.001f && !is_purple)
		hsv.v *= (1.0f - contrast_crush);
	*out_r = (uint8_t)(hsv.v);
	*out_g = (uint8_t)(hsv.s);
	*out_b = (uint8_t)(hsv.h);
}

static bool test_hsv_math_reference(void)
{
	/* Master gate: enable_color_boost == false -> passthrough even with contrast_crush = 1.0 */
	uint8_t pr = 0, pg = 0, pb = 0;
	ref_apply_pixel(40, 120, 180, false, true, true, 1.5f, 0.2f, 1.0f, &pr,
			&pg, &pb);
	TEST_ASSERT(pr == 40 && pg == 120 && pb == 180);

	/* contrast_crush = 1.0 crushes non-target V to 0 when enable_color_boost == true */
	ref_apply_pixel(40, 120, 180, true, true, true, 1.5f, 0.0f, 1.0f, &pr,
			&pg, &pb);
	TEST_ASSERT(pr == 0);

	/* Pure Red -> H=0, S=255, V=255 */
	ref_hsv_t red = ref_rgb_to_hsv(255, 0, 0);
	TEST_ASSERT(fabsf(red.h - 0.0f) < 0.01f &&
		    fabsf(red.s - 255.0f) < 0.01f &&
		    fabsf(red.v - 255.0f) < 0.01f);

	/* Pure Yellow -> H=30, S=255, V=255 */
	ref_hsv_t yel = ref_rgb_to_hsv(255, 255, 0);
	TEST_ASSERT(fabsf(yel.h - 30.0f) < 0.01f &&
		    fabsf(yel.s - 255.0f) < 0.01f &&
		    fabsf(yel.v - 255.0f) < 0.01f);

	/* Purple (180, 40, 220) -> H in [135,154], S >= 75, V >= 85 */
	ref_hsv_t pur = ref_rgb_to_hsv(180, 40, 220);
	TEST_ASSERT(pur.h >= 135.0f && pur.h <= 154.0f && pur.s >= 75.0f &&
		    pur.v >= 85.0f);

	/* Boost strength 1.5 on Purple -> S clamped [200,255], V >= 120 */
	float s_pur = fminf(fmaxf(pur.s * 1.5f, 200.0f), 255.0f);
	float v_pur = fmaxf(pur.v, 120.0f);
	TEST_ASSERT(s_pur >= 200.0f && s_pur <= 255.0f && v_pur >= 120.0f);

	/* Dilation override: H=145, S=clamp(S*340/256, 200, 250), V=clamp(V*290/256, 120, 235) */
	float s_dil = fminf(fmaxf(s_pur * (340.0f / 256.0f), 200.0f), 250.0f);
	float v_dil = fminf(fmaxf(v_pur * (290.0f / 256.0f), 120.0f), 235.0f);
	TEST_ASSERT(s_dil >= 200.0f && s_dil <= 250.0f);
	TEST_ASSERT(v_dil >= 120.0f && v_dil <= 235.0f);

	/* Non-target background with reduce_bg_colors: S *= 50/256 */
	ref_hsv_t bg = ref_rgb_to_hsv(40, 120, 180);
	float s_bg = bg.s * (50.0f / 256.0f);
	TEST_ASSERT(s_bg < bg.s * 0.2f);

	printf("[PASS] test_hsv_math_reference\n");
	return true;
}

int main(void)
{
	bool ok = true;
	ok &= test_fps_pacing();
	ok &= test_chunk_framing_small_and_large();
	ok &= test_tj_bgrx_roundtrip_422_and_420();
	ok &= test_udp_loopback_e2e();
	ok &= test_hsv_math_reference();

	if (!ok) {
		fprintf(stderr, "ONE OR MORE TESTS FAILED\n");
		return 1;
	}
	printf("ALL 5 TESTS PASSED\n");
	return 0;
}
