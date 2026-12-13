#include "discovery-feed.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSettings>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <utility>
#include "models/image.h"
#include "models/library-image-encoder.h"
#include "models/library-recommendations.h"
#include "models/library-store.h"
#include "models/page.h"
#include "models/profile.h"
#include "models/site-mirrors.h"
#include "models/site.h"
#include "models/visual-encoder.h"
#include "logger.h"
#include "thumbnail-loader.h"
#include "utils/file-utils.h"


namespace
{
	constexpr int BatchQueries = 6;
	constexpr int PageLimit = 30;
	constexpr int ConcurrentPreviews = 8;
	constexpr int MaxSeen = 30000;
	const QString Md5Prefix = QStringLiteral("md5:");
	constexpr int MaxHidden = 5000;
	constexpr int MaxFeedback = 3000;
	constexpr int MaxShownCache = 1500;
	constexpr int MaxFingerprintCache = 4000;
	constexpr int MaxEmitPerBatch = 20;
	// Newest posts sampled per batch to learn how common tags are on each source; only the few that fit the taste are shown.
	constexpr int SampleLimit = 42;
	constexpr int SampleShown = 6;
	constexpr double WellSampled = 200;
	// Hidden pictures remembered with enough detail to show them again.
	constexpr int MaxHiddenRecords = 300;
	// Requests per source in one batch; more trips rate limits (rule34.xxx answers 429).
	constexpr int MaxPagesPerSource = 2;
	// Seconds a source that failed a batch request (rate limit, wall, outage) is left alone, so searches are
	// not stuck behind its retries and the next batches spend their requests on sources that answer.
	constexpr int SourceBackoff = 5 * 60;
	// Seconds a source whose newest-posts listing failed is not sampled again.
	constexpr int UnsampleableRest = 30 * 60;

	double sourceShare(int variety) { return variety == TasteTuning::Familiar ? 0.55 : variety == TasteTuning::Adventurous ? 1.0 : 0.75; }
	double batchKeepRatio(int variety) { return variety == TasteTuning::Familiar ? 0.20 : variety == TasteTuning::Adventurous ? 0.42 : 0.28; }
	double mmrLambda(int variety) { return variety == TasteTuning::Familiar ? 0.85 : variety == TasteTuning::Adventurous ? 0.55 : 0.72; }

	QPair<int, int> fingerprintBins(const ImageFingerprint &fp)
	{
		const int aspectBin = int(std::floor(std::log(std::max(1e-4, fp.aspect)) * 32.0));
		int sum = 0;
		for (quint8 c : fp.colors) {
			sum += c;
		}
		const int lumaBin = (sum / int(fp.colors.size())) >> 5;
		return {aspectBin, lumaBin};
	}

	quint32 fingerprintBucketKey(int aspectBin, int lumaBin)
	{
		return (quint32(quint16(qint16(aspectBin))) << 16) | quint32(quint16(qint16(lumaBin)));
	}

	QString primaryArtist(const QSharedPointer<Image> &image, const TasteProfile &taste)
	{
		if (!image) {
			return {};
		}
		for (const Tag &tag : image->tags()) {
			if (tag.type().name().compare(QLatin1String("artist"), Qt::CaseInsensitive) == 0) {
				const QString n = TasteProfile::normalize(tag.text());
				if (!n.isEmpty()) {
					return n;
				}
			}
		}
		for (const QString &raw : image->tagsString()) {
			const QString n = TasteProfile::normalize(raw);
			if (taste.info(n).type == QLatin1String("artist")) {
				return n;
			}
		}
		return {};
	}

	double jaccardSeedOverlap(const QStringList &tags, const QSet<QString> &seedTags)
	{
		if (seedTags.isEmpty() || tags.isEmpty()) {
			return 0.0;
		}
		int hits = 0;
		QSet<QString> seen;
		for (const QString &raw : tags) {
			const QString norm = TasteProfile::normalize(raw);
			if (!norm.isEmpty() && !TasteProfile::isMetaTag(norm) && !seen.contains(norm)) {
				seen.insert(norm);
				if (seedTags.contains(norm)) {
					++hits;
				}
			}
		}
		if (seen.isEmpty()) {
			return 0.0;
		}
		const int uni = int(seen.size() + seedTags.size()) - hits;
		return uni > 0 ? double(hits) / double(uni) : 0.0;
	}
}

QString DiscoveryFeed::statePath(const QString &profileDirectory)
{
	return QDir(profileDirectory).filePath("discover.json");
}

DiscoveryFeed::DiscoveryFeed(Profile *profile, LibraryRecommendations *recommendations, QObject *parent)
	: QObject(parent), m_profile(profile), m_recommendations(recommendations), m_timeout(new QTimer(this)), m_pulse(new QTimer(this))
{
	m_seed = QRandomGenerator::global()->generate();
	m_timeout->setSingleShot(true);
	connect(m_timeout, &QTimer::timeout, this, [this]() { finishBatch(End::TimedOut); });
	// A rate limit or a slow answer raises no event of its own, so a running round looks again a few times a second.
	m_pulse->setInterval(250);
	connect(m_pulse, &QTimer::timeout, this, &DiscoveryFeed::finishIfIdle);
	connect(profile->library(), &LibraryStore::imageChanged, this, &DiscoveryFeed::ratingChanged);
	connect(recommendations, &LibraryRecommendations::changed, this, [this]() { m_tasteDirty = true; });
	loadState();
	// Library pictures are recognized by appearance too; build that index while the first searches run.
	profile->library()->prepareVisualIndex();
}

DiscoveryFeed::~DiscoveryFeed()
{
	cancel();
	saveState();
}

void DiscoveryFeed::ratingChanged()
{
	m_tasteDirty = true;
	// Credit both the query tags and the post's own tags once a shown picture is liked or favorited.
	for (auto it = m_shownQueries.constBegin(); it != m_shownQueries.constEnd(); ++it) {
		const auto image = m_shown.value(it.key());
		if (image && !m_credited.contains(it.key()) && m_profile->library()->isRated(*image)) {
			m_credited.insert(it.key());
			m_visualModel.removeNegative(it.key());
			for (const QString &tag : it.value()) {
				m_feedback[tag].rated += 1;
			}
			QSet<QString> seenPostTags;
			for (const QString &raw : image->tagsString()) {
				const QString norm = TasteProfile::normalize(raw);
				if (!norm.isEmpty() && !TasteProfile::isMetaTag(norm) && !seenPostTags.contains(norm)) {
					seenPostTags.insert(norm);
					m_tagFeedback[norm].rated += 1;
					m_tagFeedback[norm].shown += 1;
				}
			}
		}
	}
}

