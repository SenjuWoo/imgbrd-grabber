#include "library-recommendations.h"
#include <QByteArray>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSettings>
#include <QTimer>
#include <QtConcurrent>
#include <cmath>
#include <cstring>
#include "models/library-image-encoder.h"
#include "models/profile.h"
#include "utils/file-utils.h"

namespace {
	constexpr char BinaryMagic[4] = {'G', 'R', 'B', 'I'};
	constexpr quint32 BinaryVersion = 2;
	constexpr qint64 MaxBinaryCacheBytes = 256LL * 1024 * 1024;
	constexpr int IndexBatchSize = 8;

	QString fingerprint(const QByteArray &thumbnail)
	{
		return QString::fromLatin1(QCryptographicHash::hash(thumbnail, QCryptographicHash::Sha256).toHex());
	}

	bool validVector(const QVector<float> &vector)
	{
		if (vector.size() != LibraryImageEncoder::embeddingSize()) {
			return false;
		}
		double norm = 0;
		for (float value : vector) {
			if (!std::isfinite(value)) {
				return false;
			}
			norm += double(value) * value;
		}
		return std::abs(norm - 1.0) < 0.01;
	}

	QString hiddenSetting(qint64 scope)
	{
		return QString("recommendations/hidden/%1").arg(scope);
	}

	QString saveBinaryCache(const QString &path, const QHash<QString, QVector<float>> &vectors, const QHash<QString, QString> &fingerprints, const QHash<QString, QPair<QString, QString>> &digests)
	{
		QList<QString> keys;
		keys.reserve(vectors.size());
		for (auto it = vectors.constBegin(); it != vectors.constEnd(); ++it) {
			if (validVector(it.value())) {
				keys.append(it.key());
			}
		}
		std::sort(keys.begin(), keys.end());

		QByteArray bytes;
		bytes.reserve(64 + keys.size() * (96 + LibraryImageEncoder::embeddingSize() * int(sizeof(float))));
		QDataStream stream(&bytes, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_6_0);
		stream.setByteOrder(QDataStream::LittleEndian);
		stream.setFloatingPointPrecision(QDataStream::SinglePrecision);

		stream.writeRawData(BinaryMagic, 4);
		stream << BinaryVersion << quint32(LibraryImageEncoder::embeddingSize());
		stream << LibraryImageEncoder::modelId().toUtf8() << LibraryImageEncoder::modelSha256().toUtf8();
		stream << quint32(keys.size());

		for (const QString &key : keys) {
			const QString fp = fingerprints.value(key);
			const auto digest = digests.value(key);
			const QString revision = (!digest.first.isEmpty() && digest.second == fp) ? digest.first : QString();
			stream << key.toUtf8() << revision.toUtf8() << fp.toUtf8();
			const auto &vector = vectors.value(key);
			for (float value : vector) {
				stream << value;
			}
		}
		if (bytes.size() > MaxBinaryCacheBytes) {
			return LibraryRecommendations::tr("Local AI index exceeds the 256 MiB cache limit. Existing saved index was preserved.");
		}
		if (!ensureFileParent(path) || !safeWriteBinaryFile(path, bytes)) {
			return LibraryRecommendations::tr("Could not save the local AI index. Existing saved index was preserved.");
		}
		return {};
	}
}

LibraryRecommendations::LibraryRecommendations(Profile *profile, QObject *parent)
	: QObject(parent), m_profile(profile), m_watcher(new QFutureWatcher<LibraryIndexResult>(this)), m_reindex(new QTimer(this))
{
	m_reindex->setSingleShot(true);
	m_reindex->setInterval(1000);
	connect(m_reindex, &QTimer::timeout, this, &LibraryRecommendations::startIndexing);
	loadCache();
	const int modelMb = int(std::llround(double(LibraryImageEncoder::modelSize()) / (1024.0 * 1024.0)));
	m_status = modelAvailable() ? tr("Local AI index: %1 pictures. Update to include new pictures.").arg(indexedCount())
							   : tr("Set up local AI to recommend pictures without tags. Model download: %1 MB.").arg(modelMb);
	connect(profile->library(), &LibraryStore::imageChanged, this, &LibraryRecommendations::invalidate);
	connect(m_watcher, &QFutureWatcher<LibraryIndexResult>::finished, this, [this]() {
		if (m_indexPending) {
			finishIndexing(true);
		}
	});
	if (profile->getSettings()->value("recommendations/localEnabled", false).toBool() && modelAvailable()) {
		m_reindex->start();
	}
}

