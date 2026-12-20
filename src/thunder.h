#pragma once

/*
 * Гром для Laser Eyes.
 *
 * Видеофильтр не умеет выводить звук, поэтому гром — отдельный аудиоисточник
 * "Laser Eyes: гром". Фильтр в момент удара молнии вызывает le_thunder_notify(),
 * а все источники-громы, добавленные в сцену, синтезируют раскат.
 * Никаких звуковых файлов не нужно: гром генерируется программно.
 */

#include "thunder-engine.h"

#ifdef __cplusplus
extern "C" {
#endif

struct obs_source_info;
extern struct obs_source_info laser_eyes_thunder;

#ifdef __cplusplus
}
#endif
