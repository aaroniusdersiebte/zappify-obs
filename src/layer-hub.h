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

#pragma once

#include <obs-module.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Visible part of a Zappify layer. x/y/w/h are fractions of the layer page, cw/ch the
// page size in canvas pixels. A source is exactly w*cw x h*ch pixels large.
struct LayerFrame {
	float x = 0.f, y = 0.f, w = 1.f, h = 1.f;
	uint32_t cw = 1920, ch = 1080;
	bool valid = false;
	uint32_t width() const;
	uint32_t height() const;
};

struct CatalogEntry {
	std::string key;
	std::string name;
};

struct Layer;
using LayerRef = std::shared_ptr<Layer>;

namespace hub {
void start();
void stop();

LayerRef acquire(const std::string &key);
void release(const LayerRef &layer);
void set_showing(const LayerRef &layer, bool showing);

LayerFrame frame(const LayerRef &layer);
// Graphics thread only.
void draw(const LayerRef &layer);

std::vector<CatalogEntry> catalog();
bool connected();
// Zappify runs, but already serves another OBS
bool busy();
void send(obs_data_t *msg);
} // namespace hub

extern struct obs_source_info zappify_module_source_info;
