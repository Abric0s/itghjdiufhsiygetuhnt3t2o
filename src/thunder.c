#include <obs-module.h>

#include "thunder.h"

#define T_(s) obs_module_text(s)

#define S_VOLUME "thunder_volume"
#define S_DELAY "thunder_delay"
#define S_LENGTH "thunder_length"

struct thunder_source {
	obs_source_t *source;
	le_thunder_engine_t *engine;
};

static const char *thunder_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return T_("LaserEyes.Thunder");
}

static void thunder_update(void *data, obs_data_t *settings)
{
	struct thunder_source *s = data;
	le_thunder_engine_set(s->engine, (float)obs_data_get_double(settings, S_VOLUME),
			      (float)obs_data_get_double(settings, S_DELAY),
			      (float)obs_data_get_double(settings, S_LENGTH));
}

static void *thunder_create(obs_data_t *settings, obs_source_t *source)
{
	struct thunder_source *s = bzalloc(sizeof(struct thunder_source));
	s->source = source;
	s->engine = le_thunder_engine_create(source);
	if (!s->engine)
		blog(LOG_WARNING, "[laser-eyes] could not start the thunder audio thread");

	thunder_update(s, settings);
	return s;
}

static void thunder_destroy(void *data)
{
	struct thunder_source *s = data;
	le_thunder_engine_destroy(s->engine);
	bfree(s);
}

static bool test_clicked(obs_properties_t *props, obs_property_t *property, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(property);
	UNUSED_PARAMETER(data);
	le_thunder_notify(1.0f);
	return false;
}

static obs_properties_t *thunder_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *p = obs_properties_create();

	obs_properties_add_float_slider(p, S_VOLUME, T_("LaserEyes.Thunder.Volume"), 0.0, 2.0, 0.01);
	obs_properties_add_float_slider(p, S_DELAY, T_("LaserEyes.Thunder.Delay"), 0.0, 2.0, 0.01);
	obs_properties_add_float_slider(p, S_LENGTH, T_("LaserEyes.Thunder.Length"), 1.5, 8.0, 0.1);
	obs_properties_add_button(p, "thunder_test", T_("LaserEyes.Thunder.Test"), test_clicked);

	return p;
}

static void thunder_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, S_VOLUME, 1.0);
	obs_data_set_default_double(s, S_DELAY, 0.08);
	obs_data_set_default_double(s, S_LENGTH, 4.0);
}

struct obs_source_info laser_eyes_thunder = {
	.id = "laser_eyes_thunder",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_AUDIO,
	.get_name = thunder_name,
	.create = thunder_create,
	.destroy = thunder_destroy,
	.update = thunder_update,
	.get_defaults = thunder_defaults,
	.get_properties = thunder_properties,
	.icon_type = OBS_ICON_TYPE_AUDIO_OUTPUT,
};
