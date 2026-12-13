#ifndef DISCOVERY_FEED_H
#define DISCOVERY_FEED_H

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QSharedPointer>
#include <QStringList>
#include <QVector>
#include <array>
#include "models/taste-profile.h"
#include "models/visual-taste-model.h"
#include "utils/image-fingerprint.h"


class Image;
class LibraryRecommendations;
class Page;
class Profile;
class QTimer;
class ThumbnailLoader;
class VisualEncoder;

struct DiscoveryItem
{
	QString key;
	QSharedPointer<Image> image;
	QString reason;
	double score = 0;
	bool visual = false;
	QStringList matches;
	double visualScore = -1.0;
	QString matchedExample;
	QString artist;
};

/** A picture hidden with "Not interested", kept so it can be restored. */
struct HiddenPicture
{
	QString key;
	QSharedPointer<Image> image;
	QDateTime hiddenAt;
};

/**
 * Endless, personal picture feed. Each batch searches the selected sources with real tags learned
 * from likes and favorites, drops pictures already rated, hidden, blacklisted, seen or duplicated
 * across sources, optionally ranks previews with the local visual model, and emits the best ones.
 */
class DiscoveryFeed : public QObject
{
	Q_OBJECT

	public:
		DiscoveryFeed(Profile *profile, LibraryRecommendations *recommendations, QObject *parent = nullptr);
		~DiscoveryFeed() override;

		void setScope(qint64 collection);
		qint64 scope() const;
		void setVisualEnabled(bool enabled);
		bool visualActive() const;
		bool visualEnabled() const { return m_visualEnabled; }
		/** Focus Discover on pictures visually and tag-wise similar to one picture ("More like this"). */
		void setSeedPicture(const QString &key, const QSharedPointer<Image> &image, const QVector<float> &vector = {});
		void clearSeedPicture();
		bool hasSeedPicture() const;
		QString seedLabel() const;
		QSharedPointer<Image> seedImage() const;
		void restart();
		void fetchMore();
		void cancel();
		/** While paused (Discover not on screen) no new batch starts and the running one stops, freeing source rate limits. */
		void setPaused(bool paused);
		bool isBusy() const;
		bool lastBatchProductive() const { return m_batchEmitted > 0; }
		const TasteProfile &taste();
		const VisualTasteModel &visualModel() const { return m_visualModel; }
		const TagBackground &background() const { return m_background; }
		const QHash<QString, DiscoveryFeedback> &feedback() const { return m_feedback; }
		const QHash<QString, DiscoveryFeedback> &tagFeedback() const { return m_tagFeedback; }
		QVector<float> cachedVector(const QString &key) const { return m_shownVectors.value(key); }
		static int maxShownCache();
		static int maxFingerprintCache();
		int shownCacheCount() const { return int(m_shown.size()); }
		int fingerprintCacheCount() const { return int(m_shownFingerprints.size()); }
		/** How many hidden pictures carried each tag. */
		const QHash<QString, double> &hiddenTags() const { return m_dislikedTags; }
		QSharedPointer<Image> image(const QString &key) const;
		/**
		 * Hides a picture. Without tags, all its tags count slightly against it; with tags, only those are
		 * turned into "show less" (or "never show") preferences.
		 */
		void dismiss(const QString &key, const QStringList &tags = {}, bool never = false, const QSharedPointer<Image> &image = {}, bool persist = true);
		/** Writes the state now: for callers that dismissed several pictures with `persist` false. */
		void persist() const { saveState(); }
		/** Whether a picture was hidden with "Not interested", here or in a search. */
		bool isHidden(const QString &key) const;
		/** True while a picture shown less than `tuning().seenHours` ago (or ever, with 0 hours) should stay out of the feed. */
		bool isSeen(const QString &key) const;
		/** The first of these tags the user never wants to see, or an empty string. */
		QString neverShown(const QStringList &tags) const;
		void resetDismissed();
		int dismissedCount() const;
		/** Hidden pictures that can be shown again, newest first. */
		QList<HiddenPicture> hiddenPictures() const;
		/** Pictures hidden before 7.19, which kept only their key: no preview or tags to show. */
		QStringList legacyHidden() const;
		/** Shows hidden pictures again and takes back the penalties hiding them added. */
		void restore(const QStringList &keys);
		const TasteTuning &tuning() const;
		void setTuning(const TasteTuning &tuning);
		static QString statePath(const QString &profileDirectory);
		/** Pictures already shown, kept out of the feed until the repeat window ends. */
		int seenCount() const;
		/** When pictures shown before may come back, in words: the cutoff the feed applies. */
		QString repeatHint() const;
		/** Forgets every picture Discover has shown, so the feed starts fresh. */
		void resetSeen();
		/**
		 * Puts every tag preference back to Auto, so the learned taste and the look of the pictures decide again.
		 * Tags the user set to Never stay blocked. Returns how many preferences were cleared.
		 */
		int resetTagPreferences();
		/**
		 * Starts the taste over: forgets the tags sampled from the sources, the click-through counts, the
		 * penalties hiding taught and the visual dislikes, and puts every preference back to Auto except the
		 * tags marked Less or Never. Library ratings are untouched. Returns how many preferences were cleared.
		 */
		int resetTaste();
		/** How long the feed waits, in milliseconds. Only tests change it. */
		struct Timing
		{
			int settle = 2500; // A round with results stops waiting for requests that have been out this long.
			int round = 25000; // No round waits longer: requests still waited for are dropped and their sources rest.
			int page = 45000; // No request may stay out longer, waited for or not.
		};
		void setTiming(const Timing &timing) { m_timing = timing; }

	signals:
		void itemsReady(const QList<DiscoveryItem> &items);
		void busyChanged(bool busy);
		void statusChanged(const QString &status);
		void seedChanged();

