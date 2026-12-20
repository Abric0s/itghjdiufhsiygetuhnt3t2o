#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <math.h>
#include <stdint.h>

#include "face-tracker.h"
#include "thunder.h"

/* --- ключи настроек (старые остались прежними, чтобы сохранённые сцены не сломались) --- */
#define S_EYE_L_X "eye_l_x"
#define S_EYE_L_Y "eye_l_y"
#define S_EYE_R_X "eye_r_x"
#define S_EYE_R_Y "eye_r_y"
#define S_ANGLE_L "angle_l"
#define S_ANGLE_R "angle_r"
#define S_LENGTH "beam_length"
#define S_WIDTH "beam_width"
#define S_GLOW "glow"
#define S_COLOR "beam_color"
#define S_FLICKER "flicker_amount"
#define S_FLICKER_SPEED "flicker_speed"
/* новые */
#define S_TRACK "track_eyes"
#define S_SMOOTH "track_smoothing"
#define S_FOLLOW_ROLL "follow_head_tilt"
#define S_SCALE_FACE "scale_with_face"
#define S_MIN_CONF "track_min_confidence"
#define S_DETECT_SIZE "track_detect_size"
/* молнии */
#define S_BOLTS "bolts_enabled"
#define S_BOLT_MIN "bolts_interval_min"
#define S_BOLT_MAX "bolts_interval_max"
#define S_BOLT_COUNT "bolts_per_strike"
#define S_BOLT_POWER "bolts_power"
#define S_BOLT_WIDTH "bolts_width"
#define S_BOLT_REACH "bolts_reach"
#define S_BOLT_SPREAD "bolts_spread"
#define S_BOLT_COLOR "bolts_color"
#define S_FLASH "bolts_flash"
#define S_SHAKE "bolts_shake"
#define S_BOLT_NOW "bolts_strike_now"

#define T_(s) obs_module_text(s)

#define LE_PI 3.14159265358979323846f

/* --- параметры трекинга --- */
#define DETECT_MIN_SIDE 64          /* меньше — сеть не работает, трекинг пропускаем */
#define CAPTURE_INTERVAL 0.066f     /* не чаще ~15 раз в секунду */
#define FACE_HOLD_TIME 0.35f        /* сколько держим лучи после потери лица, сек */
#define FADE_SPEED 5.0f             /* скорость появления/затухания лучей (1/сек) */
#define REF_EYE_DIST 0.12f          /* типичное расстояние между глазами в долях высоты кадра */

/* --- параметры молний --- */
#define STRIKE_TIME 1.3f            /* сколько длится один удар, сек */
#define MAX_BOLTS 3

struct laser_eyes {
	obs_source_t *source;
	gs_effect_t *effect;

	gs_eparam_t *p_eye_l;
	gs_eparam_t *p_eye_r;
	gs_eparam_t *p_dir_l;
	gs_eparam_t *p_dir_r;
	gs_eparam_t *p_aspect;
	gs_eparam_t *p_length;
	gs_eparam_t *p_width;
	gs_eparam_t *p_glow;
	gs_eparam_t *p_color;
	gs_eparam_t *p_flicker;
	gs_eparam_t *p_time;
	gs_eparam_t *p_bolt[MAX_BOLTS];
	gs_eparam_t *p_bolt_seed;
	gs_eparam_t *p_bolt_count;
	gs_eparam_t *p_bolt_color;
	gs_eparam_t *p_bolt_width;
	gs_eparam_t *p_bolt_energy;
	gs_eparam_t *p_flash;
	gs_eparam_t *p_shake;

	/* ручные настройки */
	struct vec2 eye_l;
	struct vec2 eye_r;
	double angle_l;
	double angle_r;
	struct vec4 color;
	float beam_length;
	float beam_width;
	float glow;
	float flicker_amount;
	float flicker_speed;

	/* настройки трекинга */
	bool track;
	float smoothing;
	bool follow_roll;
	bool scale_face;
	float min_conf;
	uint32_t detect_side;

	/* настройки молний */
	bool bolts_on;
	float bolt_min;
	float bolt_max;
	int bolt_count;
	float bolt_power;
	float bolt_width;
	float bolt_reach;
	float bolt_spread;
	float flash_amt;
	float shake_amt;
	struct vec4 bolt_color;

	/* состояние молний */
	bool striking;
	bool force_strike;
	float strike_t;
	float next_strike;
	float strike_energy; /* яркость молний прямо сейчас, 0..1.3 */
	float strike_flash;
	struct vec2 strike_shake;
	int strike_bolts;
	struct vec4 bolt_geo[MAX_BOLTS];
	struct vec3 bolt_seed;
	uint32_t rng;

