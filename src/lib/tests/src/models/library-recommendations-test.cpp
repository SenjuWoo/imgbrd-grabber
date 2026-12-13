#include <QColor>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPixmap>
#include <QScopedPointer>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <cmath>
#include "models/image.h"
#include "models/library-image-encoder.h"
#include "models/library-recommendations.h"
#include "models/library-store.h"
#include "models/profile.h"
#include "models/site.h"
#include "tags/tag.h"
#include "catch.h"
#include "source-helpers.h"

namespace
{
	QString savePicture(Profile *profile, const QString &id, const QColor &color = Qt::green)
	{
		Site *site = profile->getSites().value("danbooru.donmai.us");
		REQUIRE(site != nullptr);
		Image image(site, {{"id", id}, {"file_url", "https://test.invalid/" + id + ".png"}}, profile);
		image.setTags({Tag("forest")});
		QPixmap thumbnail(64, 48);
		thumbnail.fill(color);
		image.setPreviewImage(thumbnail);
		const QString key = profile->library()->saveImage(image);
		REQUIRE_FALSE(key.isEmpty());
		REQUIRE(profile->library()->entry(key).tags().contains("forest"));
		return key;
	}

	QVector<float> vectorFixture()
	{
		QVector<float> vector(LibraryImageEncoder::embeddingSize(), 0.0f);
		vector[0] = 1.0f;
		return vector;
	}

	QByteArray makeBinaryCacheBytes(const LibraryEntry &entry, const QString &modelId, const QString &modelSha, quint32 version, quint32 dim, const QString &thumbnailSha, const QVector<float> &vector, const QString &revision = {})
	{
		QByteArray bytes;
		QDataStream stream(&bytes, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_6_0);
		stream.setByteOrder(QDataStream::LittleEndian);
		stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
		stream.writeRawData("GRBI", 4);
		stream << version << dim << modelId.toUtf8() << modelSha.toUtf8() << quint32(1);
		stream << entry.key.toUtf8() << revision.toUtf8() << thumbnailSha.toUtf8();
		for (float value : vector) {
			stream << value;
		}
		return bytes;
	}

	QByteArray makeValidBinaryCache(const LibraryEntry &entry, const QString &revision = {})
	{
		const QString digest = QString::fromLatin1(QCryptographicHash::hash(entry.thumbnail, QCryptographicHash::Sha256).toHex());
		return makeBinaryCacheBytes(entry, LibraryImageEncoder::modelId(), LibraryImageEncoder::modelSha256(), 2, quint32(LibraryImageEncoder::embeddingSize()), digest, vectorFixture(), revision);
	}

	QHash<QString, QString> readBinaryRevisions(const QByteArray &bytes)
	{
		QDataStream stream(bytes);
		stream.setVersion(QDataStream::Qt_6_0);
		stream.setByteOrder(QDataStream::LittleEndian);
		stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
		char magic[4]{};
		REQUIRE(stream.readRawData(magic, 4) == 4);
		REQUIRE(QByteArray(magic, 4) == "GRBI");
		quint32 version = 0, dim = 0, count = 0;
		QByteArray modelIdBytes, modelShaBytes;
		stream >> version >> dim >> modelIdBytes >> modelShaBytes >> count;
		REQUIRE(version == 2);
		REQUIRE(int(dim) == LibraryImageEncoder::embeddingSize());
		QHash<QString, QString> revisions;
		for (quint32 i = 0; i < count; ++i) {
			QByteArray keyBytes, revBytes, fpBytes;
			stream >> keyBytes >> revBytes >> fpBytes;
			for (quint32 d = 0; d < dim; ++d) {
				float dummy = 0;
				stream >> dummy;
			}
			revisions.insert(QString::fromUtf8(keyBytes), QString::fromUtf8(revBytes));
		}
		REQUIRE(stream.status() == QDataStream::Ok);
		return revisions;
	}