LibraryRecommendations::~LibraryRecommendations()
{
	blockSignals(true);
	disconnect(m_watcher, nullptr, this, nullptr);
	cancel();
	// The worker owns only a snapshot. Keep this callback target alive until its current inference ends.
	m_watcher->waitForFinished();
	if (m_indexPending) {
		finishIndexing(false);
	}
	delete m_download;
}

void LibraryRecommendations::finishIndexing(bool notify)
{
	m_indexPending = false;
	auto result = m_watcher->result();
	m_vectors = result.vectors;
	m_fingerprints = result.fingerprints;
	// A source link, deletion or preview update may have occurred during inference.
	invalidate(QString());
	m_reindex->stop();
	if (result.error.isEmpty()) {
		result.error = saveBinaryCache(cachePath(m_profile->getPath()), m_vectors, m_fingerprints, m_digests);
	}
	if (!result.error.isEmpty()) {
		m_status = result.error;
	} else {
		m_profile->getSettings()->setValue("recommendations/localEnabled", true);
		const QString via = result.provider.isEmpty() ? QString() : QStringLiteral(" · %1").arg(result.provider);
		m_status = tr("%1 indexed · %2 reused · %3 skipped (no usable preview) · %4 failed%5%6")
			.arg(result.indexed).arg(result.reused).arg(result.skipped).arg(result.failed)
			.arg(via)
			.arg(result.cancelled ? tr(" · Cancelled; completed indexing kept.") : QString());
	}
	if (!result.errors.isEmpty()) {
		m_status += " · " + result.errors.join("; ");
	}
	if (notify) {
		emit changed();
		emit indexFinished(result);
	}
	if (notify && m_dirty && !result.cancelled && result.error.isEmpty()) {
		m_dirty = false;
		m_reindex->start();
	}
}

QString LibraryRecommendations::cachePath(const QString &profileDirectory)
{
	return QDir(profileDirectory).filePath("recommendations/index.bin");
}

QString LibraryRecommendations::legacyCachePath(const QString &profileDirectory)
{
	return QDir(profileDirectory).filePath("recommendations/index.json");
}

bool LibraryRecommendations::busy() const
{
	return m_reply || m_watcher->isRunning();
}

bool LibraryRecommendations::modelAvailable() const
{
	const QFileInfo model(LibraryImageEncoder::modelPath(m_profile->getPath()));
	return model.isFile() && model.size() == LibraryImageEncoder::modelSize();
}

int LibraryRecommendations::indexedCount() const { return m_vectors.size(); }
const QHash<QString, QVector<float>> &LibraryRecommendations::vectors() const { return m_vectors; }
QString LibraryRecommendations::status() const { return m_status; }