	/* анимация мерцания */
	float time;
	float flicker;

	/* трекинг */
	le_tracker_t *tracker;
	gs_texrender_t *texrender;
	gs_stagesurf_t *stage;
	uint32_t stage_w;
	uint32_t stage_h;
	uint8_t *bgr;
	size_t bgr_cap;
	float capture_wait;

	uint64_t last_seq;
	bool face_active;
	float since_seen;
	float visibility;

	struct vec2 tgt_l, tgt_r;  /* последние найденные позиции глаз */
	float tgt_roll, tgt_dist;
	struct vec2 cur_l, cur_r;  /* сглаженные позиции, которые рисуем */
	float cur_roll, cur_dist;
};

static const char *laser_eyes_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return T_("LaserEyes");
}

static inline float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static float rand01(struct laser_eyes *f)
{
	uint32_t x = f->rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	f->rng = x;
	return (float)(x >> 8) * (1.0f / 16777216.0f);
}

/* Яркость молнии через t секунд после удара: несколько быстрых импульсов и затухающее послесвечение. */
static float strike_energy_at(float t)
{
	static const float pt[4] = {0.0f, 0.085f, 0.17f, 0.31f};
	static const float pa[4] = {1.0f, 0.55f, 0.85f, 0.4f};
	float e = 0.0f;

	for (int i = 0; i < 4; i++) {
		if (t >= pt[i])
			e += pa[i] * expf(-(t - pt[i]) / 0.06f);
	}
	e += 0.3f * expf(-t / 0.3f);

	return e > 1.3f ? 1.3f : e;
}

/* Начинает новый удар: выбирает, где пройдут молнии. */
static void start_strike(struct laser_eyes *f)
{
	/* центр, вокруг которого бьют молнии: между глазами или середина кадра */
	float cx = 0.5f;
	if (f->track) {
		if (f->face_active)
			cx = (f->cur_l.x + f->cur_r.x) * 0.5f;
	} else {
		cx = (f->eye_l.x + f->eye_r.x) * 0.5f;
	}

	f->strike_bolts = f->bolt_count;
	f->strike_t = 0.0f;
	f->striking = true;

	/* молнии бьют по обе стороны от головы, чтобы не закрывать лицо */
	float side = rand01(f) < 0.5f ? -1.0f : 1.0f;
	float seeds[3];

	for (int i = 0; i < MAX_BOLTS; i++) {
		float off = 0.07f + rand01(f) * f->bolt_spread * 0.55f;
		float ex = clampf(cx + side * off, 0.03f, 0.97f);
		float ey = f->bolt_reach * (0.78f + 0.22f * rand01(f));
		float sx = clampf(ex + (rand01(f) - 0.5f) * 0.28f, 0.0f, 1.0f);

		vec4_set(&f->bolt_geo[i], sx, -0.03f, ex, ey);
		seeds[i] = 1.0f + rand01(f) * 60.0f;
		side = -side;
	}
	vec3_set(&f->bolt_seed, seeds[0], seeds[1], seeds[2]);

	le_thunder_notify(0.55f + 0.45f * f->bolt_power);
}

static void set_dir(struct vec2 *dir, double degrees)
{
	/* 0 deg = вправо, 90 deg = вниз (ось Y в кадре направлена вниз) */
	float rad = (float)(degrees * (double)LE_PI / 180.0);
	vec2_set(dir, cosf(rad), sinf(rad));
}

