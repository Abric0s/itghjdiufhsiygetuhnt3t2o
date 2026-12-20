libfacedetection (YuNet) by Shiqi Yu et al., 3-clause BSD license (см. файл LICENSE рядом).
Источник: https://github.com/ShiqiYu/libfacedetection

Изменения для плагина Laser Eyes:
 1. facedetection_export.h — заглушка (библиотека линкуется статически).
 2. facedetectcnn.cpp — каждый вызов exit(1) заменён на throw std::runtime_error(...),
    чтобы ошибка внутри библиотеки не закрывала OBS целиком (исключение ловится в src/face-tracker.cpp).
 3. Подключён <stdexcept>.
Остальной код не менялся.
