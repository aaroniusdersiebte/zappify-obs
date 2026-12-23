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

// OBS source "Zappify module": shows one layer rendered by the Zappify app.

#include "layer-hub.h"

#include <algorithm>

#define S_LAYER "layer"
#define S_WIDTH "width_pct"
#define S_HEIGHT "height_pct"
#define S_LAST_CX "last_cx"
#define S_LAST_CY "last_cy"

#define T_(s) obs_module_text(s)

namespace {

struct ModuleSource {
	obs_source_t *source = nullptr;
	LayerRef layer;
	std::string key;
	bool showing = false;
	int width_pct = 100;
	int height_pct = 100;
	// Size of the last session, so items keep their box while Zappify is not running
	uint32_t last_cx = 0;
	uint32_t last_cy = 0;
};

const char *get_name(void *)
{
	return T_("Zappify.Source");
}

void send_simple(const char *type, const std::string &key)
{
	obs_data_t *m = obs_data_create();
	obs_data_set_string(m, "t", type);
	obs_data_set_string(m, "layer", key.c_str());
	hub::send(m);
	obs_data_release(m);
}

void update(void *data, obs_data_t *settings)
{
	auto *s = static_cast<ModuleSource *>(data);
	const std::string key = obs_data_get_string(settings, S_LAYER);
	if (key != s->key || !s->layer) {
		LayerRef old = s->layer;
		s->layer = key.empty() ? nullptr : hub::acquire(key);
		s->key = key;
		if (s->showing && s->layer)
			hub::set_showing(s->layer, true);
		if (old) {
			if (s->showing)
				hub::set_showing(old, false);
			hub::release(old);
		}
	}
	const int w = (int)obs_data_get_int(settings, S_WIDTH);
	const int h = (int)obs_data_get_int(settings, S_HEIGHT);
	if (w != s->width_pct || h != s->height_pct) {
		s->width_pct = w;
		s->height_pct = h;
		if (!key.empty()) {
			obs_data_t *m = obs_data_create();
			obs_data_set_string(m, "t", "size");
			obs_data_set_string(m, "layer", key.c_str());
			obs_data_set_int(m, "w", w);
			obs_data_set_int(m, "h", h);
			hub::send(m);
			obs_data_release(m);
		}
	}
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new ModuleSource();
	s->source = source;
	// Stored values are no user change - do not report them on load
	s->width_pct = (int)obs_data_get_int(settings, S_WIDTH);
	s->height_pct = (int)obs_data_get_int(settings, S_HEIGHT);
	s->last_cx = (uint32_t)std::clamp<long long>(obs_data_get_int(settings, S_LAST_CX), 0, 16384);
	s->last_cy = (uint32_t)std::clamp<long long>(obs_data_get_int(settings, S_LAST_CY), 0, 16384);
	update(s, settings);
	return s;
}

void destroy(void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	if (s->layer) {
		if (s->showing)
			hub::set_showing(s->layer, false);
		hub::release(s->layer);
	}
	delete s;
}

void show(void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	if (s->showing)
		return;
	s->showing = true;
	if (s->layer)
		hub::set_showing(s->layer, true);
}

void hide(void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	if (!s->showing)
		return;
	s->showing = false;
	if (s->layer)
		hub::set_showing(s->layer, false);
}

uint32_t get_width(void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	const LayerFrame f = hub::frame(s->layer);
	if (f.valid)
		s->last_cx = f.width();
	return s->last_cx;
}

uint32_t get_height(void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	const LayerFrame f = hub::frame(s->layer);
	if (f.valid)
		s->last_cy = f.height();
	return s->last_cy;
}

void save(void *data, obs_data_t *settings)
{
	auto *s = static_cast<ModuleSource *>(data);
	obs_data_set_int(settings, S_LAST_CX, s->last_cx);
	obs_data_set_int(settings, S_LAST_CY, s->last_cy);
}

void render(void *data, gs_effect_t *)
{
	auto *s = static_cast<ModuleSource *>(data);
	if (s->layer)
		hub::draw(s->layer);
}

void get_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, S_LAYER, "");
	obs_data_set_default_int(settings, S_WIDTH, 100);
	obs_data_set_default_int(settings, S_HEIGHT, 100);
}

bool open_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	if (s && !s->key.empty())
		send_simple("open", s->key);
	return false;
}

obs_properties_t *get_properties(void *data)
{
	auto *s = static_cast<ModuleSource *>(data);
	obs_properties_t *props = obs_properties_create();
	const auto entries = hub::catalog();
	if (!hub::connected())
		obs_properties_add_text(props, "offline", T_(hub::busy() ? "Zappify.Busy" : "Zappify.Offline"),
					OBS_TEXT_INFO);
	obs_property_t *list = obs_properties_add_list(props, S_LAYER, T_("Zappify.Module"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(list, T_("Zappify.Choose"), "");
	bool found = !s || s->key.empty();
	for (const auto &e : entries) {
		obs_property_list_add_string(list, e.name.c_str(), e.key.c_str());
		if (s && e.key == s->key)
			found = true;
	}
	if (!found)
		obs_property_list_add_string(list, s->key.c_str(), s->key.c_str());
	obs_property_t *w = obs_properties_add_int_slider(props, S_WIDTH, T_("Zappify.Width"), 25, 300, 1);
	obs_property_t *h = obs_properties_add_int_slider(props, S_HEIGHT, T_("Zappify.Height"), 25, 300, 1);
	obs_property_int_set_suffix(w, " %");
	obs_property_int_set_suffix(h, " %");
	obs_property_set_long_description(w, T_("Zappify.Size.Hint"));
	obs_property_set_long_description(h, T_("Zappify.Size.Hint"));
	obs_properties_add_button(props, "open", T_("Zappify.Open"), open_clicked);
	return props;
}

obs_source_info make_info()
{
	obs_source_info i = {};
	i.id = "zappify_module_source";
	i.type = OBS_SOURCE_TYPE_INPUT;
	// No OBS_SOURCE_SRGB: the page was composited in non-linear space (like in a browser),
	// blending it the same way keeps shadows and glass identical.
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	i.get_name = get_name;
	i.create = create;
	i.destroy = destroy;
	i.update = update;
	i.show = show;
	i.hide = hide;
	i.get_width = get_width;
	i.get_height = get_height;
	i.save = save;
	i.video_render = render;
	i.get_defaults = get_defaults;
	i.get_properties = get_properties;
	i.icon_type = OBS_ICON_TYPE_BROWSER;
	return i;
}

} // namespace

struct obs_source_info zappify_module_source_info = make_info();