void DiscoveryFeed::loadState()
{
	// The permanent set lives in its own file, one shown key per line, so "Never" has no size cap and
	// does not depend on the JSON state being readable. ("forever" is a macro in the Windows headers.)
	QFile remembered(seenForeverPath());
	if (remembered.open(QIODevice::ReadOnly | QIODevice::Text) && remembered.size() <= 64 * 1024 * 1024) {
		while (!remembered.atEnd()) {
			const QByteArray line = remembered.readLine().trimmed();
			if (!line.isEmpty()) {
				m_seenForever.insert(QString::fromUtf8(line));
			}
		}
	}

	QFile file(statePath(m_profile->getPath()));
	if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024) {
		return;
	}
	const auto root = QJsonDocument::fromJson(file.readAll()).object();
	// Older profiles kept a plain list of keys without times; those count as shown now.
	const qint64 now = QDateTime::currentSecsSinceEpoch();
	for (const auto &value : root.value("seen").toArray()) {
		m_seen.insert(value.toString(), now);
	}
	const auto seenAt = root.value("seenAt").toObject();
	for (auto it = seenAt.constBegin(); it != seenAt.constEnd(); ++it) {
		m_seen.insert(it.key(), static_cast<qint64>(it.value().toDouble()));
	}
	for (const auto &value : root.value("hidden").toArray()) {
		m_hidden.append(value.toString());
	}
	m_hidden = m_hidden.mid(std::max<qsizetype>(0, m_hidden.size() - MaxHidden));
	m_hiddenSet = QSet<QString>(m_hidden.begin(), m_hidden.end());
	const auto disliked = root.value("disliked").toObject();
	for (auto it = disliked.constBegin(); it != disliked.constEnd(); ++it) {
		if (it.value().toDouble() > 0) {
			m_dislikedTags.insert(it.key(), it.value().toDouble());
		}
	}
	m_background = TagBackground::fromJson(root.value("background").toObject());
	m_tuning = TasteTuning::fromJson(root.value("tuning").toObject());
	pruneSeen();
	const auto records = root.value("hiddenItems").toObject();
	for (auto it = records.constBegin(); it != records.constEnd(); ++it) {
		const auto record = it.value().toObject();
		if (m_hiddenSet.contains(it.key()) && record.value("image").isObject()) {
			QStringList penalized;
			for (const auto &tag : record.value("penalized").toArray()) {
				penalized.append(tag.toString());
			}
			QHash<QString, int> tuned;
			const auto tunedJson = record.value("tuned").toObject();
			for (auto tag = tunedJson.constBegin(); tag != tunedJson.constEnd(); ++tag) {
				tuned.insert(tag.key(), tag.value().toInt());
			}
			m_hiddenRecords.insert(it.key(), {record.value("image").toObject(), penalized, record.value("at").toString(), tuned});
		}
	}
	const auto feedback = root.value("feedback").toObject();
	for (auto it = feedback.constBegin(); it != feedback.constEnd() && m_feedback.size() < MaxFeedback; ++it) {
		const auto values = it.value().toArray();
		const double shown = values.at(0).toDouble(), rated = values.at(1).toDouble();
		if (shown >= 0 && rated >= 0) {
			m_feedback.insert(it.key(), {shown, rated});
		}
	}
	const auto tagFb = root.value("tagFeedback").toObject();
	for (auto it = tagFb.constBegin(); it != tagFb.constEnd() && m_tagFeedback.size() < MaxFeedback; ++it) {
		const auto values = it.value().toArray();
		const double shown = values.at(0).toDouble(), rated = values.at(1).toDouble();
		if (shown >= 0 && rated >= 0) {
			m_tagFeedback.insert(it.key(), {shown, rated});
		}
	}
	m_visualModel.loadNegatives(
		VisualTasteModel::cachePath(m_profile->getPath()),
		LibraryImageEncoder::modelId(),
		LibraryImageEncoder::modelSha256(),
		LibraryImageEncoder::embeddingSize()
	);
}

bool DiscoveryFeed::isSeen(const QString &key) const
{
	// "Never" also covers pictures recorded before the setting changed and pictures shown since.
	if (m_tuning.seenHours <= 0) {
		return m_seenForever.contains(key) || m_seen.contains(key);
	}
	const auto it = m_seen.constFind(key);
	return it != m_seen.constEnd() && *it + qint64(m_tuning.seenHours) * 3600 > QDateTime::currentSecsSinceEpoch();
}

int DiscoveryFeed::seenCount() const
{
	int count = 0;
	const bool never = m_tuning.seenHours <= 0;
	for (auto it = m_seen.constBegin(); it != m_seen.constEnd(); ++it) {
		// With "Never" the timed records are also in the permanent set, counted below.
		if (!it.key().startsWith(Md5Prefix) && !(never && m_seenForever.contains(it.key()))) {
			++count;
		}
	}
	// The permanent set stores plain keys and md5 aliases together; aliases start with "md5:" too.
	if (never) {
		for (auto it = m_seenForever.constBegin(); it != m_seenForever.constEnd(); ++it) {
			if (!it->startsWith(Md5Prefix)) {
				++count;
			}
		}
	}
	return count;
}

QString DiscoveryFeed::repeatHint() const
{
	if (m_tuning.seenHours <= 0) {
		return tr("Pictures you have seen never come back (change that in Tune taste).");
	}
	return tr("Seen pictures come back after %n hour(s).", "", m_tuning.seenHours);
}

QString DiscoveryFeed::seenForeverPath() const
{
	return QFileInfo(statePath(m_profile->getPath())).dir().filePath(QStringLiteral("discover-seen.txt"));
}

void DiscoveryFeed::appendSeenForever(const QStringList &keys) const
{
	if (keys.isEmpty()) {
		return;
	}
	const QString path = seenForeverPath();
	if (!ensureFileParent(path)) {
		return;
	}
	QFile file(path);
	if (!file.open(QIODevice::Append | QIODevice::Text)) {
		log(QStringLiteral("Discover: could not remember %1 seen picture(s) in `%2`").arg(keys.size()).arg(path), Logger::Warning);
		return;
	}
	for (const QString &key : keys) {
		file.write(key.toUtf8());
		file.write("\n");
	}
}

bool DiscoveryFeed::forgetSeenForever(const QStringList &keys)
{
	QStringList present;
	for (const QString &key : std::as_const(keys)) {
		if (m_seenForever.contains(key)) {
			present.append(key);
		}
	}
	if (present.isEmpty()) {
		return true;
	}
	// Build the new history first: a picture only leaves the set once the file really changed, so a failed
	// write cannot make the user believe a restored picture will stay restored after a restart.
	const QSet<QString> dropped(present.cbegin(), present.cend());
	QStringList lines;
	for (auto it = m_seenForever.cbegin(); it != m_seenForever.cend(); ++it) {
		if (!dropped.contains(*it)) {
			lines.append(*it);
		}
	}
	lines.sort();
	const QString path = seenForeverPath();
	if (!ensureFileParent(path) || !safeWriteFile(path, (lines.join('\n') + '\n').toUtf8())) {
		log(QStringLiteral("Discover: could not update `%1`; the picture stays in the seen history").arg(path), Logger::Warning);
		emit statusChanged(tr("Could not update the seen history: the picture stays hidden after a restart."));
		return false;
	}
	for (const QString &key : std::as_const(present)) {
		m_seenForever.remove(key);
	}
	return true;
}

void DiscoveryFeed::resetSeen()
{
	// The deliberate reset the setting promises: forget both the timed window and the permanent set.
	m_seen.clear();
	m_seenForever.clear();
	m_pendingSeen.clear();
	m_shownMd5.clear();
	QFile::remove(seenForeverPath());
	saveState();
	emit statusChanged(tr("Discover forgot every picture it showed; the feed starts fresh."));
}

int DiscoveryFeed::resetTagPreferences()
{
	// The old tag-only engine rewarded piling up More and Less; a visual-first feed does better when the
	// preferences it inherited go back to Auto. Never is a hard block the user set on purpose, so it stays.
	int cleared = 0;
	for (auto it = m_tuning.tags.begin(); it != m_tuning.tags.end();) {
		if (it.value() == TasteTuning::Never) {
			++it;
			continue;
		}
		it = m_tuning.tags.erase(it);
		++cleared;
	}
	m_tasteDirty = true;
	saveState();
	emit statusChanged(cleared > 0
		? tr("%n tag preference(s) went back to Auto; tags you set to Never stay blocked.", "", cleared)
		: tr("No tag preference was left to reset; tags you set to Never stay blocked."));
	return cleared;
}

int DiscoveryFeed::resetTaste()
{
	// A fresh start for the taste: the sampled source frequencies, the click-through counts and the
	// penalties hiding taught are what the new visual engine has to compete with, so they go. Explicit
	// dislikes (Less, Never) and the Library ratings stay: those are the user's own statements.
	int cleared = 0;
	for (auto it = m_tuning.tags.begin(); it != m_tuning.tags.end();) {
		if (it.value() == TasteTuning::Never || it.value() == TasteTuning::Less) {
			++it;
			continue;
		}
		it = m_tuning.tags.erase(it);
		++cleared;
	}
	m_background = TagBackground();
	m_backgroundChanged = false;
	m_feedback.clear();
	m_tagFeedback.clear();
	m_dislikedTags.clear();
	for (auto &record : m_hiddenRecords) {
		record.penalized.clear();
		record.tuned.clear();
	}
	m_visualModel.clearNegatives();
	m_tasteDirty = true;
	saveState();
	emit statusChanged(tr("Discover started the taste over; tags you marked Less or Never stay, and your Library ratings are untouched."));
	return cleared;
}

