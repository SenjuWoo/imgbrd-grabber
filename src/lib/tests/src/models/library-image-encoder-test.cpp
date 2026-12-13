#include <QBuffer>
#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include "models/library-image-encoder.h"
#include "models/library-store.h"
#include "catch.h"

namespace
{
	QByteArray encodedFixture(const QImage &image)
	{
		QByteArray bytes;
		QBuffer buffer(&bytes);
		REQUIRE(buffer.open(QIODevice::WriteOnly));
		REQUIRE(image.save(&buffer, "PNG"));
		return bytes;
	}

	QString runtimeName()
	{
		#if defined(Q_OS_WIN)
			return QStringLiteral("onnxruntime.dll");
		#elif defined(Q_OS_MACOS)
			return QStringLiteral("libonnxruntime.dylib");
		#else
			return QStringLiteral("libonnxruntime.so");
		#endif
	}

	double cosineSimilarity(const QVector<float> &a, const QVector<float> &b)
	{
		double dot = 0;
		for (int i = 0; i < std::min(a.size(), b.size()); ++i) {
			dot += double(a[i]) * b[i];
		}
		return dot;
	}
}

TEST_CASE("Local image encoder preprocesses SigLIP 2 224x224 bilinear pixels and preserves RGB on transparent input", "[library][ai][encoder]")
{
	QImage image(17, 30, QImage::Format_RGBA8888);
	image.fill(QColor(45, 86, 120, 0));
	QString error;
	const auto values = LibraryImageEncoder::preprocess(encodedFixture(image), &error);
	REQUIRE(error.isEmpty());
	REQUIRE(values.size() == 3 * 224 * 224);
	REQUIRE(values[0] == Catch::Approx((float(45.0 / 255.0) - 0.5f) / 0.5f));
	REQUIRE(values[224 * 224] == Catch::Approx((float(86.0 / 255.0) - 0.5f) / 0.5f));
	REQUIRE(values[2 * 224 * 224] == Catch::Approx((float(120.0 / 255.0) - 0.5f) / 0.5f));
	REQUIRE(values.front() == Catch::Approx(values[224 * 224 - 1]));

	// Direct QImage overload matches encoded thumbnail preprocessing.
	const auto direct = LibraryImageEncoder::preprocess(image, &error);
	REQUIRE(error.isEmpty());
	REQUIRE(direct == values);

	// Rectangular image is resized cleanly to 224x224 without center-cropping out edge quadrants.
	QImage split(400, 200, QImage::Format_RGB888);
	for (int y = 0; y < split.height(); ++y) {
		for (int x = 0; x < split.width(); ++x) {
			split.setPixelColor(x, y, x < 200 ? QColor(240, 20, 20) : QColor(20, 20, 240));
		}
	}
	const auto splitValues = LibraryImageEncoder::preprocess(split, &error);
	REQUIRE(error.isEmpty());
	REQUIRE(splitValues.size() == 3 * 224 * 224);
	// Left edge pixel retains red (x=0), right edge pixel retains blue (x=223).
	REQUIRE(splitValues[0] > 0.7f);
	REQUIRE(splitValues[2 * 224 * 224] < -0.7f);
	REQUIRE(splitValues[223] < -0.7f);
	REQUIRE(splitValues[2 * 224 * 224 + 223] > 0.7f);

	for (const auto &invalid : {QByteArray(), QByteArray("not an image"), QByteArray(16 * 1024 * 1024 + 1, 'x')}) {
		REQUIRE(LibraryImageEncoder::preprocess(invalid, &error).isEmpty());
		REQUIRE(!error.isEmpty());
	}
	QImage oversized(8193, 1, QImage::Format_RGB888);
	oversized.fill(Qt::red);
	REQUIRE(LibraryImageEncoder::preprocess(encodedFixture(oversized), &error).isEmpty());
	REQUIRE(error.contains("dimensions"));
	QByteArray truncated = encodedFixture(image);
	truncated.truncate(40);
	REQUIRE(LibraryImageEncoder::preprocess(truncated, &error).isEmpty());
	REQUIRE(!error.isEmpty());
}

TEST_CASE("Local image encoder reports missing runtime and verifies model bytes before loading", "[library][ai][encoder]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	LibraryImageEncoder encoder(directory.path());
	QString error;
	REQUIRE(!encoder.open(directory.filePath("missing.onnx"), &error));
	REQUIRE(error.contains("runtime"));
	REQUIRE(encoder.encode(QByteArray("invalid"), &error).isEmpty());
	REQUIRE(error.contains("not open"));
	QFile runtime(directory.filePath(runtimeName()));
	REQUIRE(runtime.open(QIODevice::WriteOnly));
	REQUIRE(runtime.write("not a runtime") == 13);
	runtime.close();
	const QString path = LibraryImageEncoder::modelPath(directory.path());
	REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()));
	REQUIRE(!encoder.open(path, &error));
	REQUIRE(error.contains("opened"));
	QFile model(path);
	REQUIRE(model.open(QIODevice::WriteOnly));
	REQUIRE(model.write("not a model") == 11);
	model.close();
	REQUIRE(!encoder.open(path, &error));
	REQUIRE(error.contains("size"));
	REQUIRE(model.open(QIODevice::WriteOnly));
	REQUIRE(model.resize(LibraryImageEncoder::modelSize()));
	model.close();
	REQUIRE(!encoder.open(path, &error));
	REQUIRE(error.contains("checksum"));
	REQUIRE(LibraryImageEncoder::embeddingSize() == 768);
	REQUIRE(LibraryImageEncoder::modelUrl().contains("dedd1e35000301332db9d8d769b3c0f9d5af72ad"));
	REQUIRE(LibraryImageEncoder::modelSha256().size() == 64);
	REQUIRE(LibraryImageEncoder::modelId() == "siglip2-base-patch16-224-uint8-v1");
}