	void writeFile(const QString &path, const QByteArray &bytes)
	{
		REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()));
		QFile file(path);
		REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
		REQUIRE(file.write(bytes) == bytes.size());
	}

	QByteArray fileBytes(const QString &path)
	{
		QFile file(path);
		REQUIRE(file.open(QIODevice::ReadOnly));
		return file.readAll();
	}

	const QDate Day(2026, 10, 5);
}

TEST_CASE("Local AI binary cache accepts only current model provenance and valid thumbnail vectors", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	const QString key = savePicture(profile.data(), "10");
	const auto entry = profile->library()->entry(key);
	const QString digest = QString::fromLatin1(QCryptographicHash::hash(entry.thumbnail, QCryptographicHash::Sha256).toHex());
	QString modelId = LibraryImageEncoder::modelId();
	QString modelSha = LibraryImageEncoder::modelSha256();
	quint32 version = 2;
	quint32 dim = quint32(LibraryImageEncoder::embeddingSize());
	QString thumbSha = digest;
	QString revision;
	QVector<float> vector = vectorFixture();
	int expected = 0;

	SECTION("A current valid binary cache is reused")
	{
		expected = 1;
	}
	SECTION("A different model is rejected")
	{
		modelId = "different-model";
	}
	SECTION("A different model checksum is rejected")
	{
		modelSha = QString(64, '0');
	}
	SECTION("A different cache format version is rejected")
	{
		version = 99;
	}
	SECTION("A different thumbnail digest is rejected")
	{
		thumbSha = QString(64, '0');
	}
	SECTION("A saved revision of the current preview is reused")
	{
		revision = profile->library()->thumbnailRevisions().value(key);
		REQUIRE_FALSE(revision.isEmpty());
		expected = 1;
	}
	SECTION("A stale revision is checked against the current preview")
	{
		revision = "2000-01-01T00:00:00.000Z|1";
		expected = 1;
	}
	SECTION("A stale revision of a different preview is rejected")
	{
		revision = "2000-01-01T00:00:00.000Z|1";
		thumbSha = QString(64, '0');
	}
	SECTION("A short vector is rejected")
	{
		vector.removeLast();
	}
	SECTION("A zero vector is rejected")
	{
		vector[0] = 0.0f;
	}
	SECTION("An unnormalized vector is rejected")
	{
		vector[0] = 2.0f;
	}
	SECTION("NaN in vector is rejected")
	{
		vector[0] = std::numeric_limits<float>::quiet_NaN();
	}

	const QByteArray bytes = makeBinaryCacheBytes(entry, modelId, modelSha, version, dim, thumbSha, vector, revision);
	writeFile(LibraryRecommendations::cachePath(directory.path()), bytes);
	const auto before = fileBytes(LibraryRecommendations::cachePath(directory.path()));
	{
		LibraryRecommendations recommendations(profile.data());
		REQUIRE_FALSE(recommendations.busy());
		REQUIRE(recommendations.indexedCount() == expected);
	}
	REQUIRE(fileBytes(LibraryRecommendations::cachePath(directory.path())) == before);
}

TEST_CASE("Malformed local AI cache is preserved without claiming any indexed pictures", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	savePicture(profile.data(), "11");
	const QByteArray damaged("not a binary index");
	writeFile(LibraryRecommendations::cachePath(directory.path()), damaged);
	{
		LibraryRecommendations recommendations(profile.data());
		REQUIRE(recommendations.indexedCount() == 0);
		REQUIRE_FALSE(recommendations.busy());
	}
	REQUIRE(fileBytes(LibraryRecommendations::cachePath(directory.path())) == damaged);
}

TEST_CASE("Legacy JSON index matching current model is still readable when binary index is absent", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	const QString key = savePicture(profile.data(), "15");
	const auto entry = profile->library()->entry(key);
	const QString digest = QString::fromLatin1(QCryptographicHash::hash(entry.thumbnail, QCryptographicHash::Sha256).toHex());
	QJsonArray vec;
	for (float value : vectorFixture()) {
		vec.append(double(value));
	}
	const QJsonObject root {
		{"version", 1},
		{"model", LibraryImageEncoder::modelId()},
		{"model_sha256", LibraryImageEncoder::modelSha256()},
		{"entries", QJsonObject {{key, QJsonObject {{"thumbnail", digest}, {"vector", vec}}}}},
	};
	writeFile(LibraryRecommendations::legacyCachePath(directory.path()), QJsonDocument(root).toJson(QJsonDocument::Compact));
	LibraryRecommendations recommendations(profile.data());
	REQUIRE(recommendations.indexedCount() == 1);
}

