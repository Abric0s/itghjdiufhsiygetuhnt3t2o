#include <obs-module.h>

#include "thunder.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("laser-eyes", "en-US")

#ifndef LASER_EYES_VERSION
#define LASER_EYES_VERSION "unknown"
#endif

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Laser Eyes: video filter that tracks the eyes, shoots laser beams and calls down lightning, plus a thunder audio source";
}

extern struct obs_source_info laser_eyes_filter;

bool obs_module_load(void)
{
	obs_register_source(&laser_eyes_filter);
	obs_register_source(&laser_eyes_thunder);
	blog(LOG_INFO, "[laser-eyes] loaded, version %s", LASER_EYES_VERSION);
	return true;
}
