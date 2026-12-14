#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/platform.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "shader.h"
#include "tj_dyn.h"
#include "udp_worker.h"

OBS_DECLARE_MODULE()

MODULE_EXPORT const char *obs_module_description(void)
{
	return "OBS xUDP Filter v3.0 - GPU shader color boost & async UDP JPEG streamer";
}

#define XUDP_RING_SIZE 2
#define XUDP_SAT_DIM   16

typedef struct xudp_res_entry {
	uint32_t width;
	uint32_t height;
	const char *label;
} xudp_res_entry_t;

static const xudp_res_entry_t g_res_table[9] = {
	{320, 320, "320x320 (1:1)  - Tiny Fast Square"},
	{512, 288, "512x288 (16:9) - Sharpest, higher bandwidth"},
	{416, 234, "416x234 (16:9) - Balanced 16:9"},
	{384, 216, "384x216 (16:9) - Fast 16:9"},
	{320, 180, "320x180 (16:9) - Ultra Fast 16:9"},
	{416, 416, "416x416 (1:1)  - Fast Square"},
	{512, 512, "512x512 (1:1)  - Balanced Square"},
	{640, 640, "640x640 (1:1)  - Quality Square"},
	{640, 480, "640x480 (4:3)  - Standard VGA"},
};

typedef struct xudp_cfg {
	bool udp_enabled;
	uint32_t out_w;
	uint32_t out_h;
	char target_ip[64];
	uint32_t target_ipv4_be;
	bool target_ip_valid;
	uint16_t target_port;
	int jpeg_quality;
	int chroma_subsampling;
	int max_fps;
	int fov;
	bool enable_digital_zoom;
	double zoom_level;
	bool enable_color_boost;
	double boost_strength;
	bool reduce_bg_colors;
	bool adaptive_boost;
	bool boost_yellow;
	bool boost_purple;
	bool boost_red;
	double shadow_reject;
	double contrast_crush;
	bool outline_dilate;
	uint32_t net_gen;
} xudp_cfg_t;

typedef struct xudp_stage_slot {
	gs_stagesurf_t *surface;
	uint32_t width;
	uint32_t height;
	bool staged;
} xudp_stage_slot_t;

typedef struct xudp_filter {
	obs_source_t *context;
	SRWLOCK cfg_lock;
	xudp_cfg_t cfg;

	xudp_worker_t *worker;
	uint64_t next_capture_ns;

	gs_effect_t *effect;
	bool effect_attempted;
	gs_eparam_t *ep_image;
	gs_eparam_t *ep_uv_offset;
	gs_eparam_t *ep_uv_scale;
	gs_eparam_t *ep_texel_size;
	gs_eparam_t *ep_eff_strength;
	gs_eparam_t *ep_shadow_reject;
	gs_eparam_t *ep_contrast_crush;
	gs_eparam_t *ep_target_hue;
	gs_eparam_t *ep_flags_mask;

	gs_texrender_t *src_texrender;
	gs_texrender_t *out_tex_a;
	gs_texrender_t *out_tex_b;
	gs_texrender_t *sat_texrender;

	xudp_stage_slot_t ring[XUDP_RING_SIZE];
	int ring_cur;
	uint32_t ring_w;
	uint32_t ring_h;

	xudp_stage_slot_t sat_ring[XUDP_RING_SIZE];
	int sat_cur;
	float prev_mean_sat;
} xudp_filter_t;

static void get_plugin_dir(wchar_t *out_dir, size_t cap)
{
	if (!out_dir || cap == 0)
		return;
	out_dir[0] = L'\0';

	HMODULE hm = NULL;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
					GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				(LPCWSTR)&get_plugin_dir, &hm) ||
	    !hm)
		return;

	DWORD n = GetModuleFileNameW(hm, out_dir, (DWORD)cap);
	if (n == 0 || n >= cap) {
		out_dir[0] = L'\0';
		return;
	}
	wchar_t *slash = wcsrchr(out_dir, L'\\');
	if (slash)
		*slash = L'\0';
}