// Opt-in benchmark on a read-only copy of real thumbnails comparing DirectML vs CPU and uint8 vs fp16.
TEST_CASE("SigLIP 2 DirectML vs CPU benchmark", "[.][ai-bench]")
{
	const QString dbPath = qEnvironmentVariable("GRABBER_AI_BENCH_DB");
	const QString u8Path = qEnvironmentVariable("GRABBER_AI_BENCH_U8");
	const QString fp16Path = qEnvironmentVariable("GRABBER_AI_BENCH_FP16");
	const QString runtimeDir = qEnvironmentVariable("GRABBER_AI_BENCH_RUNTIME");
	if (dbPath.isEmpty() || u8Path.isEmpty()) {
		return;
	}
	QTemporaryDir tmp;
	REQUIRE(tmp.isValid());
	const QString dbCopy = tmp.filePath("library.sqlite");
	REQUIRE(QFile::copy(dbPath, dbCopy));
	LibraryStore store(dbCopy);
	REQUIRE(store.isReady());
	const auto allThumbs = store.thumbnails();
	QList<QByteArray> sample;
	for (const auto &pair : allThumbs) {
		if (!pair.second.isEmpty()) {
			sample.append(pair.second);
			if (sample.size() >= 64) {
				break;
			}
		}
	}
	REQUIRE(sample.size() >= 16);

	auto benchModel = [&](const QString &device, const QString &label, const QString &path, qint64 sz, const QString &sha) -> QList<QVector<float>> {
		qputenv("GRABBER_AI_DEVICE", device.toUtf8());
		LibraryImageEncoder enc(runtimeDir);
		QString err;
		QElapsedTimer openTimer;
		openTimer.start();
		if (!enc.openVerified(path, sz, sha, &err)) {
			WARN(label.toStdString() << " OPEN FAILED: " << err.toStdString());
			return {};
		}
		const qint64 openMs = openTimer.elapsed();
		// Warmup 1 batch
		Q_UNUSED(enc.encodeBatch(sample.mid(0, 4), &err));
		REQUIRE(err.isEmpty());

		QElapsedTimer singleTimer;
		singleTimer.start();
		for (int i = 0; i < 16; ++i) {
			const auto v = enc.encode(sample[i], &err);
			REQUIRE(v.size() == LibraryImageEncoder::embeddingSize());
		}
		const double singleMsPerImg = double(singleTimer.elapsed()) / 16.0;

		QElapsedTimer batchTimer;
		batchTimer.start();
		QList<QVector<float>> allVecs;
		for (int i = 0; i < sample.size(); i += 16) {
			allVecs.append(enc.encodeBatch(sample.mid(i, 16), &err));
			REQUIRE(err.isEmpty());
		}
		const double batchMsPerImg = double(batchTimer.elapsed()) / double(sample.size());
		WARN(label.toStdString()	<< " EP=" << enc.executionProviderDetail().toStdString()
									<< " open=" << openMs << "ms single=" << singleMsPerImg << "ms/img batch16=" << batchMsPerImg << "ms/img (est 737 imgs=" << (batchMsPerImg * 737.0 / 1000.0) << "s)");
		return allVecs;
	};

	const auto u8Cpu = benchModel("cpu", "uint8-CPU", u8Path, 94553333, "5f2b401c1a4fc095702a5d45348e17ad46c4f87064085365b43c6e8eaa5c0070");
	const auto u8Dml = benchModel("dml", "uint8-DML", u8Path, 94553333, "5f2b401c1a4fc095702a5d45348e17ad46c4f87064085365b43c6e8eaa5c0070");
	if (!fp16Path.isEmpty()) {
		const auto fp16Cpu = benchModel("cpu", "fp16-CPU", fp16Path, 186039516, "a1959f7bd3993a607e48839f6d01e25b876fe76afda301b028b78eef68aabd95");
		const auto fp16Dml = benchModel("dml", "fp16-DML", fp16Path, 186039516, "a1959f7bd3993a607e48839f6d01e25b876fe76afda301b028b78eef68aabd95");
		const auto &ref = !fp16Dml.isEmpty() ? fp16Dml : fp16Cpu;
		if (!ref.isEmpty() && !u8Dml.isEmpty()) {
			double simSum = 0;
			for (int i = 0; i < sample.size(); ++i) {
				simSum += cosineSimilarity(u8Dml[i], ref[i]);
			}
			WARN("Mean cosine(uint8, fp16) = " << (simSum / sample.size()));
		}
	}
	qunsetenv("GRABBER_AI_DEVICE");
}