void DiscoveryFeed::pruneSeen()
{
	// Past the window a picture may come back; with "never" nothing may come back at all.
	const qint64 now = QDateTime::currentSecsSinceEpoch();
	if (m_tuning.seenHours <= 0) {
		// Copy the timed records into the permanent set, so the size cap below cannot make anything come back.
		// The times stay too: switching back to a timed window must not bring back what was seen minutes ago.
		QStringList moved;
		for (auto it = m_seen.constBegin(); it != m_seen.constEnd(); ++it) {
			if (!m_seenForever.contains(it.key())) {
				m_seenForever.insert(it.key());
				moved.append(it.key());
			}
		}
		appendSeenForever(moved);
	} else {
		for (auto it = m_seen.begin(); it != m_seen.end();) {
			it = *it + qint64(m_tuning.seenHours) * 3600 <= now ? m_seen.erase(it) : std::next(it);
		}
	}
	if (m_seen.size() > MaxSeen) {
		QList<qint64> times = m_seen.values();
		std::nth_element(times.begin(), times.begin() + (times.size() - MaxSeen), times.end());
		const qint64 cutoff = times.at(times.size() - MaxSeen);
		for (auto it = m_seen.begin(); it != m_seen.end();) {
			it = *it < cutoff ? m_seen.erase(it) : std::next(it);
		}
	}
}

void DiscoveryFeed::saveState() const
{
	QJsonObject disliked;
	for (auto it = m_dislikedTags.constBegin(); it != m_dislikedTags.constEnd(); ++it) {
		disliked.insert(it.key(), it.value());
	}
	// Keep the most-shown searches; the rest carry too little evidence to matter.
	QList<QPair<double, QString>> shown;
	for (auto it = m_feedback.constBegin(); it != m_feedback.constEnd(); ++it) {
		shown.append({it->shown + it->rated, it.key()});
	}
	std::sort(shown.begin(), shown.end(), [](const auto &left, const auto &right) { return left.first > right.first; });
	QJsonObject feedback;
	for (const auto &entry : shown.mid(0, MaxFeedback)) {
		const auto &value = m_feedback[entry.second];
		feedback.insert(entry.second, QJsonArray {value.shown, value.rated});
	}
	QJsonObject records;
	for (auto it = m_hiddenRecords.constBegin(); it != m_hiddenRecords.constEnd(); ++it) {
		QJsonObject record {{"image", it->image}, {"penalized", QJsonArray::fromStringList(it->penalized)}, {"at", it->at}};
		if (!it->tuned.isEmpty()) {
			QJsonObject tuned;
			for (auto tag = it->tuned.constBegin(); tag != it->tuned.constEnd(); ++tag) {
				tuned.insert(tag.key(), tag.value());
			}
			record.insert("tuned", tuned);
		}
		records.insert(it.key(), record);
	}
	QJsonObject seenAt;
	for (auto it = m_seen.constBegin(); it != m_seen.constEnd(); ++it) {
		seenAt.insert(it.key(), double(it.value()));
	}
	QList<QPair<double, QString>> tagShown;
	for (auto it = m_tagFeedback.constBegin(); it != m_tagFeedback.constEnd(); ++it) {
		tagShown.append({it->shown + it->rated, it.key()});
	}
	std::sort(tagShown.begin(), tagShown.end(), [](const auto &left, const auto &right) { return left.first > right.first; });
	QJsonObject tagFeedbackJson;
	for (const auto &entry : tagShown.mid(0, MaxFeedback)) {
		const auto &value = m_tagFeedback[entry.second];
		tagFeedbackJson.insert(entry.second, QJsonArray {value.shown, value.rated});
	}
	const QJsonObject root {
		{"version", 3},
		{"seenAt", seenAt},
		{"hidden", QJsonArray::fromStringList(m_hidden)},
		{"hiddenItems", records},
		{"disliked", disliked},
		{"tuning", m_tuning.toJson()},
		{"background", m_background.toJson()},
		{"feedback", feedback},
		{"tagFeedback", tagFeedbackJson},
	};
	const QString path = statePath(m_profile->getPath());
	if (ensureFileParent(path)) {
		safeWriteFile(path, QJsonDocument(root).toJson(QJsonDocument::Compact));
	}
	const QString negPath = VisualTasteModel::cachePath(m_profile->getPath());
	if (!m_visualModel.negatives().isEmpty() || QFileInfo::exists(negPath)) {
		m_visualModel.saveNegatives(negPath, LibraryImageEncoder::modelId(), LibraryImageEncoder::modelSha256(), LibraryImageEncoder::embeddingSize());
	}
}

void DiscoveryFeed::setScope(qint64 collection)
{
	if (collection != m_scope) {
		m_scope = collection;
		m_tasteDirty = true;
	}
}

qint64 DiscoveryFeed::scope() const { return m_scope; }
bool DiscoveryFeed::isBusy() const { return m_busy; }
int DiscoveryFeed::dismissedCount() const { return int(m_hidden.size()); }

void DiscoveryFeed::setVisualEnabled(bool enabled)
{
	m_visualEnabled = enabled;
	const QString model = LibraryImageEncoder::modelPath(m_profile->getPath());
	const bool usable = enabled && QFileInfo(model).size() == LibraryImageEncoder::modelSize();
	if (usable && m_encoder == nullptr) {
		m_encoder = new VisualEncoder(model, {}, this);
		connect(m_encoder, &VisualEncoder::encoded, this, &DiscoveryFeed::encoded);
		connect(m_encoder, &VisualEncoder::failed, this, [this](const QString &key) { candidateDone(key); });
	} else if (!usable && m_encoder != nullptr) {
		delete m_encoder;
		m_encoder = nullptr;
	}
	m_tasteDirty = true;
}

bool DiscoveryFeed::visualActive() const
{
	return m_encoder != nullptr && (m_visualModel.isActive() || !m_seedVector.isEmpty());
}

int DiscoveryFeed::maxShownCache() { return MaxShownCache; }
int DiscoveryFeed::maxFingerprintCache() { return MaxFingerprintCache; }

void DiscoveryFeed::setSeedPicture(const QString &key, const QSharedPointer<Image> &image, const QVector<float> &vector)
{
	m_seedKey = key;
	m_seedImage = image;
	m_seedTags.clear();
	m_seedTagSet.clear();
	if (image) {
		for (const QString &raw : image->tagsString()) {
			const QString norm = TasteProfile::normalize(raw);
			if (!norm.isEmpty() && !TasteProfile::isMetaTag(norm) && !m_seedTagSet.contains(norm)) {
				m_seedTagSet.insert(norm);
				m_seedTags.append(norm);
			}
		}
	}
	if (!vector.isEmpty()) {
		m_seedVector = vector;
	} else if (!key.isEmpty() && m_shownVectors.contains(key)) {
		m_seedVector = m_shownVectors.value(key);
	} else if (!key.isEmpty() && m_recommendations != nullptr) {
		m_seedVector = m_recommendations->vectors().value(key);
	} else {
		m_seedVector.clear();
	}
	emit seedChanged();
}

void DiscoveryFeed::clearSeedPicture()
{
	if (!hasSeedPicture()) {
		return;
	}
	m_seedKey.clear();
	m_seedImage.reset();
	m_seedTags.clear();
	m_seedTagSet.clear();
	m_seedVector.clear();
	emit seedChanged();
}

bool DiscoveryFeed::hasSeedPicture() const
{
	return !m_seedKey.isEmpty() || m_seedImage != nullptr || !m_seedVector.isEmpty();
}

QString DiscoveryFeed::seedLabel() const
{
	if (!m_seedImage) {
		return m_seedKey;
	}
	const QString artist = primaryArtist(m_seedImage, m_taste);
	if (!artist.isEmpty()) {
		return QString(artist).replace('_', ' ');
	}
	QStringList summary;
	for (const QString &tag : m_seedTags) {
		if (!TasteProfile::isMetaTag(tag) && summary.size() < 3) {
			summary.append(QString(tag).replace('_', ' '));
		}
	}
	if (!summary.isEmpty()) {
		return summary.join(QStringLiteral(", "));
	}
	return m_seedImage->id() > 0 ? tr("Picture #%1").arg(m_seedImage->id()) : m_seedKey;
}

QSharedPointer<Image> DiscoveryFeed::seedImage() const
{
	return m_seedImage;
}