static void laser_eyes_update(void *data, obs_data_t *settings)
{
	struct laser_eyes *f = data;

	vec2_set(&f->eye_l, (float)obs_data_get_double(settings, S_EYE_L_X),
		 (float)obs_data_get_double(settings, S_EYE_L_Y));
	vec2_set(&f->eye_r, (float)obs_data_get_double(settings, S_EYE_R_X),
		 (float)obs_data_get_double(settings, S_EYE_R_Y));

	f->angle_l = obs_data_get_double(settings, S_ANGLE_L);
	f->angle_r = obs_data_get_double(settings, S_ANGLE_R);

	f->beam_length = (float)obs_data_get_double(settings, S_LENGTH);
	f->beam_width = (float)obs_data_get_double(settings, S_WIDTH);
	f->glow = (float)obs_data_get_double(settings, S_GLOW);
	f->flicker_amount = (float)obs_data_get_double(settings, S_FLICKER);
	f->flicker_speed = (float)obs_data_get_double(settings, S_FLICKER_SPEED);

	vec4_from_rgba(&f->color, (uint32_t)obs_data_get_int(settings, S_COLOR));

	f->track = obs_data_get_bool(settings, S_TRACK) && f->tracker != NULL;
	f->smoothing = clampf((float)obs_data_get_double(settings, S_SMOOTH), 0.0f, 1.0f);
	f->follow_roll = obs_data_get_bool(settings, S_FOLLOW_ROLL);
	f->scale_face = obs_data_get_bool(settings, S_SCALE_FACE);
	f->min_conf = clampf((float)obs_data_get_double(settings, S_MIN_CONF), 0.05f, 0.99f);

	int side = (int)obs_data_get_int(settings, S_DETECT_SIZE);
	if (side < 160)
		side = 160;
	if (side > 1280)
		side = 1280;
	f->detect_side = (uint32_t)side;

	f->bolts_on = obs_data_get_bool(settings, S_BOLTS);
	f->bolt_min = clampf((float)obs_data_get_double(settings, S_BOLT_MIN), 0.5f, 120.0f);
	f->bolt_max = clampf((float)obs_data_get_double(settings, S_BOLT_MAX), 0.5f, 120.0f);
	if (f->bolt_max < f->bolt_min)
		f->bolt_max = f->bolt_min;
	f->bolt_count = (int)obs_data_get_int(settings, S_BOLT_COUNT);
	if (f->bolt_count < 1)
		f->bolt_count = 1;
	if (f->bolt_count > MAX_BOLTS)
		f->bolt_count = MAX_BOLTS;
	f->bolt_power = clampf((float)obs_data_get_double(settings, S_BOLT_POWER), 0.0f, 2.0f);
	f->bolt_width = clampf((float)obs_data_get_double(settings, S_BOLT_WIDTH), 0.001f, 0.03f);
	f->bolt_reach = clampf((float)obs_data_get_double(settings, S_BOLT_REACH), 0.2f, 1.0f);
	f->bolt_spread = clampf((float)obs_data_get_double(settings, S_BOLT_SPREAD), 0.0f, 1.0f);
	f->flash_amt = clampf((float)obs_data_get_double(settings, S_FLASH), 0.0f, 1.0f);
	f->shake_amt = clampf((float)obs_data_get_double(settings, S_SHAKE), 0.0f, 1.0f);
	vec4_from_rgba(&f->bolt_color, (uint32_t)obs_data_get_int(settings, S_BOLT_COLOR));
}

static void *laser_eyes_create(obs_data_t *settings, obs_source_t *source)
{
	struct laser_eyes *f = bzalloc(sizeof(struct laser_eyes));
	f->source = source;
	f->flicker = 1.0f;
	f->since_seen = 1000.0f;
	f->rng = 2463534242u ^ (uint32_t)(uintptr_t)source;
	if (!f->rng)
		f->rng = 2463534242u;

	char *path = obs_module_file("laser_eyes.effect");
	if (!path) {
		blog(LOG_ERROR, "[laser-eyes] laser_eyes.effect not found (broken installation: data folder is missing)");
		bfree(f);
		return NULL;
	}

	obs_enter_graphics();
	f->effect = gs_effect_create_from_file(path, NULL);
	obs_leave_graphics();
	bfree(path);

	if (!f->effect) {
		blog(LOG_ERROR, "[laser-eyes] could not load laser_eyes.effect");
		bfree(f);
		return NULL;
	}

	obs_enter_graphics();
	f->p_eye_l = gs_effect_get_param_by_name(f->effect, "eye_l");
	f->p_eye_r = gs_effect_get_param_by_name(f->effect, "eye_r");
	f->p_dir_l = gs_effect_get_param_by_name(f->effect, "dir_l");
	f->p_dir_r = gs_effect_get_param_by_name(f->effect, "dir_r");
	f->p_aspect = gs_effect_get_param_by_name(f->effect, "aspect");
	f->p_length = gs_effect_get_param_by_name(f->effect, "beam_length");
	f->p_width = gs_effect_get_param_by_name(f->effect, "beam_width");
	f->p_glow = gs_effect_get_param_by_name(f->effect, "glow");
	f->p_color = gs_effect_get_param_by_name(f->effect, "beam_color");
	f->p_flicker = gs_effect_get_param_by_name(f->effect, "flicker");
	f->p_time = gs_effect_get_param_by_name(f->effect, "time");
	f->p_bolt[0] = gs_effect_get_param_by_name(f->effect, "bolt_a");
	f->p_bolt[1] = gs_effect_get_param_by_name(f->effect, "bolt_b");
	f->p_bolt[2] = gs_effect_get_param_by_name(f->effect, "bolt_c");
	f->p_bolt_seed = gs_effect_get_param_by_name(f->effect, "bolt_seed");
	f->p_bolt_count = gs_effect_get_param_by_name(f->effect, "bolt_count");
	f->p_bolt_color = gs_effect_get_param_by_name(f->effect, "bolt_color");
	f->p_bolt_width = gs_effect_get_param_by_name(f->effect, "bolt_width");
	f->p_bolt_energy = gs_effect_get_param_by_name(f->effect, "bolt_energy");
	f->p_flash = gs_effect_get_param_by_name(f->effect, "flash");
	f->p_shake = gs_effect_get_param_by_name(f->effect, "shake");
	obs_leave_graphics();

	f->tracker = le_tracker_create();
	if (!f->tracker)
		blog(LOG_WARNING, "[laser-eyes] could not start the tracking thread, manual mode only");

	laser_eyes_update(f, settings);
	f->next_strike = 1.0f + rand01(f) * 1.5f; /* первая молния почти сразу */
	return f;
}