void LibraryRecommendations::loadCache()
{
	QFile binFile(cachePath(m_profile->getPath()));
	if (binFile.open(QIODevice::ReadOnly)) {
		if (binFile.size() > MaxBinaryCacheBytes || binFile.size() < 20) {
			return;
		}
		const QByteArray raw = binFile.readAll();
		QDataStream stream(raw);
		stream.setVersion(QDataStream::Qt_6_0);
		stream.setByteOrder(QDataStream::LittleEndian);
		stream.setFloatingPointPrecision(QDataStream::SinglePrecision);

		char magic[4]{};
		if (stream.readRawData(magic, 4) != 4 || std::memcmp(magic, BinaryMagic, 4) != 0) {
			return;
		}
		quint32 version = 0, dim = 0, count = 0;
		QByteArray modelIdBytes, modelShaBytes;
		stream >> version >> dim >> modelIdBytes >> modelShaBytes >> count;
		if (stream.status() != QDataStream::Ok || version != BinaryVersion || int(dim) != LibraryImageEncoder::embeddingSize()
			|| QString::fromUtf8(modelIdBytes) != LibraryImageEncoder::modelId()
			|| QString::fromUtf8(modelShaBytes) != LibraryImageEncoder::modelSha256()
			|| count > 2000000u) {
			return;
		}

		struct CachedRecord
		{
			QString revision;
			QString thumbnailSha;
			QVector<float> vector;
		};
		QHash<QString, CachedRecord> parsed;
		parsed.reserve(int(std::min<quint32>(count, 100000u)));
		for (quint32 i = 0; i < count; ++i) {
			QByteArray keyBytes, revBytes, fpBytes;
			stream >> keyBytes >> revBytes >> fpBytes;
			if (stream.status() != QDataStream::Ok) {
				return;
			}
			const int vecDim = int(dim);
			QVector<float> vector(vecDim);
			for (int d = 0; d < vecDim; ++d) {
				stream >> vector[d];
			}
			if (stream.status() != QDataStream::Ok) {
				return;
			}
			const QString key = QString::fromUtf8(keyBytes);
			const QString rev = QString::fromUtf8(revBytes);
			const QString fp = QString::fromUtf8(fpBytes);
			if (!rev.isEmpty()) {
				m_digests.insert(key, {rev, fp});
			}
			if (validVector(vector)) {
				parsed.insert(key, {rev, fp, std::move(vector)});
			}
		}

		const auto digests = thumbnailDigests();
		for (auto it = digests.constBegin(); it != digests.constEnd(); ++it) {
			const auto recIt = parsed.constFind(it.key());
			if (recIt != parsed.constEnd() && recIt->thumbnailSha == it.value()) {
				m_vectors.insert(it.key(), recIt->vector);
				m_fingerprints.insert(it.key(), it.value());
			}
		}
		return;
	}

	QFile jsonFile(legacyCachePath(m_profile->getPath()));
	if (!jsonFile.open(QIODevice::ReadOnly) || jsonFile.size() > 64 * 1024 * 1024) {
		return;
	}
	const auto root = QJsonDocument::fromJson(jsonFile.readAll()).object();
	if (root["version"].toInt() != 1 || root["model"].toString() != LibraryImageEncoder::modelId()
		|| root["model_sha256"].toString() != LibraryImageEncoder::modelSha256()) {
		return;
	}
	const auto records = root["entries"].toObject();
	for (auto it = records.constBegin(); it != records.constEnd(); ++it) {
		const auto record = it.value().toObject();
		const QString revision = record["revision"].toString();
		if (!revision.isEmpty()) {
			m_digests.insert(it.key(), { revision, record["thumbnail"].toString() });
		}
	}
	const auto digests = thumbnailDigests();
	for (auto it = digests.constBegin(); it != digests.constEnd(); ++it) {
		const auto record = records[it.key()].toObject();
		const auto digest = record["thumbnail"].toString();
		if (digest != it.value()) {
			continue;
		}
		const auto array = record["vector"].toArray();
		if (array.size() != LibraryImageEncoder::embeddingSize()) {
			continue;
		}
		QVector<float> vector;
		vector.reserve(LibraryImageEncoder::embeddingSize());
		bool numeric = true;
		for (const auto &value : array) {
			numeric = numeric && value.isDouble();
			vector.append(float(value.toDouble()));
		}
		if (numeric && validVector(vector)) {
			m_vectors.insert(it.key(), vector);
			m_fingerprints.insert(it.key(), digest);
		}
	}
}

QHash<QString, QString> LibraryRecommendations::thumbnailDigests()
{
	auto *store = m_profile->library();
	const auto revisions = store->thumbnailRevisions();
	QHash<QString, QPair<QString, QString>> digests;
	QHash<QString, QString> result;
	digests.reserve(revisions.size());
	result.reserve(revisions.size());
	for (auto it = revisions.constBegin(); it != revisions.constEnd(); ++it) {
		auto known = m_digests.value(it.key());
		if (known.first != it.value() || known.second.isEmpty()) {
			known = { it.value(), fingerprint(store->thumbnail(it.key())) };
		}
		digests.insert(it.key(), known);
		result.insert(it.key(), known.second);
	}
	m_digests = digests;
	return result;
}