TEST_CASE("Preference changes keep indexed previews and changed previews invalidate them", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	const QString key = savePicture(profile.data(), "12");
	writeFile(LibraryRecommendations::cachePath(directory.path()), makeValidBinaryCache(profile->library()->entry(key)));
	LibraryRecommendations recommendations(profile.data());
	REQUIRE(recommendations.indexedCount() == 1);
	REQUIRE(profile->library()->setLiked(key, true));
	REQUIRE(profile->library()->setFavorite(key, true));
	REQUIRE(profile->library()->setNotes(key, "Existing personal note"));
	REQUIRE(recommendations.indexedCount() == 1);
	REQUIRE(savePicture(profile.data(), "12", Qt::blue) == key);
	REQUIRE(recommendations.indexedCount() == 0);
	REQUIRE_FALSE(profile->library()->entry(key).liked);
	REQUIRE(profile->library()->entry(key).favorite);
	REQUIRE(profile->library()->entry(key).notes == "Existing personal note");
}

TEST_CASE("Scoped hidden suggestions and restoring them persist across profile reopen", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	qint64 collection = 0;
	QString candidate;
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		profile->getSettings()->setValue("recommendations/localEnabled", false);
		const QString seed = savePicture(profile.data(), "20");
		candidate = savePicture(profile.data(), "21");
		collection = profile->library()->createCollection("Landscape");
		REQUIRE(collection > 0);
		REQUIRE(profile->library()->setFavorite(seed, true));
		REQUIRE(profile->library()->addToCollection(seed, collection));
		REQUIRE(profile->library()->setFavorite(seed, true, collection));
		LibraryRecommendations recommendations(profile.data());
		REQUIRE(recommendations.recommendations(0, Day).items.size() == 1);
		REQUIRE(recommendations.recommendations(collection, Day).items.size() == 1);
		recommendations.hide(candidate, collection);
		REQUIRE(recommendations.recommendations(collection, Day).items.isEmpty());
		REQUIRE(recommendations.recommendations(0, Day).items.size() == 1);
		recommendations.hide(candidate, 0);
		profile->getSettings()->sync();
	}
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		LibraryRecommendations recommendations(profile.data());
		REQUIRE(recommendations.recommendations(0, Day).items.isEmpty());
		REQUIRE(recommendations.recommendations(collection, Day).items.isEmpty());
		recommendations.restoreHidden(collection);
		const auto restored = recommendations.recommendations(collection, Day);
		REQUIRE(restored.items.size() == 1);
		REQUIRE(restored.items[0].entry.key == candidate);
		REQUIRE(recommendations.recommendations(0, Day).items.isEmpty());
		profile->getSettings()->sync();
	}
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		LibraryRecommendations recommendations(profile.data());
		REQUIRE(recommendations.recommendations(collection, Day).items.size() == 1);
		REQUIRE(recommendations.recommendations(0, Day).items.isEmpty());
		recommendations.restoreHidden(0);
		REQUIRE(recommendations.recommendations(0, Day).items.size() == 1);
	}
}