static void laser_eyes_destroy(void *data)
{
	struct laser_eyes *f = data;

	/* поток трекера останавливаем до освобождения графики и без захвата графического контекста */
	le_tracker_destroy(f->tracker);
	f->tracker = NULL;

	obs_enter_graphics();
	if (f->texrender)
		gs_texrender_destroy(f->texrender);
	if (f->stage)
		gs_stagesurface_destroy(f->stage);
	gs_effect_destroy(f->effect);
	obs_leave_graphics();

	bfree(f->bgr);
	bfree(f);
}

static void tick_tracking(struct laser_eyes *f, float seconds);
static void tick_strike(struct laser_eyes *f, float seconds);

static void laser_eyes_tick(void *data, float seconds)
{
	struct laser_eyes *f0 = data;
	tick_tracking(f0, seconds);
	tick_strike(f0, seconds);
}

static void tick_tracking(struct laser_eyes *f, float seconds)
{
	f->time += seconds;
	if (f->time > 3600.0f)
		f->time -= 3600.0f;

	/* пульсация: быстрая синусоида + лёгкая вторая гармоника для "живости" */
	float w = f->time * f->flicker_speed * 6.2831853f;
	float wave = 0.5f + 0.35f * sinf(w) + 0.15f * sinf(w * 2.7f + 1.3f);
	f->flicker = 1.0f - f->flicker_amount * (1.0f - wave);
	if (f->flicker < 0.0f)
		f->flicker = 0.0f;

	if (f->capture_wait > 0.0f)
		f->capture_wait -= seconds;

	if (!f->track) {
		/* ручной режим: лучи всегда видны, состояние трекинга сбрасываем */
		f->visibility = 1.0f;
		f->face_active = false;
		f->since_seen = 1000.0f;
		return;
	}

	/* забираем новый результат детектора, если он есть */
	struct le_face_result r;
	if (le_tracker_poll(f->tracker, &r) && r.seq != f->last_seq) {
		f->last_seq = r.seq;
		if (r.found) {
			vec2_set(&f->tgt_l, r.eye_l[0], r.eye_l[1]);
			vec2_set(&f->tgt_r, r.eye_r[0], r.eye_r[1]);
			f->tgt_roll = r.roll;
			f->tgt_dist = r.eye_dist;
			if (!f->face_active) {
				/* лицо появилось после паузы — не "подплываем" со старого места */
				f->cur_l = f->tgt_l;
				f->cur_r = f->tgt_r;
				f->cur_roll = f->tgt_roll;
				f->cur_dist = f->tgt_dist;
				f->face_active = true;
			}
			f->since_seen = 0.0f;
		}
	}

	f->since_seen += seconds;
	if (f->face_active && f->since_seen > FACE_HOLD_TIME)
		f->face_active = false;

	if (f->face_active) {
		/* экспоненциальное сглаживание, не зависящее от частоты кадров */
		float tau = 0.005f + f->smoothing * 0.35f;
		float a = 1.0f - expf(-seconds / tau);

		f->cur_l.x += (f->tgt_l.x - f->cur_l.x) * a;
		f->cur_l.y += (f->tgt_l.y - f->cur_l.y) * a;
		f->cur_r.x += (f->tgt_r.x - f->cur_r.x) * a;
		f->cur_r.y += (f->tgt_r.y - f->cur_r.y) * a;
		f->cur_roll += (f->tgt_roll - f->cur_roll) * a;
		f->cur_dist += (f->tgt_dist - f->cur_dist) * a;
	}

	/* плавное появление и затухание лучей */
	float goal = f->face_active ? 1.0f : 0.0f;
	if (f->visibility < goal)
		f->visibility = fminf(goal, f->visibility + seconds * FADE_SPEED);
	else
		f->visibility = fmaxf(goal, f->visibility - seconds * FADE_SPEED);
}