static const char *xudp_get_name(void *unused)
{
	(void)unused;
	return "OBS xUDP";
}

static void xudp_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_bool(settings, "udp_enabled", false);
	obs_data_set_default_int(settings, "output_resolution", 0);
	obs_data_set_default_string(settings, "udp_target_ip", "127.0.0.1");
	obs_data_set_default_int(settings, "udp_target_port", 5000);
	obs_data_set_default_int(settings, "udp_jpeg_quality", 80);
	obs_data_set_default_int(settings, "udp_chroma_subsampling", 0);
	obs_data_set_default_int(settings, "udp_max_fps", 240);
	obs_data_set_default_int(settings, "udp_fov", 800);
	obs_data_set_default_bool(settings, "enable_digital_zoom", false);
	obs_data_set_default_double(settings, "zoom_level", 1.5);
	obs_data_set_default_bool(settings, "enable_color_boost", false);
	obs_data_set_default_double(settings, "boost_strength", 0.0);
	obs_data_set_default_bool(settings, "reduce_bg_colors", true);
	obs_data_set_default_bool(settings, "adaptive_boost", false);
	obs_data_set_default_bool(settings, "boost_yellow", false);
	obs_data_set_default_bool(settings, "boost_purple", true);
	obs_data_set_default_bool(settings, "boost_red", false);
	obs_data_set_default_double(settings, "shadow_reject", 0.0);
	obs_data_set_default_double(settings, "contrast_crush", 1.0);
	obs_data_set_default_bool(settings, "outline_dilate", true);
}

