/*
Zappify Sources for OBS
Copyright (C) 2026 Aaronius

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

// Filter "keep color": only pixels close to the chosen color stay visible (the inverse of a color key).

#include <obs-module.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <plugin-support.h>

#include <cmath>

#define S_COLOR "color"
#define S_TOLERANCE "tolerance"
#define S_SOFTNESS "softness"

#define T_(s) obs_module_text(s)

namespace {

// Embedded so that the DLL alone identifies the installed version
const char *EFFECT = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float3 key_ycc;
uniform float luma_weight;
uniform float tolerance;
uniform float softness;

sampler_state linearSampler {
	Filter = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct VertData {
	float4 pos : POSITION;
	float2 uv : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
	VertData v_out;
	v_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	v_out.uv = v_in.uv;
	return v_out;
}

float4 PSColorKeep(VertData v_in) : TARGET
{
	float4 pixel = image.Sample(linearSampler, v_in.uv);
	if (pixel.a <= 0.001)
		return float4(0.0, 0.0, 0.0, 0.0);
	float3 c = saturate(pixel.rgb / pixel.a);
	float y = dot(c, float3(0.299, 0.587, 0.114));
	float3 d = float3(y, (c.b - y) * 0.564, (c.r - y) * 0.713) - key_ycc;
	d.x *= luma_weight;
	return pixel * (1.0 - smoothstep(tolerance, tolerance + softness, length(d)));
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader = PSColorKeep(v_in);
	}
}
)";

struct ColorKeep {
	obs_source_t *context = nullptr;
	gs_effect_t *effect = nullptr;
	struct vec3 key_ycc = {};
	float luma_weight = 1.0f;
	float tolerance = 0.25f;
	float softness = 0.06f;
};

const char *get_name(void *)
{
	return T_("Zappify.ColorKeep");
}

void update(void *data, obs_data_t *settings)
{
	auto *f = static_cast<ColorKeep *>(data);
	struct vec4 c;
	vec4_from_rgba(&c, (uint32_t)obs_data_get_int(settings, S_COLOR));
	const float y = 0.299f * c.x + 0.587f * c.y + 0.114f * c.z;
	const float cb = (c.z - y) * 0.564f;
	const float cr = (c.x - y) * 0.713f;
	vec3_set(&f->key_ycc, y, cb, cr);
	// Colored keys ignore shading mostly; for gray/white/black only brightness can separate
	f->luma_weight = std::sqrt(cb * cb + cr * cr) < 0.08f ? 1.0f : 0.35f;
	f->tolerance = (float)obs_data_get_double(settings, S_TOLERANCE);
	f->softness = (float)obs_data_get_double(settings, S_SOFTNESS);
}

void destroy(void *data)
{
	auto *f = static_cast<ColorKeep *>(data);
	if (f->effect) {
		obs_enter_graphics();
		gs_effect_destroy(f->effect);
		obs_leave_graphics();
	}
	delete f;
}

void *create(obs_data_t *settings, obs_source_t *context)
{
	auto *f = new ColorKeep;
	f->context = context;
	char *error = nullptr;
	obs_enter_graphics();
	f->effect = gs_effect_create(EFFECT, "zappify-color-keep", &error);
	obs_leave_graphics();
	if (!f->effect)
		obs_log(LOG_ERROR, "color keep effect failed: %s", error ? error : "unknown");
	bfree(error);
	update(f, settings);
	return f;
}

void render(void *data, gs_effect_t *)
{
	auto *f = static_cast<ColorKeep *>(data);
	if (!f->effect || !obs_source_process_filter_begin(f->context, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING)) {
		obs_source_skip_video_filter(f->context);
		return;
	}
	gs_effect_set_vec3(gs_effect_get_param_by_name(f->effect, "key_ycc"), &f->key_ycc);
	gs_effect_set_float(gs_effect_get_param_by_name(f->effect, "luma_weight"), f->luma_weight);
	gs_effect_set_float(gs_effect_get_param_by_name(f->effect, "tolerance"), f->tolerance);
	gs_effect_set_float(gs_effect_get_param_by_name(f->effect, "softness"), f->softness);

	// Input and output are premultiplied
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->context, f->effect, 0, 0);
	gs_blend_state_pop();
}

obs_properties_t *properties(void *)
{
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_color(p, S_COLOR, T_("Zappify.ColorKeep.Color"));
	obs_properties_add_float_slider(p, S_TOLERANCE, T_("Zappify.ColorKeep.Tolerance"), 0.02, 0.8, 0.01);
	obs_properties_add_float_slider(p, S_SOFTNESS, T_("Zappify.ColorKeep.Softness"), 0.001, 0.3, 0.001);
	return p;
}

void defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, S_COLOR, 0xff0000ff); // red (ABGR)
	obs_data_set_default_double(settings, S_TOLERANCE, 0.25);
	obs_data_set_default_double(settings, S_SOFTNESS, 0.06);
}

} // namespace

struct obs_source_info zappify_color_keep_info = [] {
	struct obs_source_info info = {};
	info.id = "zappify_color_keep";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = get_name;
	info.create = create;
	info.destroy = destroy;
	info.update = update;
	info.video_render = render;
	info.get_properties = properties;
	info.get_defaults = defaults;
	return info;
}();