static void tick_strike(struct laser_eyes *f, float seconds)
{
	if (!f->bolts_on) {
		f->striking = false;
		f->strike_energy = 0.0f;
		f->strike_flash = 0.0f;
		vec2_zero(&f->strike_shake);
		return;
	}

	if (!f->striking) {
		f->next_strike -= seconds;
		if (f->force_strike || f->next_strike <= 0.0f)
			start_strike(f);
		f->force_strike = false;
	} else {
		f->strike_t += seconds;
	}

	if (f->striking) {
		float t = f->strike_t;
		float e = strike_energy_at(t);

		f->strike_energy = e * f->bolt_power;
		f->strike_flash = (e > 1.0f ? 1.0f : e) * f->flash_amt * (f->bolt_power > 1.0f ? 1.0f : f->bolt_power);

		/* тряска: затухающие колебания 11 и 15 Гц */
		float mag = f->shake_amt * 0.014f * expf(-t / 0.22f) * (f->bolt_power > 1.0f ? 1.0f : f->bolt_power);
		vec2_set(&f->strike_shake, sinf(t * 70.0f) * mag, sinf(t * 93.0f + 1.0f) * mag);

		if (t > STRIKE_TIME) {
			f->striking = false;
			f->strike_energy = 0.0f;
			f->strike_flash = 0.0f;
			vec2_zero(&f->strike_shake);
			f->next_strike = f->bolt_min + rand01(f) * (f->bolt_max - f->bolt_min);
		}
	}
}

/*
 * Рисует то, что видит фильтр, в маленькую текстуру, считывает её и отдаёт трекеру.
 * Вызывается из video_render, то есть уже в графическом потоке OBS.
 */
static void capture_for_detection(struct laser_eyes *f, obs_source_t *target, obs_source_t *parent, uint32_t cx,
				  uint32_t cy)
{
	if (!le_tracker_ready(f->tracker))
		return;

	uint32_t longest = cx > cy ? cx : cy;
	float scale = (float)f->detect_side / (float)longest;
	if (scale > 1.0f)
		scale = 1.0f;

	uint32_t w = (uint32_t)((float)cx * scale + 0.5f);
	uint32_t h = (uint32_t)((float)cy * scale + 0.5f);
	if (w < DETECT_MIN_SIDE || h < DETECT_MIN_SIDE)
		return;

	if (!f->texrender)
		f->texrender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);

	if (!f->stage || f->stage_w != w || f->stage_h != h) {
		if (f->stage)
			gs_stagesurface_destroy(f->stage);
		f->stage = gs_stagesurface_create(w, h, GS_RGBA);
		f->stage_w = w;
		f->stage_h = h;
	}

	if (!f->texrender || !f->stage)
		return;

	gs_texrender_reset(f->texrender);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

	bool rendered = false;
	if (gs_texrender_begin(f->texrender, w, h)) {
		uint32_t flags = obs_source_get_output_flags(target);
		bool custom_draw = (flags & OBS_SOURCE_CUSTOM_DRAW) != 0;
		bool async = (flags & OBS_SOURCE_ASYNC) != 0;
		struct vec4 clear_color;

		vec4_zero(&clear_color);
		gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
		/* весь источник (cx x cy) масштабируется в маленькую текстуру (w x h) */
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

		if (target == parent && !custom_draw && !async)
			obs_source_default_render(target);
		else
			obs_source_video_render(target);

		gs_texrender_end(f->texrender);
		rendered = true;
	}

	gs_blend_state_pop();

	if (!rendered)
		return;

	gs_stage_texture(f->stage, gs_texrender_get_texture(f->texrender));

	uint8_t *src = NULL;
	uint32_t linesize = 0;
	if (!gs_stagesurface_map(f->stage, &src, &linesize))
		return;

	size_t need = (size_t)w * (size_t)h * 3u;
	if (f->bgr_cap < need) {
		f->bgr = brealloc(f->bgr, need);
		f->bgr_cap = need;
	}

	/* RGBA -> BGR (формат, который ждёт детектор) */
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *s = src + (size_t)y * linesize;
		uint8_t *d = f->bgr + (size_t)y * w * 3u;
		for (uint32_t x = 0; x < w; x++) {
			d[0] = s[2];
			d[1] = s[1];
			d[2] = s[0];
			s += 4;
			d += 3;
		}
	}

	gs_stagesurface_unmap(f->stage);

	if (le_tracker_submit(f->tracker, f->bgr, (int)w, (int)h, f->min_conf))
		f->capture_wait = CAPTURE_INTERVAL;
}