const TasteProfile &DiscoveryFeed::taste()
{
	if (m_tasteDirty) {
		rebuildTaste();
	}
	return m_taste;
}

void DiscoveryFeed::rebuildTaste()
{
	m_tasteDirty = false;
	// Tags the user blacklisted are taste evidence too. Ranking them down keeps searches and candidates out
	// of topics already filtered, without hiding anything the blacklist does not already hide.
	QHash<QString, double> disliked = m_dislikedTags;
	for (const QString &line : m_profile->getBlacklist().toString().split('\n', Qt::SkipEmptyParts)) {
		// Only single-tag lines: a line of several tags is an AND filter whose parts alone mean something else.
		const QStringList parts = line.split(' ', Qt::SkipEmptyParts);
		if (parts.size() != 1) {
			continue;
		}
		const QString name = TasteProfile::normalize(parts.first());
		if (!name.isEmpty() && !name.contains(':') && !name.contains('/') && !name.contains('*') && !disliked.contains(name)) {
			disliked.insert(name, 2);
		}
	}
	m_taste = TasteProfile::build(m_profile->library()->ratedEntries(m_scope), disliked, QDateTime::currentDateTimeUtc(), m_background, m_tuning, m_tagFeedback);

	QList<VisualSeed> visualSeeds;
	QList<QVector<float>> backgroundVecs;
	if (m_encoder != nullptr && m_recommendations != nullptr) {
		const auto &vectors = m_recommendations->vectors();
		const auto &weights = m_taste.seedWeights();
		const int expectedDim = LibraryImageEncoder::embeddingSize();
		for (auto it = vectors.constBegin(); it != vectors.constEnd(); ++it) {
			if (it.value().size() != expectedDim) {
				continue;
			}
			const double w = weights.value(it.key(), 0.0);
			if (w > 0) {
				visualSeeds.append({it.key(), it.value(), w});
			} else {
				backgroundVecs.append(it.value());
			}
		}
	}
	m_visualModel.setPositives(visualSeeds);
	m_visualModel.setBackground(backgroundVecs);
	m_visualModel.fit();
}

QSharedPointer<Image> DiscoveryFeed::image(const QString &key) const
{
	return m_shown.value(key);
}

bool DiscoveryFeed::isHidden(const QString &key) const
{
	return m_hiddenSet.contains(key);
}

QString DiscoveryFeed::neverShown(const QStringList &tags) const
{
	for (const QString &tag : tags) {
		if (m_tuning.tags.value(TasteProfile::normalize(tag)) == TasteTuning::Never) {
			return tag;
		}
	}
	return {};
}

void DiscoveryFeed::dismiss(const QString &key, const QStringList &tags, bool never, const QSharedPointer<Image> &picture, bool persist)
{
	if (!m_hiddenSet.contains(key)) {
		m_hidden.append(key);
		m_hiddenSet.insert(key);
		while (m_hidden.size() > MaxHidden) {
			const QString oldest = m_hidden.takeFirst();
			m_hiddenSet.remove(oldest);
			m_hiddenRecords.remove(oldest);
		}
	}
	HiddenRecord record;
	record.at = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
	if (const auto image = picture ? picture : m_shown.value(key)) {
		image->write(record.image);
		if (tags.isEmpty()) {
			for (const QString &tag : image->tagsString()) {
				const QString name = TasteProfile::normalize(tag);
				if (!name.isEmpty() && !record.penalized.contains(name)) {
					m_dislikedTags[name] += 1;
					record.penalized.append(name);
				}
			}
		}
	}
	// The user named what they do not want: only those tags are affected. What each tag was before is kept,
	// so showing the picture again from Hidden pictures takes the preference back too.
	for (const QString &tag : tags) {
		const QString name = TasteProfile::normalize(tag);
		if (!name.isEmpty()) {
			if (!record.tuned.contains(name)) {
				record.tuned.insert(name, m_tuning.tags.value(name, 0));
			}
			m_tuning.tags.insert(name, never ? TasteTuning::Never : TasteTuning::Less);
		}
	}
	if (!record.image.isEmpty()) {
		m_hiddenRecords.insert(key, record);
		if (m_hiddenRecords.size() > MaxHiddenRecords) {
			for (const QString &hidden : std::as_const(m_hidden)) {
				if (m_hiddenRecords.remove(hidden) > 0) {
					break;
				}
			}
		}
	}
	// Hiding is stronger than scrolling past.
	for (const QString &tag : m_shownQueries.value(key)) {
		m_feedback[tag].shown += 2;
	}
	if (m_shownVectors.contains(key)) {
		m_visualModel.addNegative({key, m_shownVectors.value(key), 2.5, true, QDateTime::currentSecsSinceEpoch()});
	}
	m_tasteDirty = true;
	if (persist) {
		saveState();
	}
}

void DiscoveryFeed::resetDismissed()
{
	m_hidden.clear();
	m_hiddenSet.clear();
	m_hiddenRecords.clear();
	m_dislikedTags.clear();
	m_visualModel.clearStrongNegatives();
	m_tasteDirty = true;
	saveState();
}

QList<HiddenPicture> DiscoveryFeed::hiddenPictures() const
{
	QList<HiddenPicture> result;
	for (auto it = m_hidden.crbegin(); it != m_hidden.crend(); ++it) {
		const auto record = m_hiddenRecords.constFind(*it);
		if (record == m_hiddenRecords.cend()) {
			continue;
		}
		auto image = QSharedPointer<Image>::create(m_profile);
		if (image->read(record->image, m_profile->getSites())) {
			result.append({*it, image, QDateTime::fromString(record->at, Qt::ISODateWithMs)});
		}
	}
	return result;
}

QStringList DiscoveryFeed::legacyHidden() const
{
	QStringList result;
	for (const QString &key : m_hidden) {
		if (!m_hiddenRecords.contains(key)) {
			result.append(key);
		}
	}
	return result;
}

void DiscoveryFeed::restore(const QStringList &keys)
{
	for (const QString &key : keys) {
		if (!m_hiddenSet.contains(key)) {
			continue;
		}
		const HiddenRecord record = m_hiddenRecords.value(key);
		// With "Never" the key is in the permanent set instead, and would otherwise stay blocked.
		QStringList forgotten {key};
		const QString md5 = record.image.value("md5").toString().toLower();
		if (!md5.isEmpty()) {
			forgotten.append(Md5Prefix + md5);
		}
		if (!forgetSeenForever(forgotten)) {
			// The history could not be rewritten, so the picture stays hidden and the user can try again.
			continue;
		}
		m_hiddenSet.remove(key);
		m_hidden.removeAll(key);
		m_hiddenRecords.remove(key);
		for (const QString &tag : record.penalized) {
			auto it = m_dislikedTags.find(tag);
			if (it != m_dislikedTags.end() && (*it -= 1) <= 0) {
				m_dislikedTags.erase(it);
			}
		}
		// A preference hiding this picture set is taken back, unless the user has changed that tag since.
		for (auto tag = record.tuned.constBegin(); tag != record.tuned.constEnd(); ++tag) {
			const int current = m_tuning.tags.value(tag.key(), 0);
			if (current == TasteTuning::Never || current == TasteTuning::Less) {
				if (tag.value() == 0) {
					m_tuning.tags.remove(tag.key());
				} else {
					m_tuning.tags.insert(tag.key(), tag.value());
				}
			}
		}
		m_seen.remove(key);
		if (!md5.isEmpty()) {
			m_seen.remove(Md5Prefix + md5); // Another source's copy is recognized by this alias.
		}
		// Restored before the next batch flushed it: it must not be marked seen behind the user's back.
		m_pendingSeen.removeIf([&key](const PendingSeen &pending) { return pending.key == key; });
		m_visualModel.removeNegative(key);
	}
	m_tasteDirty = true;
	saveState();
}

const TasteTuning &DiscoveryFeed::tuning() const { return m_tuning; }

void DiscoveryFeed::setTuning(const TasteTuning &tuning)
{
	m_tuning = tuning;
	m_tasteDirty = true;
	saveState();
}

void DiscoveryFeed::setBusy(bool busy)
{
	if (busy != m_busy) {
		m_busy = busy;
		emit busyChanged(busy);
	}
}