void LibraryRecommendations::invalidate(const QString &key)
{
	bool needsIndex = false;
	if (key.isEmpty()) {
		const auto current = thumbnailDigests();
		for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
			needsIndex = needsIndex || !m_vectors.contains(it.key()) || it.value() != m_fingerprints.value(it.key());
		}
		for (const auto &cachedKey : m_vectors.keys()) {
			if (current.value(cachedKey) != m_fingerprints.value(cachedKey)) {
				m_vectors.remove(cachedKey); m_fingerprints.remove(cachedKey);
			}
		}
	} else {
		// A write in the same millisecond with a preview of the same size keeps its revision: hash this one again.
		m_digests.remove(key);
		const auto entry = m_profile->library()->entry(key);
		needsIndex = !entry.thumbnail.isEmpty() && (!m_vectors.contains(key) || fingerprint(entry.thumbnail) != m_fingerprints.value(key));
		if (entry.key.isEmpty() || fingerprint(entry.thumbnail) != m_fingerprints.value(key)) {
			m_vectors.remove(key); m_fingerprints.remove(key);
		}
	}
	if (needsIndex && m_watcher->isRunning()) {
		m_dirty = true;
	} else if (needsIndex && modelAvailable() && m_profile->getSettings()->value("recommendations/localEnabled", false).toBool()) {
		m_reindex->start();
	}
	emit changed();
}

LibraryRecommendationResult LibraryRecommendations::recommendations(qint64 scope, const QDate &day, int limit, quint64 rotation)
{
	const auto candidates = m_profile->library()->entries();
	const auto digests = thumbnailDigests();
	QHash<QString, QVector<float>> currentVectors;
	for (auto it = m_vectors.constBegin(); it != m_vectors.constEnd(); ++it) {
		const QString digest = digests.value(it.key());
		if (!digest.isEmpty() && digest == m_fingerprints.value(it.key())) {
			currentVectors.insert(it.key(), it.value());
		}
	}
	const auto seeds = scope > 0 ? m_profile->library()->entries(scope) : candidates;
	return LibraryRecommender::rank(candidates, seeds, currentVectors, scope, day, limit, hiddenKeys(scope), rotation);
}

void LibraryRecommendations::startIndexing()
{
	if (busy()) {
		return;
	}
	m_reindex->stop();
	if (!m_profile->library()->isReady()) {
		m_status = m_profile->library()->lastError(); emit changed();
		LibraryIndexResult result; result.error = m_status; emit indexFinished(result); return;
	}
	// Only keys and previews go to the worker; metadata of every picture is not needed to index.
	const auto entries = m_profile->library()->thumbnails();
	const auto directory = m_profile->getPath();
	m_cancel = std::make_shared<std::atomic_bool>(false);
	m_dirty = false;
	m_indexPending = true;
	m_status = tr("Indexing pictures on this PC…");
	auto cancelFlag = m_cancel;
	const auto vectors = m_vectors;
	const auto fingerprints = m_fingerprints;
	m_watcher->setFuture(QtConcurrent::run([this, entries, directory, cancelFlag, vectors, fingerprints]() {
		LibraryIndexResult result;
		result.total = int(entries.size());
		result.vectors = vectors;
		result.fingerprints = fingerprints;
		LibraryImageEncoder encoder;
		if (!encoder.open(LibraryImageEncoder::modelPath(directory), &result.error)) {
			return result;
		}
		result.provider = encoder.executionProvider();
		int done = 0;
		QList<QString> batchKeys;
		QList<QString> batchDigests;
		QList<QByteArray> batchThumbs;
		batchKeys.reserve(IndexBatchSize);
		batchDigests.reserve(IndexBatchSize);
		batchThumbs.reserve(IndexBatchSize);

		auto flushBatch = [&]() {
			if (batchKeys.isEmpty()) {
				return;
			}
			QString batchError;
			const auto encoded = encoder.encodeBatch(batchThumbs, &batchError);
			for (int i = 0; i < batchKeys.size(); ++i) {
				const QString &key = batchKeys[i];
				const QVector<float> vec = i < encoded.size() ? encoded[i] : QVector<float>{};
				if (validVector(vec)) {
					result.vectors.insert(key, vec);
					result.fingerprints.insert(key, batchDigests[i]);
					++result.indexed;
				} else {
					++result.failed;
					if (result.errors.size() < 5) {
						result.errors.append(key + ": " + (batchError.isEmpty() ? QStringLiteral("Invalid embedding") : batchError));
					}
				}
			}
			batchKeys.clear();
			batchDigests.clear();
			batchThumbs.clear();
			QMetaObject::invokeMethod(this, [this, done, total = result.total]() { emit progress(done, total); }, Qt::QueuedConnection);
		};

		for (const auto &entry : entries) {
			if (cancelFlag->load()) {
				result.cancelled = true;
				break;
			}
			const auto &[key, thumbnail] = entry;
			const auto digest = fingerprint(thumbnail);
			if (thumbnail.isEmpty()) {
				++result.skipped;
				++done;
			} else if (result.fingerprints.value(key) == digest && validVector(result.vectors.value(key))) {
				++result.reused;
				++done;
			} else {
				batchKeys.append(key);
				batchDigests.append(digest);
				batchThumbs.append(thumbnail);
				++done;
				if (batchKeys.size() >= IndexBatchSize) {
					flushBatch();
				}
			}
		}
		if (!cancelFlag->load()) {
			flushBatch();
		}
		QMetaObject::invokeMethod(this, [this, done, total = result.total]() { emit progress(done, total); }, Qt::QueuedConnection);
		return result;
	}));
	emit changed();
}

