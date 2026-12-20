#pragma once

/*
 * Движок грома: рабочий поток синтезирует раскаты и отдаёт их в OBS как звук источника.
 * Написан на C++ (std::thread), как и трекер лица, чтобы не зависеть от pthread на Windows.
 */

#include <obs-module.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct le_thunder_engine le_thunder_engine_t;

/* Создаёт движок и запускает поток. NULL, если поток создать не удалось. */
le_thunder_engine_t *le_thunder_engine_create(obs_source_t *source);
void le_thunder_engine_destroy(le_thunder_engine_t *e);

/* volume 0..3, delay (сек) 0..3, length (сек) 1..10 */
void le_thunder_engine_set(le_thunder_engine_t *e, float volume, float delay, float length);

/* Сообщает всем источникам-громам об ударе молнии. power: 0..1.5 */
void le_thunder_notify(float power);

#ifdef __cplusplus
}
#endif
