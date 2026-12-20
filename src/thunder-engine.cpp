#include "thunder-engine.h"

#include <obs-module.h>
#include <util/platform.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>

#define SR 48000
#define CHUNK 480 /* 10 мс */
#define MAX_VOICES 6
#define QUEUE_SIZE 16
#define MAX_BUMPS 8
#define LE_TAU 6.28318530718f

/* ---------------------------------------------------------------- очередь ударов (общая для всех источников) */

namespace {

struct strike_event {
	float power;
};

std::mutex g_mutex;
strike_event g_ring[QUEUE_SIZE];
uint64_t g_seq = 0; /* номер последнего удара */

uint64_t current_seq()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	return g_seq;
}

} // namespace

void le_thunder_notify(float power)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	g_seq++;
	g_ring[g_seq % QUEUE_SIZE].power = power;
}

/* ---------------------------------------------------------------- синтез одного раската */

static inline float rnd01(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return (float)(x >> 8) * (1.0f / 16777216.0f);
}

static inline float rnd_signed(uint32_t *s)
{
	return rnd01(s) * 2.0f - 1.0f;
}

struct voice {
	bool active;
	float t;     /* секунды от удара; до нуля голос ждёт задержку */
	float len;   /* длина раската */
	float power; /* громкость */

	uint32_t rng, rng_l, rng_r;

	float hp_lp;       /* фильтр для "треска" */
	float click;       /* потрескивание */
	float thump_phase; /* низкий удар */

	float brown_l, brown_r; /* коричневый шум — основа рокота */
	float lp1_l, lp2_l, lp1_r, lp2_r;

	int nb; /* "волны" рокота: время, сила, затухание */
	float bt[MAX_BUMPS];
	float ba[MAX_BUMPS];
	float btau[MAX_BUMPS];
};

static void voice_start(struct voice *v, float power, float len, float delay, uint32_t seed)
{
	memset(v, 0, sizeof(*v));
	v->active = true;
	v->t = -delay;
	v->len = len;
	v->power = power;

	v->rng = seed | 1u;
	v->rng_l = (seed * 2654435761u) | 1u;
	v->rng_r = (seed * 40503u + 12345u) | 1u;

	/* первый мощный раскат, дальше затухающие "перекаты" в случайные моменты */
	v->nb = MAX_BUMPS;
	v->bt[0] = 0.0f;
	v->ba[0] = 1.0f;
	v->btau[0] = len * 0.16f;

	for (int b = 1; b < MAX_BUMPS - 1; b++) {
		float at = 0.15f + rnd01(&v->rng) * len * 0.6f;
		float k = 1.0f - at / (len + 0.01f);
		v->bt[b] = at;
		v->ba[b] = (0.25f + 0.5f * rnd01(&v->rng)) * k;
		v->btau[b] = 0.2f + 0.5f * rnd01(&v->rng);
	}

	/* длинный низкий "хвост" */
	v->bt[MAX_BUMPS - 1] = 0.2f;
	v->ba[MAX_BUMPS - 1] = 0.55f;
	v->btau[MAX_BUMPS - 1] = len * 0.35f;
}

/* Добавляет n сэмплов голоса в L и R. */
static void voice_render(struct voice *v, float *L, float *R, int n)
{
	const float dt = 1.0f / (float)SR;

	for (int i = 0; i < n; i++) {
		float t = v->t;
		v->t += dt;

		if (t < 0.0f)
			continue;

		if (t > v->len + 1.0f) {
			v->active = false;
			break;
		}

		/* --- резкий треск: высокочастотный шум с быстрым спадом, плюс слабое эхо --- */
		float white = rnd_signed(&v->rng);
		v->hp_lp += (white - v->hp_lp) * 0.12f;
		float hp = white - v->hp_lp;

		float attack = t < 0.0008f ? t / 0.0008f : 1.0f;
		float cenv = expf(-t / 0.020f);
		if (t > 0.085f)
			cenv += 0.45f * expf(-(t - 0.085f) / 0.05f);
		float crack = hp * cenv * attack * 1.3f;

		/* --- низкий удар с падающей частотой --- */
		float freq = 38.0f + 70.0f * expf(-t / 0.06f);
		v->thump_phase += LE_TAU * freq * dt;
		if (v->thump_phase > LE_TAU)
			v->thump_phase -= LE_TAU;
		float thump = sinf(v->thump_phase) * expf(-t / 0.22f) * 0.9f * attack;

		/* --- электрическое потрескивание: редкие короткие щелчки --- */
		float pc = 0.0025f * expf(-t / (v->len * 0.22f));
		if (rnd01(&v->rng) < pc)
			v->click += rnd_signed(&v->rng) * 0.9f;
		float click = v->click;
		v->click *= 0.55f;

		/* --- рокот: коричневый шум через два фильтра низких частот, огибающая из "волн" --- */
		float env = 0.0f;
		for (int b = 0; b < v->nb; b++) {
			float db = t - v->bt[b];
			if (db > 0.0f)
				env += v->ba[b] * (1.0f - expf(-db / 0.05f)) * expf(-db / v->btau[b]);
		}

		/* вначале рокот "ярче", потом темнеет */
		float fc = 80.0f + 240.0f * expf(-t / (v->len * 0.25f));
		float a = 1.0f - expf(-LE_TAU * fc / (float)SR);

		v->brown_l = v->brown_l * 0.995f + rnd_signed(&v->rng_l) * 0.12f;
		v->brown_r = v->brown_r * 0.995f + rnd_signed(&v->rng_r) * 0.12f;
		v->lp1_l += (v->brown_l - v->lp1_l) * a;
		v->lp2_l += (v->lp1_l - v->lp2_l) * a;
		v->lp1_r += (v->brown_r - v->lp1_r) * a;
		v->lp2_r += (v->lp1_r - v->lp2_r) * a;

		const float rumble_gain = 1.5f;
		float rum_l = v->lp2_l * env * rumble_gain;
		float rum_r = v->lp2_r * env * rumble_gain;

		float mono = crack * 0.9f + thump * 0.8f + click * 0.3f;

		L[i] += (mono + rum_l) * v->power;
		R[i] += (mono + rum_r) * v->power;
	}
}

