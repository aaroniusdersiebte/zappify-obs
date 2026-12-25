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

#include <obs-module.h>
#include <plugin-support.h>
#include "layer-hub.h"

extern struct obs_source_info zappify_color_keep_info;

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("zappify-sources", "en-US")

bool obs_module_load(void)
{
	obs_register_source(&zappify_module_source_info);
	obs_register_source(&zappify_color_keep_info);
	hub::start();
	obs_log(LOG_INFO, "plugin loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	hub::stop();
	obs_log(LOG_INFO, "plugin unloaded");
}
