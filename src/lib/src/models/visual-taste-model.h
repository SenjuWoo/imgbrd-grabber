#ifndef VISUAL_TASTE_MODEL_H
#define VISUAL_TASTE_MODEL_H

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

struct VisualSeed
{
	QString key;
	QVector<float> vector;
	double weight = 1.0;
};

struct VisualNegative
{
	QString key;
	QVector<float> vector;
	double weight = 1.0;
	bool strong = false;
	qint64 timestamp = 0;
};

struct VisualCluster
{
	QVector<float> centroid;
	double weight = 0;
	QStringList exemplars;
};

struct VisualMatch
{
	double score = 0.0;
	double clusterSim = 0.0;
	double linearProb = 0.5;
	double negPenalty = 0.0;
	int clusterIndex = -1;
	QString matchedKey;
};

struct DiverseCandidate
{
	QString key;
	QString artist;
	double score = 0.0;
	QVector<float> vector;
};

/**
 * Visual-first aesthetic taste model over L2-normalized image embeddings (SigLIP 2, 768-dim):
 * - Background mean-centering removes shared domain bias ("cone collapse").
 * - Deterministic Spherical K-Means++ learns multiple visual taste clusters and exemplar favorites.
 * - Contrastive L2-regularized logistic regression separates likes/favorites from hides and skips.
 * - Maximal Marginal Relevance (MMR) reranks candidates for visual diversity and artist caps.
 */
class VisualTasteModel
{
	public:
		static constexpr int MaxStrongNegatives = 500;
		static constexpr int MaxWeakNegatives = 2000;

		void clear();
		void setPositives(const QList<VisualSeed> &positives);
		void setBackground(const QList<QVector<float>> &background);
		void addNegative(const VisualNegative &negative);
		bool removeNegative(const QString &key);
		void clearStrongNegatives();
		void clearNegatives();

		void fit();
		bool isActive() const;
		bool hasClassifier() const;
		int positiveCount() const;
		int strongNegativeCount() const;
		int weakNegativeCount() const;
		int dimension() const;
		const QList<VisualCluster> &clusters() const;
		const QHash<QString, VisualNegative> &negatives() const;

		VisualMatch score(const QVector<float> &rawVector) const;
		double scoreSimilarTo(const QVector<float> &seedRaw, const QVector<float> &candidateRaw) const;

		/** Greedy Maximal Marginal Relevance selection respecting optional per-artist caps. */
		static QList<int> selectDiverse(const QList<DiverseCandidate> &candidates, int count, double lambda, int maxPerArtist = 2);

		/** Persistence for negative feedback vectors (recommendations/taste-negatives.bin). */
		bool loadNegatives(const QString &path, const QString &modelId, const QString &modelSha256, int dim);
		bool saveNegatives(const QString &path, const QString &modelId, const QString &modelSha256, int dim) const;
		static QString cachePath(const QString &profileDirectory);

	private:
		QVector<float> centerNormalize(const QVector<float> &raw) const;
		void pruneNegatives();

		QList<VisualSeed> m_positives;
		QList<QVector<float>> m_background;
		QHash<QString, VisualNegative> m_negatives;
		int m_dim = 0;
		double m_centerAlpha = 0.0;
		QVector<float> m_mean;
		QList<VisualCluster> m_clusters;
		QList<QVector<float>> m_negCentroids;
		QVector<float> m_weights;
		double m_bias = 0.0;
		bool m_hasClassifier = false;
		double m_posSimMean = 0.7;
		double m_posSimStd = 0.12;
};

#endif // VISUAL_TASTE_MODEL_H