void DiscoveryFeed::cancel()
{
	m_timeout->stop();
	m_pulse->stop();
	const auto pages = m_pages.keys();
	m_pages.clear();
	m_detached.clear();
	m_batchPages.clear();
	for (auto *page : pages) {
		disconnect(page, nullptr, this, nullptr);
		page->abort();
		page->abortTags();
		page->deleteLater();
	}
	for (const auto &loader : m_loaders) {
		if (loader) {
			disconnect(loader, nullptr, this, nullptr);
			loader->abort();
			loader->deleteLater();
		}
	}
	m_loaders.clear();
	m_previewQueue.clear();
	m_candidates.clear();
	m_groups.clear();
	setBusy(false);
}

void DiscoveryFeed::setPaused(bool paused)
{
	m_paused = paused;
	if (paused && m_busy) {
		finishBatch(End::Interrupted); // Shows what is ready and aborts the rest, so searches do not queue behind Discover.
	} else if (paused) {
		// Requests an earlier round let go of would spend the sources' rate limits behind the user's searches too.
		for (auto *page : m_pages.keys()) {
			dropPage(page, false);
		}
	}
}

void DiscoveryFeed::beginRound()
{
	m_lateRound = false;
	m_failedSources.clear();
	m_batchEmitted = 0;
	m_batchVisual = 0;
	m_roundFinished = 0;
	m_roundClock.start();
	setBusy(true);
	emit statusChanged(tr("Finding pictures you'll like…"));
	m_timeout->start(m_timing.round);
	m_pulse->start();
}

void DiscoveryFeed::restSource(const QString &website, const QString &name)
{
	if (!m_failedSources.contains(name)) {
		m_failedSources.append(name);
	}
	// Leave a source that just failed alone for a while: retrying it every batch burns its rate
	// limit and leaves searches nothing to work with.
	m_backoff.insert(website, QDateTime::currentSecsSinceEpoch() + SourceBackoff);
}

void DiscoveryFeed::dropPage(Page *page, bool rest)
{
	if (!m_pages.contains(page)) {
		return;
	}
	const QString signature = m_pages.take(page);
	m_detached.remove(page);
	disconnect(page, nullptr, this, nullptr);
	if (rest) {
		restSource(signature.section('|', 0, 0), page->site()->name());
	}
	page->abort();
	page->abortTags();
	page->deleteLater();
	// The page was asked for but never shown: it is asked again instead of being skipped.
	if (m_batchPages.contains(signature)) {
		m_nextPage.insert(signature, m_batchPages.value(signature));
		m_exhausted.remove(signature);
	}
}

void DiscoveryFeed::restart()
{
	cancel();
	m_seed = QRandomGenerator::global()->generate();
	m_batch = 0;
	m_emptyBatches = 0;
	// Newest-post samples keep paging so a refresh does not count the same posts twice.
	for (auto it = m_nextPage.begin(); it != m_nextPage.end();) {
		it = it.key().endsWith('|') ? std::next(it) : m_nextPage.erase(it);
	}
	m_exhausted.clear();
	m_backoff.clear(); // A refresh is the user asking again now.
	m_unsampleable.clear();
	m_shown.clear();
	m_shownOrder.clear();
	m_shownVectors.clear();
	m_shownQueries.clear();
	m_shownFingerprints.clear();
	m_fingerprintBuckets.clear();
	m_shownMd5.clear();
	m_tasteDirty = true;
}

bool DiscoveryFeed::isShownFingerprintDuplicate(const ImageFingerprint &fp) const
{
	if (!fp.valid) {
		return false;
	}
	const auto bins = fingerprintBins(fp);
	for (int da = -1; da <= 1; ++da) {
		for (int dl = -1; dl <= 1; ++dl) {
			const auto bucket = m_fingerprintBuckets.value(fingerprintBucketKey(bins.first + da, bins.second + dl));
			for (int idx : bucket) {
				if (idx >= 0 && idx < m_shownFingerprints.size() && fp.sameImage(m_shownFingerprints[idx])) {
					return true;
				}
			}
		}
	}
	return false;
}

void DiscoveryFeed::rebuildFingerprintBuckets()
{
	m_fingerprintBuckets.clear();
	for (int i = 0; i < m_shownFingerprints.size(); ++i) {
		if (!m_shownFingerprints[i].valid) {
			continue;
		}
		const auto bins = fingerprintBins(m_shownFingerprints[i]);
		m_fingerprintBuckets[fingerprintBucketKey(bins.first, bins.second)].append(i);
	}
}

void DiscoveryFeed::recordShownFingerprint(const ImageFingerprint &fp)
{
	if (!fp.valid) {
		return;
	}
	const int idx = int(m_shownFingerprints.size());
	m_shownFingerprints.append(fp);
	const auto bins = fingerprintBins(fp);
	m_fingerprintBuckets[fingerprintBucketKey(bins.first, bins.second)].append(idx);
	if (m_shownFingerprints.size() > MaxFingerprintCache) {
		m_shownFingerprints = m_shownFingerprints.mid(m_shownFingerprints.size() - MaxFingerprintCache);
		rebuildFingerprintBuckets();
	}
}

void DiscoveryFeed::recordShownImage(const QString &key, const QSharedPointer<Image> &image, const QVector<float> &vector)
{
	if (!m_shown.contains(key)) {
		m_shownOrder.append(key);
	}
	m_shown.insert(key, image);
	if (!vector.isEmpty()) {
		m_shownVectors.insert(key, vector);
	}
	while (m_shownOrder.size() > MaxShownCache) {
		const QString oldest = m_shownOrder.takeFirst();
		m_shown.remove(oldest);
		m_shownVectors.remove(oldest);
	}
}