void LibraryRecommendations::cancel()
{
	m_reindex->stop();
	if (m_cancel) {
		m_cancel->store(true);
	}
	if (m_reply) {
		m_reply->abort();
	}
}

void LibraryRecommendations::hide(const QString &key, qint64 scope)
{
	auto keys = m_profile->getSettings()->value(hiddenSetting(scope)).toStringList();
	if (!keys.contains(key)) {
		keys.append(key);
	}
	m_profile->getSettings()->setValue(hiddenSetting(scope), keys);
	emit changed();
}

void LibraryRecommendations::restoreHidden(qint64 scope)
{
	m_profile->getSettings()->remove(hiddenSetting(scope)); emit changed();
}

void LibraryRecommendations::downloadModel()
{
	if (busy()) {
		return;
	}
	const auto path = LibraryImageEncoder::modelPath(m_profile->getPath());
	if (!ensureFileParent(path)) {
		m_status = tr("Could not create the local model folder."); emit changed(); return;
	}
	m_download = new QSaveFile(path);
	if (!m_download->open(QIODevice::WriteOnly)) {
		m_status = m_download->errorString(); delete m_download; m_download = nullptr; emit changed(); return;
	}
	auto *network = new QNetworkAccessManager(this);
	QNetworkRequest request {QUrl(LibraryImageEncoder::modelUrl())};
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	request.setRawHeader("Accept-Encoding", "identity");
	request.setTransferTimeout(30000);
	m_reply = network->get(request);
	m_reply->setReadBufferSize(1024 * 1024);
	m_downloadBytes = 0;
	m_status = tr("Downloading the local model; no pictures are uploaded…");
	auto hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
	auto read = [this, hash]() {
		const auto bytes = m_reply->readAll();
		m_downloadBytes += bytes.size();
		if (m_downloadBytes > LibraryImageEncoder::modelSize() || m_download->write(bytes) != bytes.size()) {
			m_status = tr("Model download exceeded its size limit or could not be written.");
			m_reply->abort(); return;
		}
		hash->addData(bytes);
		emit progress(int(m_downloadBytes), int(LibraryImageEncoder::modelSize()));
	};
	connect(m_reply, &QNetworkReply::readyRead, this, read);
	connect(m_reply, &QNetworkReply::finished, this, [this, network, hash, read]() {
		read();
		const bool verified = m_reply->error() == QNetworkReply::NoError
			&& m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200
			&& m_downloadBytes == LibraryImageEncoder::modelSize()
			&& QString::fromLatin1(hash->result().toHex()) == LibraryImageEncoder::modelSha256();
		const auto error = m_reply->errorString();
		const bool committed = verified && m_download->commit();
		if (!committed) {
			m_download->cancelWriting();
			m_status = tr("Model download was cancelled or failed verification: %1. Existing model was preserved.").arg(error);
		}
		m_reply->deleteLater(); m_reply = nullptr;
		network->deleteLater();
		delete m_download; m_download = nullptr;
		emit changed();
		if (committed) {
			startIndexing();
		}
	});
	QTimer::singleShot(10 * 60 * 1000, m_reply, [reply = m_reply]() {
		if (!reply->isFinished()) {
			reply->abort();
		}
	});
	emit changed();
}

QSet<QString> LibraryRecommendations::hiddenKeys(qint64 scope) const
{
	const auto keys = m_profile->getSettings()->value(hiddenSetting(scope)).toStringList();
	return QSet<QString>(keys.begin(), keys.end());
}
