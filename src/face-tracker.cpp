#include "face-tracker.h"

#include <cmath>
#include <condition_variable>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

#include "facedetectcnn.h"

namespace {

/*
 * У libfacedetection есть глобальное состояние (веса сети, флаг инициализации),
 * поэтому одновременно детектор запускаем только из одного потока.
 * Это важно, если в OBS добавлено несколько фильтров с трекингом.
 */
std::mutex g_detect_mutex;

} // namespace

struct le_tracker {
	std::thread thread;
	std::mutex mutex;
	std::condition_variable cv;

	/* всё ниже защищено mutex */
	bool stop = false;
	bool job_pending = false;
	bool busy = false;
	std::vector<uint8_t> job_bgr;
	int job_w = 0;
	int job_h = 0;
	float job_min_score = 0.5f;
	le_face_result result{};
	uint64_t seq = 0;

	void run();
};

/* Ищет самое крупное правдоподобное лицо. true — нашли. */
static bool detect_face(std::vector<unsigned char> &out_buf, const uint8_t *bgr, int w, int h, float min_score,
			le_face_result &out)
{
	int *res = nullptr;

	try {
		std::lock_guard<std::mutex> lock(g_detect_mutex);
		res = facedetect_cnn(out_buf.data(), const_cast<unsigned char *>(bgr), w, h, w * 3);
	} catch (...) {
		/* ошибка внутри библиотеки (в т.ч. нехватка памяти) — считаем, что лица нет */
		return false;
	}

	if (!res)
		return false;

	int n = res[0];
	if (n > FACEDETECTION_RESULT_MAX_FACES)
		n = FACEDETECTION_RESULT_MAX_FACES;

	/* формат: после int-счётчика идут записи по FACEDETECTION_RESULT_STRIDE_SHORTS short */
	const short *base = reinterpret_cast<const short *>(res + 1);

	float best_area = 0.0f;
	bool found = false;

	for (int i = 0; i < n; i++) {
		const short *p = base + (size_t)FACEDETECTION_RESULT_STRIDE_SHORTS * (size_t)i;

		/* p[0] — уверенность*100, p[1..4] — рамка x,y,w,h, p[5..14] — 5 точек: два глаза, нос, два угла рта */
		float score = (float)p[0] / 100.0f;
		if (score < min_score)
			continue;

		float bw = (float)p[3];
		float bh = (float)p[4];
		if (bw < 8.0f || bh < 8.0f)
			continue;

		float ax = (float)p[5], ay = (float)p[6];
		float bx = (float)p[7], by = (float)p[8];
		float ny = (float)p[10];

		/* какой из двух глаз левый в кадре — определяем по x, порядок точек в модели не важен */
		if (ax > bx) {
			std::swap(ax, bx);
			std::swap(ay, by);
		}

		float dx = bx - ax;
		float dy = by - ay;
		float dist = std::sqrt(dx * dx + dy * dy);

		/* отсекаем явный мусор: глаза слишком близко/далеко или нос выше глаз */
		if (dist < 0.15f * bw || dist > 0.95f * bw)
			continue;
		if (ny <= (ay + by) * 0.5f)
			continue;

		float area = bw * bh;
		if (area <= best_area)
			continue;
		best_area = area;
		found = true;

		out.eye_l[0] = ax / (float)w;
		out.eye_l[1] = ay / (float)h;
		out.eye_r[0] = bx / (float)w;
		out.eye_r[1] = by / (float)h;
		out.roll = std::atan2(dy, dx);
		out.eye_dist = dist / (float)h;
	}

	out.found = found;
	return found;
}

void le_tracker::run()
{
	std::vector<uint8_t> frame;
	std::vector<unsigned char> out_buf;

	try {
		out_buf.resize(FACEDETECTION_RESULT_BUFFER_SIZE);
	} catch (...) {
		return;
	}

	for (;;) {
		int w, h;
		float min_score;

		{
			std::unique_lock<std::mutex> lock(mutex);
			cv.wait(lock, [this] { return stop || job_pending; });
			if (stop)
				return;
			frame.swap(job_bgr);
			w = job_w;
			h = job_h;
			min_score = job_min_score;
			job_pending = false;
			busy = true;
		}

		le_face_result r{};
		detect_face(out_buf, frame.data(), w, h, min_score, r);

		{
			std::lock_guard<std::mutex> lock(mutex);
			r.seq = ++seq;
			result = r;
			busy = false;
		}
	}
}

extern "C" {

le_tracker_t *le_tracker_create(void)
{
	le_tracker_t *t = nullptr;

	try {
		t = new le_tracker();
		t->thread = std::thread([t] { t->run(); });
	} catch (...) {
		delete t;
		return nullptr;
	}

	return t;
}

void le_tracker_destroy(le_tracker_t *t)
{
	if (!t)
		return;

	{
		std::lock_guard<std::mutex> lock(t->mutex);
		t->stop = true;
	}
	t->cv.notify_all();

	if (t->thread.joinable())
		t->thread.join();

	delete t;
}

bool le_tracker_ready(le_tracker_t *t)
{
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->mutex);
	return !t->busy && !t->job_pending;
}

bool le_tracker_submit(le_tracker_t *t, const uint8_t *bgr, int w, int h, float min_score)
{
	if (!t || !bgr || w <= 0 || h <= 0)
		return false;

	const size_t bytes = (size_t)w * (size_t)h * 3u;

	try {
		std::lock_guard<std::mutex> lock(t->mutex);
		if (t->busy || t->job_pending || t->stop)
			return false;
		t->job_bgr.assign(bgr, bgr + bytes);
		t->job_w = w;
		t->job_h = h;
		t->job_min_score = min_score;
		t->job_pending = true;
	} catch (...) {
		return false;
	}

	t->cv.notify_one();
	return true;
}

bool le_tracker_poll(le_tracker_t *t, struct le_face_result *out)
{
	if (!t || !out)
		return false;
	std::lock_guard<std::mutex> lock(t->mutex);
	*out = t->result;
	return t->seq != 0;
}

} /* extern "C" */