/* ---------------------------------------------------------------- движок: поток, голоса, вывод в OBS */

struct le_thunder_engine {
	obs_source_t *source = nullptr;
	std::thread thread;
	std::atomic<bool> stop{false};

	std::atomic<float> volume{1.0f};
	std::atomic<float> delay{0.08f};
	std::atomic<float> length{4.0f};

	voice voices[MAX_VOICES];
	uint64_t last_seq = 0;
	uint32_t seed = 1;

	void start_voice(float power);
	void poll_events();
	void run();
};

void le_thunder_engine::start_voice(float power)
{
	int slot = -1;
	float oldest = 1.0e9f;

	for (int i = 0; i < MAX_VOICES; i++) {
		if (!voices[i].active) {
			slot = i;
			break;
		}
		/* нет свободных — вытесняем самый старый голос */
		if (voices[i].t < oldest) {
			oldest = voices[i].t;
			slot = i;
		}
	}
	if (slot < 0)
		return;

	seed = seed * 1664525u + 1013904223u;
	voice_start(&voices[slot], power, length.load(), delay.load(), seed ^ (uint32_t)(os_gettime_ns() >> 10));
}

void le_thunder_engine::poll_events()
{
	for (;;) {
		float power = 0.0f;
		{
			std::lock_guard<std::mutex> lock(g_mutex);

			/* если отстали больше, чем размер очереди — пропускаем старые удары */
			if (g_seq > last_seq + QUEUE_SIZE - 1)
				last_seq = g_seq - (QUEUE_SIZE - 1);

			if (last_seq >= g_seq)
				return;

			last_seq++;
			power = g_ring[last_seq % QUEUE_SIZE].power;
		}
		start_voice(power);
	}
}

void le_thunder_engine::run()
{
	float L[CHUNK];
	float R[CHUNK];
	uint64_t ts = os_gettime_ns();
	const uint64_t chunk_ns = (uint64_t)CHUNK * 1000000000ULL / (uint64_t)SR;

	while (!stop.load()) {
		poll_events();

		std::memset(L, 0, sizeof(L));
		std::memset(R, 0, sizeof(R));

		for (int i = 0; i < MAX_VOICES; i++)
			if (voices[i].active)
				voice_render(&voices[i], L, R, CHUNK);

		const float vol = volume.load();
		for (int i = 0; i < CHUNK; i++) {
			/* мягкое ограничение: громкие удары не хрипят */
			L[i] = std::tanh(L[i] * vol);
			R[i] = std::tanh(R[i] * vol);
		}

		struct obs_source_audio audio;
		std::memset(&audio, 0, sizeof(audio));
		audio.data[0] = (const uint8_t *)L;
		audio.data[1] = (const uint8_t *)R;
		audio.frames = CHUNK;
		audio.speakers = SPEAKERS_STEREO;
		audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
		audio.samples_per_sec = SR;
		audio.timestamp = ts;
		obs_source_output_audio(source, &audio);

		ts += chunk_ns;

		/* если поток сильно отстал (компьютер "задумался"), не догоняем, а начинаем заново */
		uint64_t now = os_gettime_ns();
		if (now > ts + 200000000ULL)
			ts = now;

		os_sleepto_ns(ts);
	}
}

le_thunder_engine_t *le_thunder_engine_create(obs_source_t *source)
{
	le_thunder_engine_t *e = new (std::nothrow) le_thunder_engine();
	if (!e)
		return nullptr;

	e->source = source;
	e->seed = (uint32_t)(os_gettime_ns() & 0xFFFFFFFFu) | 1u;
	e->last_seq = current_seq(); /* старые удары не проигрываем */

	try {
		e->thread = std::thread([e]() { e->run(); });
	} catch (...) {
		delete e;
		return nullptr;
	}
	return e;
}

void le_thunder_engine_destroy(le_thunder_engine_t *e)
{
	if (!e)
		return;
	e->stop.store(true);
	if (e->thread.joinable())
		e->thread.join();
	delete e;
}

void le_thunder_engine_set(le_thunder_engine_t *e, float volume, float delay, float length)
{
	if (!e)
		return;
	e->volume.store(volume < 0.0f ? 0.0f : (volume > 3.0f ? 3.0f : volume));
	e->delay.store(delay < 0.0f ? 0.0f : (delay > 3.0f ? 3.0f : delay));
	e->length.store(length < 1.0f ? 1.0f : (length > 10.0f ? 10.0f : length));
}