void DiscoveryFeed::fetchMore()
{
	if (m_busy || m_paused) {
		return;
	}
	// The shown batch counts as seen only now that the next one is asked for: pictures merely loaded
	// (not looked through) keep their place in the repeat window instead of disappearing for good.
	if (!m_pendingSeen.isEmpty()) {
		const qint64 now = QDateTime::currentSecsSinceEpoch();
		for (const auto &pending : std::as_const(m_pendingSeen)) {
			m_seen.insert(pending.key, now);
			if (!pending.md5.isEmpty()) {
				m_seen.insert(Md5Prefix + pending.md5, now);
			}
			const auto img = m_shown.value(pending.key);
			const bool skipped = !m_credited.contains(pending.key) && !m_hiddenSet.contains(pending.key)
				&& (!img || !m_profile->library()->isRated(*img));
			if (skipped) {
				for (const QString &tag : pending.tags) {
					m_tagFeedback[tag].shown += 1;
				}
				if (m_shownVectors.contains(pending.key)) {
					m_visualModel.addNegative({pending.key, m_shownVectors.value(pending.key), 0.20, false, now});
					m_tasteDirty = true;
				}
			}
		}
		m_pendingSeen.clear();
		pruneSeen();
	}
	if (m_tasteDirty) {
		rebuildTaste();
	}
	QStringList sources;
	const auto &sites = m_profile->getSites();
	for (const QString &source : SiteMirrors::unique(m_profile->getSettings()->value("sites").toStringList())) {
		if (sites.contains(source)) {
			sources.append(source);
		}
	}
	if (sources.isEmpty()) {
		emit statusChanged(tr("Choose image sources in a search tab, then come back to Discover."));
		return;
	}
	// Sources resting after a failure take no part in this batch: a search picked for one of them would
	// only be skipped below, and could leave the batch with nothing to ask while other sources answer.
	const qint64 backoffNow = QDateTime::currentSecsSinceEpoch();
	QStringList resting;
	for (auto it = sources.begin(); it != sources.end();) {
		if (m_backoff.value(*it, 0) > backoffNow) {
			resting.append(sites.value(*it)->name());
			it = sources.erase(it);
		} else {
			++it;
		}
	}
	if (sources.isEmpty()) {
		emit statusChanged(tr("%1 did not respond. Discover asks again in a few minutes; Refresh asks now.").arg(resting.join(", ")));
		return;
	}
	// A source that still owes an answer gets no second request on top, and one inside a rate-limit wait
	// would only queue this round behind that wait: the round is asked of the sources that can answer now.
	QSet<QString> answering;
	for (auto it = m_pages.constBegin(); it != m_pages.constEnd(); ++it) {
		answering.insert(it.value().section('|', 0, 0));
	}
	QStringList ready;
	QStringList limited;
	for (const QString &source : std::as_const(sources)) {
		if (answering.contains(source)) {
			continue;
		}
		if (sites.value(source)->rateLimitRemaining() > 0) {
			limited.append(sites.value(source)->name());
		} else {
			ready.append(source);
		}
	}
	if (ready.isEmpty() && !m_pages.isEmpty()) {
		// Nothing else to ask: this round waits for the answers that are still on their way.
		m_detached.clear();
		beginRound();
		return;
	}
	if (!ready.isEmpty()) {
		sources = ready; // Otherwise every source is in a rate-limit wait; its requests wait that out themselves.
	}

	const quint32 batchSeed = m_seed + quint32(m_batch) * 7919u;
	QRandomGenerator rng(batchSeed);
	const int wanted = m_taste.isEmpty() ? std::min<int>(BatchQueries, int(sources.size())) : BatchQueries;
	// Sample newest posts of sources not yet well known, then now and then to follow trends.
	QStringList sampleSources;
	QStringList unsampled;
	for (const QString &source : sources) {
		if (m_unsampleable.value(source, 0) > QDateTime::currentSecsSinceEpoch()) {
			continue;
		}
		// Every selected source is worth knowing: its frequencies tell which of its tags are distinctive,
		// so a taste learned on one site matches the tags the others use too.
		sampleSources.append(source);
		if (m_background.posts(source) < WellSampled) {
			unsampled.append(source);
		}
	}
	if (!unsampled.isEmpty()) {
		// Well-known sources would only spend their rate limit on samples; sources with ratings teach the most.
		std::stable_sort(unsampled.begin(), unsampled.end(), [this](const QString &left, const QString &right) {
			return m_taste.siteWeights().value(left) > m_taste.siteWeights().value(right);
		});
		sampleSources = unsampled;
	}
	const bool seeded = hasSeedPicture();
	if (seeded && m_seedVector.isEmpty() && m_encoder != nullptr && m_seedImage && !m_seedImage->previewImage().isNull()) {
		m_encoder->request(QStringLiteral("__seed__"), m_seedImage->previewImage().toImage());
	}
	const int samples = seeded || m_taste.isEmpty() || sampleSources.isEmpty() ? 0 : (!unsampled.isEmpty() ? std::min<int>(2, int(unsampled.size())) : (m_batch % 3 == 2 ? 1 : 0));
	++m_batch;
	QList<DiscoveryQuery> queries;
	if (!seeded) {
		// Sources with the most ratings and the fewest samples first.
		std::sort(sampleSources.begin(), sampleSources.end(), [this](const QString &left, const QString &right) {
			const auto &weights = m_taste.siteWeights();
			return (m_background.posts(left) + 1) / (weights.value(left) + 0.5) < (m_background.posts(right) + 1) / (weights.value(right) + 0.5);
		});
		for (int i = 0; i < samples; ++i) {
			queries.append({sampleSources[i % sampleSources.size()], {}, tr("New on %1").arg(sampleSources[i % sampleSources.size()])});
		}
		queries.append(m_taste.queries(sources, wanted + 4, batchSeed, m_feedback));
	} else {
		queries.append(m_taste.queriesForSeed(m_seedTags, sources, wanted + 4, batchSeed));
	}
	QHash<QString, int> perSource;
	QList<Page*> asked;
	for (const auto &query : queries) {
		if (asked.size() >= wanted + samples) {
			break;
		}
		const QString signature = query.website + '|' + query.tags.join(' ');
		Site *site = sites.value(query.website);
		if (site == nullptr || !sources.contains(query.website) || m_exhausted.contains(signature) || m_backoff.value(query.website, 0) > backoffNow || perSource.value(query.website) >= MaxPagesPerSource) {
			continue;
		}
		perSource[query.website] += 1;
		// Single tags start at a random early page so refreshes are not always the same posts.
		const int page = m_nextPage.value(signature, query.tags.size() == 1 ? 1 + int(rng.bounded(3u)) : 1);
		m_nextPage.insert(signature, page + 1);
		m_batchPages.insert(signature, page);
		m_queryReasons.insert(signature, query.reason);
		const bool sample = query.tags.isEmpty() && !m_taste.isEmpty();
		log(QStringLiteral("Discover: %1 on %2 (page %3)").arg(query.tags.isEmpty() ? QStringLiteral("newest posts") : query.tags.join(' '), query.website).arg(page), Logger::Info);
		auto *request = new Page(m_profile, site, sites.values(), query.tags, page, sample ? SampleLimit : PageLimit, {}, false, this);
		m_pages.insert(request, signature);
		asked.append(request);
		connect(request, &Page::finishedLoading, this, [this](Page *result) { pageFinished(result, true); });
		connect(request, &Page::failedLoading, this, [this](Page *result) { pageFinished(result, false); });
		// The last resort for a request nothing waits for any more: it cannot stay out forever.
		QTimer::singleShot(m_timing.page, request, [this, request]() {
			if (m_pages.contains(request)) {
				log(QStringLiteral("Discover: %1 did not answer in %2 s, resting it").arg(request->site()->url()).arg(m_timing.page / 1000), Logger::Warning);
				dropPage(request, true);
				finishIfIdle();
			}
		});
	}
	if (asked.isEmpty() && !m_pages.isEmpty()) {
		// These sources have nothing left to ask, but earlier requests are still on their way: wait for those.
		m_detached.clear();
		beginRound();
		return;
	}
	if (asked.isEmpty()) {
		// Nothing could be asked. Sources resting after a failure are not "the end of these topics".
		if (!resting.isEmpty()) {
			emit statusChanged(tr("%1 did not respond. Discover asks again in a few minutes; Refresh asks now.").arg(resting.join(", ")));
		} else if (!ready.isEmpty() && !limited.isEmpty()) {
			// The sources asked have nothing left, but others were only skipped for their rate limit.
			emit statusChanged(tr("%1 is limiting requests for a moment. Scroll again shortly for more.").arg(limited.join(", ")));
		} else {
			emit statusChanged(tr("You've reached the end of these topics (%n picture(s) already seen).", "", seenCount()) + ' ' + repeatHint());
		}
		return;
	}
	beginRound();
	// Requests can fail synchronously from cache; register the whole batch before loading.
	for (auto *page : std::as_const(asked)) {
		page->load();
	}
}