TEST_CASE("Current thumbnail fingerprints reject stale vectors after external catalog changes", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	const QString key = savePicture(profile.data(), "30");
	REQUIRE(profile->library()->setFavorite(key, true));
	savePicture(profile.data(), "31");
	writeFile(LibraryRecommendations::cachePath(directory.path()), makeValidBinaryCache(profile->library()->entry(key)));
	LibraryRecommendations recommendations(profile.data());
	REQUIRE(recommendations.recommendations(0, Day).visualSeeds == 1);
	LibraryStore external(directory.filePath("library.sqlite"));
	REQUIRE(external.isReady());
	Site *site = profile->getSites().value("danbooru.donmai.us");
	Image changed(site, {{"id", "30"}, {"file_url", "https://test.invalid/30.png"}}, profile.data());
	changed.setTags({Tag("forest")});
	QPixmap thumbnail(64, 48);
	thumbnail.fill(Qt::blue);
	changed.setPreviewImage(thumbnail);
	REQUIRE(external.saveImage(changed) == key);
	const auto result = recommendations.recommendations(0, Day);
	REQUIRE(result.ratedSeeds == 1);
	REQUIRE(result.visualSeeds == 0);
	REQUIRE(result.items.size() == 1);
	REQUIRE_FALSE(result.items[0].visual);
}

TEST_CASE("Missing model indexing fails promptly without changing catalog or saved cache", "[library][recommendations][index]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	const QString key = savePicture(profile.data(), "40");
	REQUIRE(profile->library()->setFavorite(key, true));
	REQUIRE(profile->library()->setNotes(key, "Keep this note"));
	writeFile(LibraryRecommendations::cachePath(directory.path()), makeValidBinaryCache(profile->library()->entry(key)));
	const auto catalog = fileBytes(directory.filePath("library.sqlite"));
	const auto cache = fileBytes(LibraryRecommendations::cachePath(directory.path()));
	LibraryRecommendations recommendations(profile.data());
	REQUIRE_FALSE(recommendations.modelAvailable());
	QEventLoop loop;
	QTimer timeout;
	timeout.setSingleShot(true);
	QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
	bool finished = false;
	LibraryIndexResult result;
	QObject::connect(&recommendations, &LibraryRecommendations::indexFinished, &loop, [&](const LibraryIndexResult &value) {
		result = value;
		finished = true;
		loop.quit();
	});
	recommendations.startIndexing();
	SECTION("A missing model reports a clear background failure")
	{}
	SECTION("Cancelling a pending missing-model job cleans up")
	{
		recommendations.cancel();
	}
	if (!finished) {
		timeout.start(5000);
		loop.exec();
	}
	REQUIRE(finished);
	REQUIRE_FALSE(recommendations.busy());
	REQUIRE_FALSE(result.error.isEmpty());
	REQUIRE_FALSE(recommendations.status().isEmpty());
	REQUIRE(result.indexed == 0);
	REQUIRE(result.vectors.size() == 1);
	REQUIRE(profile->library()->entry(key).favorite);
	REQUIRE(profile->library()->entry(key).notes == "Keep this note");
	REQUIRE(fileBytes(directory.filePath("library.sqlite")) == catalog);
	REQUIRE(fileBytes(LibraryRecommendations::cachePath(directory.path())) == cache);
}