static void laser_eyes_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct laser_eyes *f = data;

	obs_source_t *target = obs_filter_get_target(f->source);
	obs_source_t *parent = obs_filter_get_parent(f->source);
	if (!target || !parent) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	uint32_t cx = obs_source_get_base_width(target);
	uint32_t cy = obs_source_get_base_height(target);

	if (!cx || !cy) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	if (f->track && f->capture_wait <= 0.0f)
		capture_for_detection(f, target, parent, cx, cy);

	/* лица нет и молния не бьёт — просто пропускаем кадр как есть */
	bool strike_visible = f->strike_energy > 0.002f || f->strike_flash > 0.002f;
	if (f->visibility < 0.002f && !strike_visible) {
		obs_source_skip_video_filter(f->source);
		return;
	}

	struct vec2 eye_l = f->eye_l;
	struct vec2 eye_r = f->eye_r;
	double angle_l = f->angle_l;
	double angle_r = f->angle_r;
	float width = f->beam_width;

	if (f->track) {
		eye_l = f->cur_l;
		eye_r = f->cur_r;

		if (f->follow_roll) {
			double roll_deg = (double)f->cur_roll * 180.0 / (double)LE_PI;
			angle_l += roll_deg;
			angle_r += roll_deg;
		}

		if (f->scale_face)
			width *= clampf(f->cur_dist / REF_EYE_DIST, 0.4f, 2.5f);
	}

	/* в момент удара лазеры "заряжаются" от молнии: толще и ярче */
	float surge = f->strike_energy > 1.0f ? 1.0f : f->strike_energy;
	width *= 1.0f + 0.35f * surge;

	struct vec2 dir_l, dir_r;
	set_dir(&dir_l, angle_l);
	set_dir(&dir_r, angle_r);

	if (!obs_source_process_filter_begin(f->source, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING))
		return;

	gs_effect_set_vec2(f->p_eye_l, &eye_l);
	gs_effect_set_vec2(f->p_eye_r, &eye_r);
	gs_effect_set_vec2(f->p_dir_l, &dir_l);
	gs_effect_set_vec2(f->p_dir_r, &dir_r);
	gs_effect_set_float(f->p_aspect, (float)cx / (float)cy);
	gs_effect_set_float(f->p_length, f->beam_length);
	gs_effect_set_float(f->p_width, width);
	gs_effect_set_float(f->p_glow, f->glow);
	gs_effect_set_vec4(f->p_color, &f->color);
	gs_effect_set_float(f->p_flicker, f->flicker * f->visibility * (1.0f + 0.6f * surge));
	gs_effect_set_float(f->p_time, f->time);

	for (int i = 0; i < MAX_BOLTS; i++)
		gs_effect_set_vec4(f->p_bolt[i], &f->bolt_geo[i]);
	gs_effect_set_vec3(f->p_bolt_seed, &f->bolt_seed);
	gs_effect_set_float(f->p_bolt_count, (float)f->strike_bolts);
	gs_effect_set_vec4(f->p_bolt_color, &f->bolt_color);
	gs_effect_set_float(f->p_bolt_width, f->bolt_width);
	gs_effect_set_float(f->p_bolt_energy, f->strike_energy);
	gs_effect_set_float(f->p_flash, f->strike_flash);
	gs_effect_set_vec2(f->p_shake, &f->strike_shake);

	/* лучи уже подмешаны к кадру прямо в шейдере */
	obs_source_process_filter_end(f->source, f->effect, 0, 0);
}

static void set_prop_visible(obs_properties_t *props, const char *name, bool visible)
{
	obs_property_t *p = obs_properties_get(props, name);
	if (p)
		obs_property_set_visible(p, visible);
}