void DiscoveryFeed::pageFinished(Page *page, bool success)
{
	if (!m_pages.contains(page)) {
		return;
	}
	const QString signature = m_pages.take(page);
	// An answer the running round had already let go of says nothing about that round's own requests.
	bool counts = !m_detached.remove(page);
	const QString website = signature.section('|', 0, 0);
	const QStringList queryTags = signature.section('|', 1).split(' ', Qt::SkipEmptyParts);
	disconnect(page, nullptr, this, nullptr);
	QList<Candidate> found;
	if (!success) {
		restSource(website, page->site()->name());
		if (queryTags.isEmpty()) {
			// Do not spend every batch on a source that refuses anonymous listings; a failure can also be momentary
			// (a 429, a dropped connection), so its listing is tried again after a while, not never this session.
			m_unsampleable.insert(website, QDateTime::currentSecsSinceEpoch() + UnsampleableRest);
		}
	} else {
		const auto &images = page->images();
		if (images.isEmpty() || !page->hasNext()) {
			m_exhausted.insert(signature);
		}
		if (queryTags.isEmpty()) {
			// Newest posts are an unbiased sample of the source, so count every one of them.
			for (const auto &source : images) {
				if (source && source->isValid()) {
					m_background.add(website, source->tagsString());
					m_backgroundChanged = true;
				}
			}
		}
		auto *store = m_profile->library();
		QHash<QString, QString> batchMd5;
		for (const auto &candidate : m_candidates) {
			batchMd5.insert(candidate.item.image->md5().toLower(), candidate.item.key);
		}
		for (const auto &source : images) {
			if (!source || !source->isValid() || source->isGallery() || m_taste.blocks(source->tagsString())
				|| !m_profile->getBlacklist().match(source->tokens(m_profile)).isEmpty()) {
				continue;
			}
			// Viewers can outlive this batch; serialization drops the Page ownership.
			QJsonObject json;
			source->write(json);
			auto image = QSharedPointer<Image>::create(m_profile);
			if (!image->read(json, m_profile->getSites())) {
				continue;
			}
			const QString key = LibraryStore::imageKey(*image);
			const QString md5 = image->md5().toLower();
			if (key.isEmpty() || isSeen(key) || (!md5.isEmpty() && isSeen(Md5Prefix + md5)) || m_hiddenSet.contains(key) || m_shown.contains(key) || m_candidates.contains(key)
				|| (!md5.isEmpty() && m_shownMd5.contains(md5)) || (!m_seedKey.isEmpty() && key == m_seedKey)
				|| (m_seedImage && !m_seedImage->md5().isEmpty() && md5 == m_seedImage->md5().toLower())
				|| store->isKnown(*image)) {
				continue;
			}
			if (!md5.isEmpty() && batchMd5.contains(md5)) {
				// The same file from another source: the better tagged copy is the one shown and saved.
				auto other = m_candidates.find(batchMd5.value(md5));
				if (other == m_candidates.end() || other->dropped || other->item.image->tags().size() >= image->tags().size()) {
					continue;
				}
				other->dropped = true;
			}
			if (!md5.isEmpty()) {
				batchMd5.insert(md5, key);
			}
			Candidate candidate;
			candidate.item = {key, image, m_queryReasons.value(signature), 0, false};
			candidate.query = queryTags;
			candidate.signature = signature;
			candidate.tagScore = m_taste.score(image->tagsString());
			found.append(candidate);
		}
	}
	page->deleteLater();

	// Each source streams in on its own; only its most relevant share gets a preview.
	std::stable_sort(found.begin(), found.end(), [](const Candidate &left, const Candidate &right) { return left.tagScore > right.tagScore; });
	if (!m_taste.isEmpty() && queryTags.isEmpty()) {
		found.erase(std::remove_if(found.begin(), found.end(), [](const Candidate &candidate) { return candidate.tagScore <= 0; }), found.end());
		found = found.mid(0, SampleShown);
	} else if (!m_taste.isEmpty() && found.size() > 12) {
		found = found.mid(0, std::max<qsizetype>(12, qsizetype(found.size() * sourceShare(m_tuning.variety))));
	} else if (queryTags.isEmpty()) {
		found = found.mid(0, PageLimit);
	}
	if (!m_busy && !found.isEmpty() && !m_paused) {
		// An answer no round was waiting for any more: its pictures get a short round of their own.
		log(QStringLiteral("Discover: late answer from %1, %2 picture(s) to check").arg(website).arg(found.size()), Logger::Info);
		beginRound();
		m_lateRound = true;
		counts = true;
	}
	m_roundFinished += counts ? 1 : 0;
	if (!found.isEmpty() && m_busy) {
		const int group = m_nextGroup++;
		for (auto &candidate : found) {
			candidate.group = group;
			m_candidates.insert(candidate.item.key, candidate);
			m_groups[group].append(candidate.item.key);
			m_previewQueue.append(candidate.item.key);
		}
		startNextPreview();
	}
	finishIfIdle();
}

void DiscoveryFeed::startNextPreview()
{
	while (m_loaders.size() < ConcurrentPreviews && !m_previewQueue.isEmpty()) {
		const QString key = m_previewQueue.takeFirst();
		if (!m_candidates.contains(key)) {
			continue;
		}
		auto *loader = new ThumbnailLoader(m_candidates[key].item.image, QSize(320, 400), true, this);
		m_loaders.append(loader);
		// Queued: a cached or URL-less preview finishes synchronously inside load().
		connect(loader, &ThumbnailLoader::finished, this, [this, loader, key]() { previewFinished(loader, key); }, Qt::QueuedConnection);
		loader->load();
	}
}

void DiscoveryFeed::previewFinished(ThumbnailLoader *loader, const QString &key)
{
	if (!m_loaders.contains(loader)) {
		return;
	}
	m_loaders.removeAll(loader);
	loader->deleteLater();
	if (m_candidates.contains(key)) {
		auto &candidate = m_candidates[key];
		const QPixmap preview = candidate.item.image->previewImage();
		bool duplicate = preview.isNull() || candidate.dropped;
		if (!duplicate) {
			candidate.fingerprint = ImageFingerprint::fromImage(preview.toImage(), candidate.item.image->size());
			// Exact copies only (other sources, re-encodes): edits and variants are different pictures.
			duplicate = isShownFingerprintDuplicate(candidate.fingerprint);
			for (auto it = m_candidates.begin(); it != m_candidates.end() && !duplicate; ++it) {
				if (it.key() == key || it->dropped || !it->fingerprint.valid || !candidate.fingerprint.sameImage(it->fingerprint)) {
					continue;
				}
				// Re-encoded copy from another source: keep the better tagged one.
				duplicate = it->item.image->tags().size() >= candidate.item.image->tags().size();
				if (!duplicate) {
					it->dropped = true;
				}
			}
			if (!duplicate && !m_profile->library()->sameImageKey(*candidate.item.image, candidate.fingerprint).isEmpty()) {
				log(QStringLiteral("Discover: skipped %1, already in Library").arg(candidate.item.image->pageUrl().toString()), Logger::Debug);
				duplicate = true;
			}
		}
		if (duplicate) {
			candidate.fingerprint = ImageFingerprint(); // The first copy already represents it.
			candidateDone(key);
		} else if (m_encoder != nullptr && (m_visualModel.isActive() || !m_seedVector.isEmpty() || (hasSeedPicture() && m_seedImage && !m_seedImage->previewImage().isNull()))) {
			m_encoder->request(key, preview.toImage());
		} else {
			candidateDone(key);
		}
	}
	startNextPreview();
}

void DiscoveryFeed::encoded(const QString &key, const QVector<float> &vector)
{
	if (key == QLatin1String("__seed__")) {
		m_seedVector = vector;
		return;
	}
	if (m_candidates.contains(key)) {
		auto &candidate = m_candidates[key];
		candidate.vector = vector;
		if (hasSeedPicture() && !m_seedVector.isEmpty()) {
			candidate.visualScore = m_visualModel.scoreSimilarTo(m_seedVector, vector);
		} else if (m_visualModel.isActive()) {
			const VisualMatch match = m_visualModel.score(vector);
			candidate.visualScore = match.score;
			candidate.matchedLibraryKey = match.matchedKey;
		}
	}
	candidateDone(key);
}

void DiscoveryFeed::candidateDone(const QString &key)
{
	if (!m_candidates.contains(key)) {
		return;
	}
	m_candidates[key].done = true;
	finishIfIdle();
}