TEST_CASE("Real local AI retains cancelled work, resumes, reuses and optionally downloads the pinned model", "[library][recommendations][index][local-ai-runtime]")
{
	const QString model = qEnvironmentVariable("GRABBER_TEST_LOCAL_AI_MODEL");
	if (model.isEmpty()) {
		return;
	}
	auto fileSha = [](const QString &path) {
		QFile file(path);
		REQUIRE(file.open(QIODevice::ReadOnly));
		QCryptographicHash hash(QCryptographicHash::Sha256);
		REQUIRE(hash.addData(&file));
		return QString::fromLatin1(hash.result().toHex());
	};
	REQUIRE(QFileInfo(model).size() == LibraryImageEncoder::modelSize());
	REQUIRE(fileSha(model) == LibraryImageEncoder::modelSha256());
	auto run = [](LibraryRecommendations &service, bool download = false, int milliseconds = 60000) {
		QEventLoop loop;
		QTimer timeout;
		timeout.setSingleShot(true);
		QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
		bool finished = false;
		LibraryIndexResult result;
		QObject::connect(&service, &LibraryRecommendations::indexFinished, &loop, [&](const LibraryIndexResult &value) {
			result = value;
			finished = true;
			loop.quit();
		});
		QObject::connect(&service, &LibraryRecommendations::changed, &loop, [&]() {
			QTimer::singleShot(0, &loop, [&]() {
				if (!finished && !service.busy()) {
					loop.quit();
				}
			});
		});
		timeout.start(milliseconds);
		if (download) {
			service.downloadModel();
		} else {
			service.startIndexing();
		}
		if (!finished) {
			loop.exec();
		}
		INFO("Local AI status: " + service.status().toStdString());
		if (!finished) {
			service.cancel();
		}
		REQUIRE(finished);
		REQUIRE_FALSE(service.busy());
		REQUIRE(result.error.isEmpty());
		REQUIRE(result.errors.isEmpty());
		REQUIRE(result.failed == 0);
		REQUIRE_FALSE(result.provider.isEmpty());
		for (const auto &vector : result.vectors) {
			REQUIRE(vector.size() == LibraryImageEncoder::embeddingSize());
			double norm = 0;
			for (float value : vector) {
				REQUIRE(std::isfinite(value));
				norm += double(value) * value;
			}
			REQUIRE(std::abs(norm - 1.0) < 0.01);
		}
		return result;
	};
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	const QString target = LibraryImageEncoder::modelPath(directory.path());
	REQUIRE(QDir().mkpath(QFileInfo(target).absolutePath()));
	REQUIRE(QFile::copy(model, target));
	QString firstKey;
	for (int i = 0; i < 24; ++i) {
		const QString key = savePicture(profile.data(), QString::number(1000 + i), QColor::fromHsv(i * 15, 200, 180));
		if (firstKey.isEmpty()) {
			firstKey = key;
		}
	}
	REQUIRE(profile->library()->setLiked(firstKey, true));
	REQUIRE(profile->library()->setFavorite(firstKey, true));
	REQUIRE(profile->library()->setNotes(firstKey, "Preserve runtime-test preferences"));
	const auto catalog = fileBytes(directory.filePath("library.sqlite"));
	LibraryRecommendations service(profile.data());
	bool requestedCancel = false;
	const auto cancelConnection = QObject::connect(&service, &LibraryRecommendations::progress, &service, [&](int done, int) {
		if (done > 0 && !requestedCancel) {
			requestedCancel = true; service.cancel();
		}
	});
	const auto partial = run(service);
	QObject::disconnect(cancelConnection);
	REQUIRE(requestedCancel);
	REQUIRE(partial.cancelled);
	REQUIRE(partial.total == 24);
	REQUIRE(partial.indexed > 0);
	REQUIRE(partial.indexed < partial.total);
	REQUIRE(service.indexedCount() == partial.indexed);
	REQUIRE(fileBytes(directory.filePath("library.sqlite")) == catalog);
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	{
		LibraryRecommendations reopened(profile.data());
		REQUIRE_FALSE(reopened.busy());
		REQUIRE(reopened.indexedCount() == partial.indexed);
	}
	const auto completed = run(service);
	REQUIRE_FALSE(completed.cancelled);
	REQUIRE(completed.total == 24);
	REQUIRE(completed.indexed == 24 - partial.indexed);
	REQUIRE(completed.reused == partial.indexed);
	REQUIRE(completed.vectors.size() == 24);
	{
		const auto revisions = profile->library()->thumbnailRevisions();
		const auto savedRevs = readBinaryRevisions(fileBytes(LibraryRecommendations::cachePath(directory.path())));
		REQUIRE(savedRevs.size() == 24);
		for (auto it = savedRevs.constBegin(); it != savedRevs.constEnd(); ++it) {
			REQUIRE(it.value() == revisions.value(it.key()));
		}
	}
	const auto reused = run(service);
	REQUIRE_FALSE(reused.cancelled);
	REQUIRE(reused.indexed == 0);
	REQUIRE(reused.reused == 24);
	REQUIRE(reused.vectors == completed.vectors);
	REQUIRE(fileBytes(directory.filePath("library.sqlite")) == catalog);
	REQUIRE_FALSE(profile->library()->entry(firstKey).liked);
	REQUIRE(profile->library()->entry(firstKey).favorite);
	REQUIRE(profile->library()->entry(firstKey).notes == "Preserve runtime-test preferences");
	REQUIRE(fileSha(model) == LibraryImageEncoder::modelSha256());
	REQUIRE(QFile::remove(LibraryRecommendations::cachePath(directory.path())));
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	int shutdownProgress = 0;
	{
		LibraryRecommendations closing(profile.data());
		QEventLoop loop;
		QTimer timeout;
		timeout.setSingleShot(true);
		QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
		QObject::connect(&closing, &LibraryRecommendations::progress, &loop, [&](int done, int) {
			shutdownProgress = done;
			loop.quit();
		});
		timeout.start(60000);
		closing.startIndexing();
		loop.exec();
		REQUIRE(shutdownProgress > 0);
	}
	profile->getSettings()->setValue("recommendations/localEnabled", false);
	{
		LibraryRecommendations reopened(profile.data());
		REQUIRE(reopened.indexedCount() >= shutdownProgress);
		REQUIRE(reopened.indexedCount() < 24);
		const auto resumed = run(reopened);
		REQUIRE(resumed.reused >= shutdownProgress);
		REQUIRE(resumed.vectors.size() == 24);
	}
	REQUIRE(fileBytes(directory.filePath("library.sqlite")) == catalog);

	if (qEnvironmentVariable("GRABBER_TEST_LOCAL_AI_DOWNLOAD") == "1") {
		QTemporaryDir downloadDirectory;
		REQUIRE(downloadDirectory.isValid());
		const QScopedPointer<Profile> downloadProfile(makeLibraryProfile(downloadDirectory.path()));
		downloadProfile->getSettings()->setValue("recommendations/localEnabled", false);
		for (int i = 0; i < 3; ++i) {
			savePicture(downloadProfile.data(), QString::number(2000 + i), QColor::fromHsv(i * 100, 200, 180));
		}
		const auto downloadCatalog = fileBytes(downloadDirectory.filePath("library.sqlite"));
		LibraryRecommendations downloadService(downloadProfile.data());
		REQUIRE_FALSE(downloadService.modelAvailable());
		const auto downloaded = run(downloadService, true, 180000);
		REQUIRE_FALSE(downloaded.cancelled);
		REQUIRE(downloaded.indexed == 3);
		REQUIRE(downloaded.vectors.size() == 3);
		const QString downloadedModel = LibraryImageEncoder::modelPath(downloadDirectory.path());
		REQUIRE(QFileInfo(downloadedModel).size() == LibraryImageEncoder::modelSize());
		REQUIRE(fileSha(downloadedModel) == LibraryImageEncoder::modelSha256());
		REQUIRE(downloadService.indexedCount() == 3);
		REQUIRE(fileBytes(downloadDirectory.filePath("library.sqlite")) == downloadCatalog);
	}
}

TEST_CASE("LibraryRecommendations cost on a real profile copy", "[.][perf]")
{
	const QString directory = qEnvironmentVariable("GRABBER_PERF_PROFILE");
	if (directory.isEmpty()) {
		return;
	}
	Profile profile(directory);
	QElapsedTimer timer;
	timer.start();
	const auto entries = profile.library()->entries();
	qint64 bytes = 0;
	for (const auto &entry : entries) {
		bytes += entry.thumbnail.size();
	}
	WARN("entries(): " << entries.size() << " rows, " << bytes / 1024 << " KiB thumbnails, " << timer.restart() << " ms");
	LibraryRecommendations recommendations(&profile);
	WARN("constructor (loadCache): " << recommendations.indexedCount() << " vectors, " << timer.restart() << " ms");
	emit profile.library()->imageChanged(QString());
	WARN("invalidate(all): " << timer.restart() << " ms");
	emit profile.library()->imageChanged(entries.isEmpty() ? QString() : entries.first().key);
	WARN("invalidate(one): " << timer.restart() << " ms");
	const auto result = recommendations.recommendations();
	WARN("recommendations(): " << timer.restart() << " ms");
}