	private:
		struct HiddenRecord
		{
			QJsonObject image;
			QStringList penalized;
			QString at;
			// Tag preferences hiding the picture set, with the preference each tag had before (0: none).
			QHash<QString, int> tuned;
		};
		struct Candidate
		{
			DiscoveryItem item;
			QStringList query;
			double tagScore = 0;
			double visualScore = -1;
			QString matchedLibraryKey;
			QVector<float> vector;
			ImageFingerprint fingerprint;
			bool done = false;
			bool dropped = false; // A better tagged copy of the same picture replaced it.
			int group = 0;
			QString signature; // The request (source|tags) that found it.
		};

		void loadState();
		void saveState() const;
		void pruneSeen();
		void appendSeenForever(const QStringList &keys) const;
		bool forgetSeenForever(const QStringList &keys);
		QString seenForeverPath() const;
		void rebuildTaste();
		void pageFinished(Page *page, bool success);
		void flushPool(bool includeIncomplete);
		void finishIfIdle();
		void startNextPreview();
		void previewFinished(ThumbnailLoader *loader, const QString &key);
		void encoded(const QString &key, const QVector<float> &vector);
		void candidateDone(const QString &key);
		void ratingChanged();
		bool isShownFingerprintDuplicate(const ImageFingerprint &fp) const;
		void recordShownFingerprint(const ImageFingerprint &fp);
		void recordShownImage(const QString &key, const QSharedPointer<Image> &image, const QVector<float> &vector);
		void rebuildFingerprintBuckets();
		enum class End
		{
			Done, // Nothing is waited for any more; requests the round let go of keep loading.
			TimedOut, // The requests still waited for are dropped and their sources rest.
			Interrupted, // Discover left the screen: every request stops and is asked again later.
		};
		void finishBatch(End end = End::Done);
		void beginRound();
		/** Stops a request. Its page number is asked again later; `rest` also leaves the source alone for a while. */
		void dropPage(Page *page, bool rest);
		void restSource(const QString &website, const QString &name);
		bool hasAnswerableSource() const;
		void setBusy(bool busy);

		Profile *m_profile;
		LibraryRecommendations *m_recommendations;
		qint64 m_scope = 0;
		bool m_visualEnabled = false;
		VisualEncoder *m_encoder = nullptr;
		TasteProfile m_taste;
		bool m_tasteDirty = true;
		quint32 m_seed = 0;
		int m_batch = 0;
		int m_emptyBatches = 0;
		bool m_busy = false;
		QTimer *m_timeout;

		// Every request still out, with the search (source|tags) it belongs to.
		QHash<Page *, QString> m_pages;
		// Requests the feed no longer waits for (slow, throttled or rate-limited source). They keep loading and
		// show their pictures when they answer; until then their source is not asked again.
		QSet<Page *> m_detached;
		int m_roundFinished = 0;
		QElapsedTimer m_roundClock;
		QTimer *m_pulse;
		Timing m_timing;
		QHash<QString, QString> m_queryReasons;
		QHash<QString, int> m_nextPage;
		// Page last asked for by each search, to ask it again when its request is stopped before it could show anything.
		QHash<QString, int> m_batchPages;
		QSet<QString> m_exhausted;
		QStringList m_failedSources;
		// Source that failed a batch request -> epoch seconds until which Discover skips it.
		QHash<QString, qint64> m_backoff;

		QHash<QString, Candidate> m_candidates;
		QHash<int, QStringList> m_groups;
		int m_nextGroup = 0;
		int m_batchEmitted = 0;
		int m_batchVisual = 0;
		bool m_paused = false;
		QList<QString> m_previewQueue;
		QList<QPointer<ThumbnailLoader>> m_loaders;

		QHash<QString, QSharedPointer<Image>> m_shown;
		QList<QString> m_shownOrder;
		QHash<QString, QVector<float>> m_shownVectors;
		QList<ImageFingerprint> m_shownFingerprints;
		QHash<quint32, QList<int>> m_fingerprintBuckets;
		QSet<QString> m_shownMd5;
		// Pictures already shown: key (and "md5:<md5>" so another source's copy counts too) -> when, in epoch seconds.
		QHash<QString, qint64> m_seen;
		// With "Never", shown pictures move here and to discover-seen.txt: a set has no size cap, so an old
		// picture cannot come back just because the timed map had to forget its oldest entries.
		QSet<QString> m_seenForever;
		struct PendingSeen
		{
			QString key;
			QString md5;
			QStringList tags;
		};
		// Shown but not yet marked seen: they count once the next batch is asked for.
		QList<PendingSeen> m_pendingSeen;
		QStringList m_hidden;
		QSet<QString> m_hiddenSet;
		QHash<QString, HiddenRecord> m_hiddenRecords;
		TasteTuning m_tuning;
		QHash<QString, double> m_dislikedTags;
		TagBackground m_background;
		bool m_backgroundChanged = false;
		QHash<QString, DiscoveryFeedback> m_feedback;
		QHash<QString, DiscoveryFeedback> m_tagFeedback;
		QHash<QString, QStringList> m_shownQueries;
		QSet<QString> m_credited;
		// Source whose newest-posts listing failed -> epoch seconds until which it is not sampled again.
		QHash<QString, qint64> m_unsampleable;
		// The running round was started by an answer the previous round had let go of.
		bool m_lateRound = false;
		VisualTasteModel m_visualModel;
		QString m_seedKey;
		QSharedPointer<Image> m_seedImage;
		QStringList m_seedTags;
		QSet<QString> m_seedTagSet;
		QVector<float> m_seedVector;
};

#endif // DISCOVERY_FEED_H