void DiscoveryFeed::flushPool(bool includeIncomplete)
{
	QList<Candidate> pool;
	for (auto it = m_candidates.constBegin(); it != m_candidates.constEnd(); ++it) {
		const Candidate &candidate = it.value();
		if ((candidate.done || includeIncomplete) && !candidate.dropped && candidate.fingerprint.valid && !candidate.item.image->previewImage().isNull()) {
			pool.append(candidate);
		}
	}
	m_candidates.clear();
	m_groups.clear();
	if (pool.isEmpty()) {
		return;
	}

	const bool seeded = hasSeedPicture();
	QRandomGenerator rng(m_seed ^ quint32(m_batch * 2654435761u));
	for (Candidate &cand : pool) {
		const QStringList tags = cand.item.image->tagsString();
		const double tagCal = seeded ? jaccardSeedOverlap(tags, m_seedTagSet) : m_taste.calibratedScore(tags);
		const double quality = TasteProfile::qualityScore(cand.item.image->value());
		const bool hasVis = cand.visualScore >= 0;
		double combined = 0.0;
		if (seeded) {
			combined = hasVis ? (0.75 * cand.visualScore + 0.20 * tagCal + 0.05 * quality) : (0.90 * tagCal + 0.10 * quality);
		} else if (!m_taste.isEmpty()) {
			combined = hasVis ? (0.60 * cand.visualScore + 0.30 * tagCal + 0.10 * quality) : (0.85 * tagCal + 0.15 * quality);
		} else {
			combined = hasVis ? (0.75 * cand.visualScore + 0.25 * quality) : quality;
		}
		const double tinyTiebreak = rng.generateDouble() * 0.015;
		cand.item.score = std::clamp(combined + tinyTiebreak, 0.0, 1.0);
		cand.item.visual = hasVis;
		cand.item.visualScore = cand.visualScore;
		cand.item.artist = primaryArtist(cand.item.image, m_taste);
		if (!cand.matchedLibraryKey.isEmpty()) {
			const auto matched = m_profile->library()->entry(cand.matchedLibraryKey);
			const QString matchedName = matched.image.value("tags").isNull() ? cand.matchedLibraryKey : matched.image.value("website").toString();
			Q_UNUSED(matchedName);
			cand.item.matchedExample = cand.matchedLibraryKey;
		}
	}
	std::stable_sort(pool.begin(), pool.end(), [](const Candidate &left, const Candidate &right) { return left.item.score > right.item.score; });

	QList<Candidate> chosen;
	if ((!m_taste.isEmpty() || seeded) && pool.size() > 6) {
		const int emitLimit = std::min(MaxEmitPerBatch, std::max(std::min(6, int(pool.size())), int(std::ceil(pool.size() * batchKeepRatio(m_tuning.variety)))));
		const int shortlistSize = std::min(int(pool.size()), std::max(emitLimit, (emitLimit * 3) / 2));
		QList<DiverseCandidate> diverseInput;
		diverseInput.reserve(shortlistSize);
		for (int i = 0; i < shortlistSize; ++i) {
			diverseInput.append({pool[i].item.key, pool[i].item.artist, pool[i].item.score, pool[i].vector});
		}
		const QList<int> indices = VisualTasteModel::selectDiverse(diverseInput, emitLimit, mmrLambda(m_tuning.variety), 2);
		chosen.reserve(indices.size());
		for (int idx : indices) {
			chosen.append(pool[idx]);
		}
	} else {
		chosen = std::move(pool);
	}

	QList<DiscoveryItem> items;
	for (auto &candidate : chosen) {
		if (isShownFingerprintDuplicate(candidate.fingerprint)) {
			continue;
		}
		candidate.item.matches = m_taste.matches(candidate.item.image->tagsString(), 3);
		items.append(candidate.item);
		m_batchVisual += candidate.item.visual ? 1 : 0;
		recordShownImage(candidate.item.key, candidate.item.image, candidate.vector);
		m_shownQueries.insert(candidate.item.key, candidate.query);
		for (const QString &tag : candidate.query) {
			m_feedback[tag].shown += 1;
		}
		recordShownFingerprint(candidate.fingerprint);
		const QString md5 = candidate.item.image->md5().toLower();
		if (!md5.isEmpty()) {
			m_shownMd5.insert(md5);
		}
		QStringList postTags;
		QSet<QString> uniq;
		for (const QString &raw : candidate.item.image->tagsString()) {
			const QString norm = TasteProfile::normalize(raw);
			if (!norm.isEmpty() && !TasteProfile::isMetaTag(norm) && !uniq.contains(norm)) {
				uniq.insert(norm);
				postTags.append(norm);
			}
		}
		m_pendingSeen.append({candidate.item.key, md5, std::move(postTags)});
	}
	pruneSeen();
	if (!items.isEmpty()) {
		m_batchEmitted += int(items.size());
		emit itemsReady(items);
	}
}

void DiscoveryFeed::finishIfIdle()
{
	if (!m_busy) {
		return;
	}
	// One slow source must not hold the whole feed: once something arrived, slow or rate-limited pages detach.
	if (m_roundFinished > 0) {
		const bool settled = m_roundClock.elapsed() >= m_timing.settle;
		for (auto it = m_pages.constBegin(); it != m_pages.constEnd(); ++it) {
			Page *page = it.key();
			if (!m_detached.contains(page) && (settled || page->site()->rateLimitRemaining() > 0)) {
				m_detached.insert(page);
				log(QStringLiteral("Discover: not waiting for %1 (%2); its pictures follow when it answers").arg(page->site()->url(), settled ? QStringLiteral("slow") : QStringLiteral("rate limited")), Logger::Info);
			}
		}
	}
	bool allCandidatesDone = m_previewQueue.isEmpty() && m_loaders.isEmpty();
	if (allCandidatesDone) {
		for (auto it = m_candidates.constBegin(); it != m_candidates.constEnd(); ++it) {
			if (!it->done && !it->dropped) {
				allCandidatesDone = false;
				break;
			}
		}
	}
	if (allCandidatesDone && m_pages.size() == m_detached.size()) {
		finishBatch();
	}
}

bool DiscoveryFeed::hasAnswerableSource() const
{
	const qint64 now = QDateTime::currentSecsSinceEpoch();
	const auto &sites = m_profile->getSites();
	for (const QString &source : SiteMirrors::unique(m_profile->getSettings()->value("sites").toStringList())) {
		if (sites.contains(source) && m_backoff.value(source, 0) <= now) {
			return true;
		}
	}
	return false;
}

void DiscoveryFeed::finishBatch(End end)
{
	const bool interrupted = end == End::Interrupted;
	m_timeout->stop();
	m_pulse->stop();
	if (end != End::Done) {
		// Leaving Discover mid-batch (every start does: the saved tab opens two seconds in), or a round that ran
		// out of time on a preview, must not use up the pages that were asked for but never shown. They are asked
		// again later.
		QSet<QString> unfinished;
		for (const auto &candidate : std::as_const(m_candidates)) {
			if (!candidate.done && !candidate.dropped) {
				unfinished.insert(candidate.signature);
			}
		}
		for (const QString &signature : std::as_const(unfinished)) {
			if (m_batchPages.contains(signature)) {
				m_nextPage.insert(signature, m_batchPages.value(signature));
				m_exhausted.remove(signature);
			}
		}
	}
	// Done: only requests the round let go of are left, and they keep loading. Timed out: the requests still
	// waited for never answered, so their sources rest (asking them again at once made every batch wait the
	// full timeout) and their pages are asked again later. Interrupted: everything stops.
	for (auto *page : m_pages.keys()) {
		if (interrupted || (end == End::TimedOut && !m_detached.contains(page))) {
			dropPage(page, end == End::TimedOut);
		}
	}
	for (const auto &loader : m_loaders) {
		if (loader) {
			disconnect(loader, nullptr, this, nullptr);
			loader->abort();
			loader->deleteLater();
		}
	}
	m_loaders.clear();
	m_previewQueue.clear();
	// Pool all finished candidates of this round (or ready ones on timeout) into one diverse ranked batch.
	flushPool(end != End::Done);
	m_candidates.clear();
	if (m_backgroundChanged) {
		m_backgroundChanged = false;
		m_tasteDirty = true;
	}
	saveState();

	const QString visual = m_encoder == nullptr ? QStringLiteral("off") : (!m_visualModel.isActive() ? QStringLiteral("on, but no rated Library picture is indexed") : QStringLiteral("on, %1 rated pictures in %2 visual clusters").arg(m_visualModel.positiveCount()).arg(m_visualModel.clusters().size()));
	log(QStringLiteral("Discover: batch %1 showed %2 pictures, %3 ranked by look too (local AI %4)").arg(m_batch).arg(m_batchEmitted).arg(m_batchVisual).arg(visual), Logger::Info);
	// A round that only showed a late answer was not asked for: an empty one says nothing about the feed.
	const bool late = m_lateRound;
	m_lateRound = false;
	QString status = m_batchEmitted == 0 && !interrupted && !late ? tr("No new pictures in this batch.") + ' ' + repeatHint() : QString();
	if (!m_failedSources.isEmpty()) {
		status += (status.isEmpty() ? QString() : QStringLiteral(" ")) + tr("%1 did not respond.").arg(m_failedSources.join(", "));
	}
	setBusy(false);
	emit statusChanged(status);
	if (m_batchEmitted > 0) {
		m_emptyBatches = 0;
	} else if (!interrupted && !late && !m_paused && ++m_emptyBatches < 3 && hasAnswerableSource()) {
		// Everything was filtered out: try other topics. A source that failed rests for a few minutes and is
		// skipped by the next batch, so it is not hammered, and it no longer stops the sources that answer.
		QTimer::singleShot(0, this, &DiscoveryFeed::fetchMore);
	}
}
