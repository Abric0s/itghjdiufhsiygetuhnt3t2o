#pragma once

/*
 * Трекер лица и глаз для Laser Eyes.
 *
 * Детектор (libfacedetection / YuNet) работает в отдельном потоке, чтобы не тормозить
 * отрисовку OBS. Видеопоток отдаёт сюда уменьшенный кадр, а потом забирает результат.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct le_face_result {
	bool found;       /* лицо найдено в последнем обработанном кадре */
	float eye_l[2];   /* глаз, который левее в кадре: x, y в долях кадра (0..1, y вниз) */
	float eye_r[2];   /* глаз, который правее в кадре */
	float roll;       /* наклон линии глаз в радианах (>0 = правый глаз ниже левого) */
	float eye_dist;   /* расстояние между глазами в долях высоты кадра */
	uint64_t seq;     /* номер результата; растёт после каждого обработанного кадра */
};

typedef struct le_tracker le_tracker_t;

/* Создаёт трекер и запускает рабочий поток. NULL, если поток создать не удалось. */
le_tracker_t *le_tracker_create(void);

/* Останавливает поток (дожидается конца текущего кадра) и освобождает память. */
void le_tracker_destroy(le_tracker_t *t);

/* true, если трекер свободен и готов принять следующий кадр. */
bool le_tracker_ready(le_tracker_t *t);

/*
 * Передаёт кадр BGR (3 байта на пиксель, строки без отступов, размер w*h*3).
 * min_score: порог уверенности 0..1. Данные копируются. false — трекер занят.
 */
bool le_tracker_submit(le_tracker_t *t, const uint8_t *bgr, int w, int h, float min_score);

/* Копирует последний результат. false — результатов ещё не было. */
bool le_tracker_poll(le_tracker_t *t, struct le_face_result *out);

#ifdef __cplusplus
}
#endif