/* в режиме трекинга ручные ползунки глаз не нужны, и наоборот */
static void apply_visibility(obs_properties_t *props, obs_data_t *settings)
{
	bool track = obs_data_get_bool(settings, S_TRACK);

	set_prop_visible(props, S_EYE_L_X, !track);
	set_prop_visible(props, S_EYE_L_Y, !track);
	set_prop_visible(props, S_EYE_R_X, !track);
	set_prop_visible(props, S_EYE_R_Y, !track);

	set_prop_visible(props, S_SMOOTH, track);
	set_prop_visible(props, S_FOLLOW_ROLL, track);
	set_prop_visible(props, S_SCALE_FACE, track);
	set_prop_visible(props, S_MIN_CONF, track);
	set_prop_visible(props, S_DETECT_SIZE, track);
}

static bool track_modified(obs_properties_t *props, obs_property_t *property, obs_data_t *settings)
{
	UNUSED_PARAMETER(property);
	apply_visibility(props, settings);
	return true;
}

static bool strike_now_clicked(obs_properties_t *props, obs_property_t *property, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(property);
	struct laser_eyes *f = data;
	if (f)
		f->force_strike = true;
	return false;
}

static obs_properties_t *laser_eyes_properties(void *data)
{
	struct laser_eyes *f = data;
	obs_properties_t *p = obs_properties_create();

	obs_property_t *track = obs_properties_add_bool(p, S_TRACK, T_("LaserEyes.Track"));
	obs_property_set_modified_callback(track, track_modified);

	obs_properties_add_float_slider(p, S_SMOOTH, T_("LaserEyes.Smoothing"), 0.0, 1.0, 0.01);
	obs_properties_add_bool(p, S_FOLLOW_ROLL, T_("LaserEyes.FollowRoll"));
	obs_properties_add_bool(p, S_SCALE_FACE, T_("LaserEyes.ScaleFace"));
	obs_properties_add_float_slider(p, S_MIN_CONF, T_("LaserEyes.MinConf"), 0.1, 0.95, 0.01);

	obs_property_t *ds = obs_properties_add_list(p, S_DETECT_SIZE, T_("LaserEyes.DetectSize"),
						     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(ds, T_("LaserEyes.DetectSize.Fast"), 320);
	obs_property_list_add_int(ds, T_("LaserEyes.DetectSize.Balanced"), 480);
	obs_property_list_add_int(ds, T_("LaserEyes.DetectSize.Precise"), 640);

	obs_properties_add_float_slider(p, S_EYE_L_X, T_("LaserEyes.EyeLX"), 0.0, 1.0, 0.001);
	obs_properties_add_float_slider(p, S_EYE_L_Y, T_("LaserEyes.EyeLY"), 0.0, 1.0, 0.001);
	obs_properties_add_float_slider(p, S_EYE_R_X, T_("LaserEyes.EyeRX"), 0.0, 1.0, 0.001);
	obs_properties_add_float_slider(p, S_EYE_R_Y, T_("LaserEyes.EyeRY"), 0.0, 1.0, 0.001);

	obs_properties_add_float_slider(p, S_ANGLE_L, T_("LaserEyes.AngleL"), -180.0, 180.0, 0.5);
	obs_properties_add_float_slider(p, S_ANGLE_R, T_("LaserEyes.AngleR"), -180.0, 180.0, 0.5);

	obs_properties_add_float_slider(p, S_LENGTH, T_("LaserEyes.Length"), 0.1, 3.0, 0.01);
	obs_properties_add_float_slider(p, S_WIDTH, T_("LaserEyes.Width"), 0.002, 0.05, 0.001);
	obs_properties_add_float_slider(p, S_GLOW, T_("LaserEyes.Glow"), 0.0, 3.0, 0.01);

	obs_properties_add_color(p, S_COLOR, T_("LaserEyes.Color"));

	obs_properties_add_float_slider(p, S_FLICKER, T_("LaserEyes.Flicker"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(p, S_FLICKER_SPEED, T_("LaserEyes.FlickerSpeed"), 0.1, 30.0, 0.1);

	/* --- молнии: сворачиваемый блок с галочкой в заголовке --- */
	obs_properties_t *b = obs_properties_create();
	obs_properties_add_button(b, S_BOLT_NOW, T_("LaserEyes.Bolts.Now"), strike_now_clicked);
	obs_properties_add_float_slider(b, S_BOLT_MIN, T_("LaserEyes.Bolts.Min"), 0.5, 60.0, 0.5);
	obs_properties_add_float_slider(b, S_BOLT_MAX, T_("LaserEyes.Bolts.Max"), 0.5, 120.0, 0.5);
	obs_properties_add_int_slider(b, S_BOLT_COUNT, T_("LaserEyes.Bolts.Count"), 1, MAX_BOLTS, 1);
	obs_properties_add_float_slider(b, S_BOLT_POWER, T_("LaserEyes.Bolts.Power"), 0.1, 2.0, 0.05);
	obs_properties_add_float_slider(b, S_BOLT_WIDTH, T_("LaserEyes.Bolts.Width"), 0.001, 0.02, 0.0005);
	obs_properties_add_float_slider(b, S_BOLT_REACH, T_("LaserEyes.Bolts.Reach"), 0.2, 1.0, 0.01);
	obs_properties_add_float_slider(b, S_BOLT_SPREAD, T_("LaserEyes.Bolts.Spread"), 0.0, 1.0, 0.01);
	obs_properties_add_color(b, S_BOLT_COLOR, T_("LaserEyes.Bolts.Color"));
	obs_properties_add_float_slider(b, S_FLASH, T_("LaserEyes.Bolts.Flash"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(b, S_SHAKE, T_("LaserEyes.Bolts.Shake"), 0.0, 1.0, 0.01);
	obs_properties_add_group(p, S_BOLTS, T_("LaserEyes.Bolts"), OBS_GROUP_CHECKABLE, b);

	/* data == NULL, если OBS просто запрашивает список свойств типа источника */
	if (f) {
		obs_data_t *settings = obs_source_get_settings(f->source);
		apply_visibility(p, settings);
		obs_data_release(settings);
	}

	return p;
}

static void laser_eyes_defaults(obs_data_t *s)
{
	obs_data_set_default_bool(s, S_TRACK, true);
	obs_data_set_default_double(s, S_SMOOTH, 0.35);
	obs_data_set_default_bool(s, S_FOLLOW_ROLL, true);
	obs_data_set_default_bool(s, S_SCALE_FACE, true);
	obs_data_set_default_double(s, S_MIN_CONF, 0.5);
	obs_data_set_default_int(s, S_DETECT_SIZE, 320);

	obs_data_set_default_double(s, S_EYE_L_X, 0.43);
	obs_data_set_default_double(s, S_EYE_L_Y, 0.40);
	obs_data_set_default_double(s, S_EYE_R_X, 0.57);
	obs_data_set_default_double(s, S_EYE_R_Y, 0.40);
	obs_data_set_default_double(s, S_ANGLE_L, 96.0);
	obs_data_set_default_double(s, S_ANGLE_R, 84.0);
	obs_data_set_default_double(s, S_LENGTH, 1.5);
	obs_data_set_default_double(s, S_WIDTH, 0.012);
	obs_data_set_default_double(s, S_GLOW, 1.2);
	/* раскалённый золотисто-белый, как на референсе. OBS хранит цвет как 0xAABBGGRR:
	 * 0xFF59D1FF = R:FF G:D1 B:59 */
	obs_data_set_default_int(s, S_COLOR, 0xFF59D1FF);
	obs_data_set_default_double(s, S_FLICKER, 0.2);
	obs_data_set_default_double(s, S_FLICKER_SPEED, 9.0);

	obs_data_set_default_bool(s, S_BOLTS, true);
	obs_data_set_default_double(s, S_BOLT_MIN, 3.0);
	obs_data_set_default_double(s, S_BOLT_MAX, 8.0);
	obs_data_set_default_int(s, S_BOLT_COUNT, 2);
	obs_data_set_default_double(s, S_BOLT_POWER, 1.0);
	obs_data_set_default_double(s, S_BOLT_WIDTH, 0.0045);
	obs_data_set_default_double(s, S_BOLT_REACH, 0.75);
	obs_data_set_default_double(s, S_BOLT_SPREAD, 0.5);
	/* холодный электрический голубой: 0xFFFFBF9E = R:9E G:BF B:FF */
	obs_data_set_default_int(s, S_BOLT_COLOR, 0xFFFFBF9E);
	obs_data_set_default_double(s, S_FLASH, 0.6);
	obs_data_set_default_double(s, S_SHAKE, 0.5);
}

struct obs_source_info laser_eyes_filter = {
	.id = "laser_eyes_filter",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = laser_eyes_name,
	.create = laser_eyes_create,
	.destroy = laser_eyes_destroy,
	.update = laser_eyes_update,
	.get_defaults = laser_eyes_defaults,
	.get_properties = laser_eyes_properties,
	.video_tick = laser_eyes_tick,
	.video_render = laser_eyes_render,
};