static obs_properties_t *xudp_get_properties(void *unused)
{
	(void)unused;
	obs_properties_t *props = obs_properties_create();

	obs_properties_add_bool(props, "udp_enabled", "Network Output");

	obs_property_t *res_list = obs_properties_add_list(
		props, "output_resolution", "Output Resolution",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	for (int i = 0; i < 9; i++)
		obs_property_list_add_int(res_list, g_res_table[i].label, i);

	obs_properties_add_text(props, "udp_target_ip", "Target IP",
				OBS_TEXT_DEFAULT);
	obs_properties_add_int(props, "udp_target_port", "Target Port", 1,
			       65535, 1);
	obs_properties_add_int_slider(props, "udp_jpeg_quality", "JPEG Quality",
				      1, 100, 1);
	obs_properties_add_text(
		props, "tip_quality",
		"Tip: 70-85 = best FPS. Above 90 may cause lag.",
		OBS_TEXT_INFO);

	obs_property_t *subsamp_list = obs_properties_add_list(
		props, "udp_chroma_subsampling", "Chroma Subsampling",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(subsamp_list, "4:2:2 (Sharp Outlines)", 0);
	obs_property_list_add_int(subsamp_list, "4:2:0 (Smaller / Faster)", 1);

	obs_properties_add_int_slider(props, "udp_max_fps", "Max Network FPS",
				      1, 360, 1);
	obs_properties_add_int_slider(props, "udp_fov", "FOV (Crop Size)", 128,
				      1920, 8);

	obs_properties_add_bool(props, "enable_digital_zoom", "Zoom");
	obs_properties_add_float_slider(props, "zoom_level", "Zoom Level", 1.0,
					8.0, 0.05);

	obs_properties_add_bool(props, "enable_color_boost",
				"Color Enhancement");
	obs_properties_add_float_slider(props, "boost_strength",
					"Enhancement Strength", 0.0, 5.0, 0.05);
	obs_properties_add_text(
		props, "tip_boost",
		"Start low (1.0-2.0) and increase gradually for best results.",
		OBS_TEXT_INFO);

	obs_properties_add_bool(props, "reduce_bg_colors",
				"Reduce Background Colors");
	obs_properties_add_bool(props, "adaptive_boost",
				"Adaptive Enhancement");

	obs_properties_add_text(props, "label_target_colors",
				"-- Target Colors --", OBS_TEXT_INFO);
	obs_properties_add_bool(props, "boost_yellow", "Enhance Yellow Tones");
	obs_properties_add_bool(props, "boost_purple", "Enhance Purple Tones");
	obs_properties_add_bool(props, "boost_red", "Enhance Red Tones");

	obs_properties_add_text(props, "label_advanced", "Advanced",
				OBS_TEXT_INFO);
	obs_properties_add_float_slider(props, "shadow_reject",
					"Shadow Rejection", 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(props, "contrast_crush",
					"Contrast Crush (Darken BG)", 0.0, 1.0,
					0.01);
	obs_properties_add_bool(props, "outline_dilate",
				"Enable Outline Thickening (Dilation)");

	return props;
}

static void xudp_update(void *data, obs_data_t *settings)
{
	xudp_filter_t *f = (xudp_filter_t *)data;
	if (!f || !settings)
		return;

	int res_idx = (int)obs_data_get_int(settings, "output_resolution");
	if (res_idx < 0)
		res_idx = 0;
	if (res_idx > 8)
		res_idx = 8;

	const char *ip_in = obs_data_get_string(settings, "udp_target_ip");
	if (!ip_in)
		ip_in = "";

	int port_in = (int)obs_data_get_int(settings, "udp_target_port");
	if (port_in < 1)
		port_in = 1;
	if (port_in > 65535)
		port_in = 65535;

	int qual_in = (int)obs_data_get_int(settings, "udp_jpeg_quality");
	if (qual_in < 1)
		qual_in = 1;
	if (qual_in > 100)
		qual_in = 100;

	int subsamp_ui =
		(int)obs_data_get_int(settings, "udp_chroma_subsampling");
	int subsamp_tj = (subsamp_ui == 1) ? TJSAMP_420 : TJSAMP_422;

	int fps_in = (int)obs_data_get_int(settings, "udp_max_fps");
	if (fps_in < 1)
		fps_in = 1;
	if (fps_in > 360)
		fps_in = 360;

	int fov_in = (int)obs_data_get_int(settings, "udp_fov");

	uint32_t ipv4_be = 0;
	bool ip_valid = xudp_parse_ipv4(ip_in, &ipv4_be);

	xudp_net_cfg_t net_cfg;
	AcquireSRWLockExclusive(&f->cfg_lock);

	bool new_enabled = obs_data_get_bool(settings, "udp_enabled");
	bool new_net_valid = new_enabled && ip_valid;
	bool old_net_valid = f->cfg.udp_enabled && f->cfg.target_ip_valid;
	bool net_changed = (old_net_valid != new_net_valid) ||
			   (new_net_valid &&
			    (f->cfg.target_ipv4_be != ipv4_be ||
			     f->cfg.target_port != (uint16_t)port_in));

	f->cfg.udp_enabled = new_enabled;
	f->cfg.out_w = g_res_table[res_idx].width;
	f->cfg.out_h = g_res_table[res_idx].height;

	strncpy(f->cfg.target_ip, ip_in, sizeof(f->cfg.target_ip) - 1);
	f->cfg.target_ip[sizeof(f->cfg.target_ip) - 1] = '\0';
	f->cfg.target_ipv4_be = ipv4_be;
	f->cfg.target_ip_valid = ip_valid;
	f->cfg.target_port = (uint16_t)port_in;
	f->cfg.jpeg_quality = qual_in;
	f->cfg.chroma_subsampling = subsamp_tj;
	f->cfg.max_fps = fps_in;
	f->cfg.fov = fov_in;
	f->cfg.enable_digital_zoom =
		obs_data_get_bool(settings, "enable_digital_zoom");
	f->cfg.zoom_level = obs_data_get_double(settings, "zoom_level");
	f->cfg.enable_color_boost =
		obs_data_get_bool(settings, "enable_color_boost");
	f->cfg.boost_strength = obs_data_get_double(settings, "boost_strength");
	f->cfg.reduce_bg_colors =
		obs_data_get_bool(settings, "reduce_bg_colors");
	f->cfg.adaptive_boost = obs_data_get_bool(settings, "adaptive_boost");
	f->cfg.boost_yellow = obs_data_get_bool(settings, "boost_yellow");
	f->cfg.boost_purple = obs_data_get_bool(settings, "boost_purple");
	f->cfg.boost_red = obs_data_get_bool(settings, "boost_red");
	f->cfg.shadow_reject = obs_data_get_double(settings, "shadow_reject");
	f->cfg.contrast_crush = obs_data_get_double(settings, "contrast_crush");
	f->cfg.outline_dilate = obs_data_get_bool(settings, "outline_dilate");

	if (net_changed || f->cfg.net_gen == 0)
		f->cfg.net_gen++;

	net_cfg.target_ipv4_be = f->cfg.target_ipv4_be;
	net_cfg.target_ip_valid = f->cfg.udp_enabled && f->cfg.target_ip_valid;
	net_cfg.target_port = f->cfg.target_port;
	net_cfg.jpeg_quality = f->cfg.jpeg_quality;
	net_cfg.chroma_subsampling = f->cfg.chroma_subsampling;
	net_cfg.net_gen = f->cfg.net_gen;

	ReleaseSRWLockExclusive(&f->cfg_lock);

	if (f->cfg.udp_enabled && !ip_valid) {
		blog(LOG_WARNING, "[OBS-xUDP] Invalid Target IP: %s",
		     f->cfg.target_ip);
	} else if (f->cfg.udp_enabled && net_changed) {
		blog(LOG_INFO,
		     "[OBS-xUDP] UDP Output Active: %s:%u @ %dfps Q%d (%ux%u)",
		     f->cfg.target_ip, (unsigned)f->cfg.target_port,
		     f->cfg.max_fps, f->cfg.jpeg_quality, f->cfg.out_w,
		     f->cfg.out_h);
	}

	xudp_worker_update_cfg(f->worker, &net_cfg);
}

static void *xudp_create(obs_data_t *settings, obs_source_t *source)
{
	xudp_filter_t *f = (xudp_filter_t *)bzalloc(sizeof(*f));
	if (!f)
		return NULL;

	f->context = source;
	f->prev_mean_sat = 100.0f;
	InitializeSRWLock(&f->cfg_lock);

	wchar_t plugin_dir[MAX_PATH];
	get_plugin_dir(plugin_dir, MAX_PATH);
	f->worker = xudp_worker_create(plugin_dir);

	xudp_update(f, settings);
	return f;
}

static void destroy_ring_slots(xudp_stage_slot_t *slots, int count)
{
	for (int i = 0; i < count; i++) {
		if (slots[i].surface) {
			gs_stagesurface_destroy(slots[i].surface);
			slots[i].surface = NULL;
		}
		slots[i].width = 0;
		slots[i].height = 0;
		slots[i].staged = false;
	}
}

static void xudp_destroy(void *data)
{
	xudp_filter_t *f = (xudp_filter_t *)data;
	if (!f)
		return;

	/* Stop worker before tearing down OBS graphics resources */
	xudp_worker_destroy(f->worker);
	f->worker = NULL;

	obs_enter_graphics();
	destroy_ring_slots(f->ring, XUDP_RING_SIZE);
	destroy_ring_slots(f->sat_ring, XUDP_RING_SIZE);

	if (f->src_texrender)
		gs_texrender_destroy(f->src_texrender);
	if (f->out_tex_a)
		gs_texrender_destroy(f->out_tex_a);
	if (f->out_tex_b)
		gs_texrender_destroy(f->out_tex_b);
	if (f->sat_texrender)
		gs_texrender_destroy(f->sat_texrender);
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();

	bfree(f);
}

static bool ensure_gpu_resources(xudp_filter_t *f, uint32_t out_w,
				 uint32_t out_h)
{
	if (!f->effect && !f->effect_attempted) {
		f->effect_attempted = true;
		char *err = NULL;
		f->effect = gs_effect_create(XUDP_EFFECT_SOURCE,
					     "obs_xudp_effect", &err);
		if (!f->effect) {
			blog(LOG_ERROR,
			     "[OBS-xUDP] Failed to compile shader: %s",
			     err ? err : "unknown");
			bfree(err);
			return false;
		}
		bfree(err);

		f->ep_image = gs_effect_get_param_by_name(f->effect, "image");
		f->ep_uv_offset =
			gs_effect_get_param_by_name(f->effect, "uv_offset");
		f->ep_uv_scale =
			gs_effect_get_param_by_name(f->effect, "uv_scale");
		f->ep_texel_size =
			gs_effect_get_param_by_name(f->effect, "texel_size");
		f->ep_eff_strength =
			gs_effect_get_param_by_name(f->effect, "eff_strength");
		f->ep_shadow_reject =
			gs_effect_get_param_by_name(f->effect, "shadow_reject");
		f->ep_contrast_crush = gs_effect_get_param_by_name(
			f->effect, "contrast_crush");
		f->ep_target_hue =
			gs_effect_get_param_by_name(f->effect, "target_hue");
		f->ep_flags_mask =
			gs_effect_get_param_by_name(f->effect, "flags_mask");
	}
	if (!f->effect)
		return false;

	if (!f->src_texrender)
		f->src_texrender = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (!f->out_tex_a)
		f->out_tex_a = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (!f->out_tex_b)
		f->out_tex_b = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (!f->sat_texrender)
		f->sat_texrender = gs_texrender_create(GS_BGRA, GS_ZS_NONE);

	if (!f->src_texrender || !f->out_tex_a || !f->out_tex_b ||
	    !f->sat_texrender)
		return false;

	if (f->ring_w != out_w || f->ring_h != out_h) {
		destroy_ring_slots(f->ring, XUDP_RING_SIZE);
		for (int i = 0; i < XUDP_RING_SIZE; i++) {
			f->ring[i].surface =
				gs_stagesurface_create(out_w, out_h, GS_BGRA);
			if (!f->ring[i].surface)
				return false;
			f->ring[i].width = out_w;
			f->ring[i].height = out_h;
			f->ring[i].staged = false;
		}
		f->ring_w = out_w;
		f->ring_h = out_h;
		f->ring_cur = 0;
	}

	if (!f->sat_ring[0].surface) {
		for (int i = 0; i < XUDP_RING_SIZE; i++) {
			f->sat_ring[i].surface = gs_stagesurface_create(
				XUDP_SAT_DIM, XUDP_SAT_DIM, GS_BGRA);
			if (!f->sat_ring[i].surface)
				return false;
			f->sat_ring[i].width = XUDP_SAT_DIM;
			f->sat_ring[i].height = XUDP_SAT_DIM;
			f->sat_ring[i].staged = false;
		}
		f->sat_cur = 0;
	}

	return true;
}

static gs_texture_t *run_effect_pass(xudp_filter_t *f, gs_texrender_t *dst_tr,
				     uint32_t dst_w, uint32_t dst_h,
				     gs_texture_t *src_tex,
				     const char *tech_name)
{
	gs_texrender_reset(dst_tr);
	if (!gs_texrender_begin(dst_tr, dst_w, dst_h))
		return NULL;

	struct vec4 clear_col = {0};
	gs_clear(GS_CLEAR_COLOR, &clear_col, 0.0f, 0);
	gs_ortho(0.0f, (float)dst_w, 0.0f, (float)dst_h, -100.0f, 100.0f);

	gs_blend_state_push();
	gs_enable_blending(false);

	gs_effect_set_texture(f->ep_image, src_tex);
	while (gs_effect_loop(f->effect, tech_name))
		gs_draw_sprite(src_tex, 0, dst_w, dst_h);

	gs_blend_state_pop();
	gs_texrender_end(dst_tr);

	return gs_texrender_get_texture(dst_tr);
}

static void xudp_video_render(void *data, gs_effect_t *obs_effect)
{
	(void)obs_effect;
	xudp_filter_t *f = (xudp_filter_t *)data;
	if (!f)
		return;

	xudp_cfg_t cfg;
	AcquireSRWLockShared(&f->cfg_lock);
	cfg = f->cfg;
	ReleaseSRWLockShared(&f->cfg_lock);

	if (!cfg.udp_enabled || !cfg.target_ip_valid) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	obs_source_t *target = obs_filter_get_target(f->context);
	if (!target) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	uint32_t src_w = obs_source_get_base_width(target);
	uint32_t src_h = obs_source_get_base_height(target);
	if (src_w == 0 || src_h == 0) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	uint64_t now_ns = os_gettime_ns();
	if (!xudp_fps_should_capture(now_ns, cfg.max_fps, &f->next_capture_ns)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	if (!ensure_gpu_resources(f, cfg.out_w, cfg.out_h)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	/* 1. Render target source once into src_texrender */
	gs_texrender_reset(f->src_texrender);
	if (!gs_texrender_begin(f->src_texrender, src_w, src_h)) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	struct vec4 clear_col = {0};
	gs_clear(GS_CLEAR_COLOR, &clear_col, 0.0f, 0);
	gs_ortho(0.0f, (float)src_w, 0.0f, (float)src_h, -100.0f, 100.0f);
	obs_source_video_render(target);
	gs_texrender_end(f->src_texrender);

	gs_texture_t *src_tex = gs_texrender_get_texture(f->src_texrender);
	if (!src_tex) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	/* 2. Compute exact center-50% crop & zoom UV transform */
	double eff_zoom =
		(cfg.enable_digital_zoom && cfg.zoom_level > 1.0)
			? cfg.zoom_level
			: 1.0;
	uint32_t min_dim = (src_w < src_h) ? src_w : src_h;
	uint32_t base_fov =
		(cfg.fov > 0 && (uint32_t)cfg.fov <= min_dim)
			? (uint32_t)cfg.fov
			: min_dim;
	int crop_side_i = (int)((double)base_fov / eff_zoom);
	if (crop_side_i < 16)
		crop_side_i = 16;
	uint32_t crop_w = ((uint32_t)crop_side_i <= src_w) ? (uint32_t)crop_side_i
							   : src_w;
	uint32_t crop_h = ((uint32_t)crop_side_i <= src_h) ? (uint32_t)crop_side_i
							   : src_h;

	struct vec2 uv_offset = {
		((float)(src_w - crop_w) * 0.5f) / (float)src_w,
		((float)(src_h - crop_h) * 0.5f) / (float)src_h,
	};
	struct vec2 uv_scale = {
		(float)crop_w / (float)src_w,
		(float)crop_h / (float)src_h,
	};
	struct vec2 texel_size = {
		1.0f / (float)cfg.out_w,
		1.0f / (float)cfg.out_h,
	};
	gs_effect_set_vec2(f->ep_uv_offset, &uv_offset);
	gs_effect_set_vec2(f->ep_uv_scale, &uv_scale);
	gs_effect_set_vec2(f->ep_texel_size, &texel_size);

	/* 3. Optional 16x16 adaptive saturation readback (zero-stall 2-slot ring) */
	float eff_strength = (float)cfg.boost_strength;
	if (cfg.enable_color_boost && cfg.adaptive_boost) {
		int sat_prev = f->sat_cur ^ 1;
		if (f->sat_ring[sat_prev].staged) {
			uint8_t *sdata = NULL;
			uint32_t slinesize = 0;
			if (gs_stagesurface_map(f->sat_ring[sat_prev].surface,
						&sdata, &slinesize)) {
				uint32_t sum = 0;
				for (uint32_t y = 0; y < XUDP_SAT_DIM; y++) {
					const uint8_t *row =
						sdata + (size_t)y * slinesize;
					for (uint32_t x = 0; x < XUDP_SAT_DIM;
					     x++) {
						sum += row[x * 4U];
					}
				}
				f->prev_mean_sat =
					(float)sum /
					(float)(XUDP_SAT_DIM * XUDP_SAT_DIM);
				gs_stagesurface_unmap(
					f->sat_ring[sat_prev].surface);
			}
			f->sat_ring[sat_prev].staged = false;
		}

		gs_texture_t *sat_tex = run_effect_pass(
			f, f->sat_texrender, XUDP_SAT_DIM, XUDP_SAT_DIM,
			src_tex, "DrawSatDownsample");
		if (sat_tex) {
			gs_stage_texture(f->sat_ring[f->sat_cur].surface,
					 sat_tex);
			f->sat_ring[f->sat_cur].staged = true;
			f->sat_cur ^= 1;
		}

		if (f->prev_mean_sat < 50.0f)
			eff_strength *= 1.35f;
		else if (f->prev_mean_sat > 150.0f)
			eff_strength *= 0.85f;
	}

	/* 4. GPU color + resize passes */
	gs_texture_t *final_tex = NULL;
	if (!cfg.enable_color_boost) {
		final_tex = run_effect_pass(f, f->out_tex_a, cfg.out_w,
					    cfg.out_h, src_tex,
					    "DrawPassthroughCrop");
	} else {
		float target_hue = 145.0f;
		if (cfg.boost_yellow && !cfg.boost_purple && !cfg.boost_red)
			target_hue = 25.0f;
		else if (cfg.boost_red && !cfg.boost_yellow &&
			 !cfg.boost_purple)
			target_hue = 5.0f;

		struct vec4 flags_mask = {
			cfg.reduce_bg_colors ? 1.0f : 0.0f,
			cfg.boost_yellow ? 1.0f : 0.0f,
			cfg.boost_purple ? 1.0f : 0.0f,
			cfg.boost_red ? 1.0f : 0.0f,
		};

		gs_effect_set_float(f->ep_eff_strength, eff_strength);
		gs_effect_set_float(f->ep_shadow_reject,
				    (float)cfg.shadow_reject);
		gs_effect_set_float(f->ep_contrast_crush,
				    (float)cfg.contrast_crush);
		gs_effect_set_float(f->ep_target_hue, target_hue);
		gs_effect_set_vec4(f->ep_flags_mask, &flags_mask);

		if (!cfg.outline_dilate) {
			final_tex = run_effect_pass(f, f->out_tex_a, cfg.out_w,
						    cfg.out_h, src_tex,
						    "DrawColorSingle");
		} else {
			gs_texture_t *t1 = run_effect_pass(
				f, f->out_tex_a, cfg.out_w, cfg.out_h, src_tex,
				"DrawHsvMask");
			gs_texture_t *t2 =
				t1 ? run_effect_pass(f, f->out_tex_b, cfg.out_w,
						     cfg.out_h, t1,
						     "DrawDilateH")
				   : NULL;
			final_tex =
				t2 ? run_effect_pass(f, f->out_tex_a, cfg.out_w,
						     cfg.out_h, t2,
						     "DrawDilateVFinish")
				   : NULL;
		}
	}

	/* 5. 2-slot async GPU->CPU staging ring */
	int prev_idx = f->ring_cur ^ 1;
	if (f->ring[prev_idx].staged) {
		uint8_t *mapped = NULL;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(f->ring[prev_idx].surface, &mapped,
					&linesize)) {
			xudp_worker_submit_frame(f->worker, mapped,
						 f->ring[prev_idx].width,
						 f->ring[prev_idx].height,
						 linesize);
			gs_stagesurface_unmap(f->ring[prev_idx].surface);
		}
		f->ring[prev_idx].staged = false;
	}

	if (final_tex) {
		gs_stage_texture(f->ring[f->ring_cur].surface, final_tex);
		f->ring[f->ring_cur].staged = true;
		f->ring_cur ^= 1;
	}

	obs_source_skip_video_filter(f->context);
}

static struct obs_source_info g_xudp_filter_info = {
	.id = "color_correction_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = xudp_get_name,
	.create = xudp_create,
	.destroy = xudp_destroy,
	.get_defaults = xudp_get_defaults,
	.get_properties = xudp_get_properties,
	.update = xudp_update,
	.video_render = xudp_video_render,
};

bool obs_module_load(void)
{
	obs_register_source(&g_xudp_filter_info);
	return true;
}

void obs_module_unload(void)
{
}
