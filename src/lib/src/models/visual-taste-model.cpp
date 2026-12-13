#include "models/visual-taste-model.h"
#include <QByteArray>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <cstring>
#include "utils/file-utils.h"

namespace
{
	constexpr char NegativeMagic[4] = {'G', 'R', 'B', 'N'};
	constexpr quint32 NegativeVersion = 1;
	constexpr qint64 MaxNegativeCacheBytes = 32LL * 1024 * 1024;

	bool isValidRawVector(const QVector<float> &vec, int expectedDim)
	{
		if (vec.isEmpty() || (expectedDim > 0 && vec.size() != expectedDim)) {
			return false;
		}
		double normSq = 0;
		for (float v : vec) {
			if (!std::isfinite(v)) {
				return false;
			}
			normSq += double(v) * v;
		}
		return normSq > 1e-8;
	}

	QVector<float> l2Normalize(QVector<float> vec)
	{
		double normSq = 0;
		for (float v : vec) {
			normSq += double(v) * v;
		}
		if (normSq <= 1e-12) {
			return {};
		}
		const float inv = float(1.0 / std::sqrt(normSq));
		for (float &v : vec) {
			v *= inv;
		}
		return vec;
	}

	double dotProduct(const QVector<float> &a, const QVector<float> &b)
	{
		const int n = int(std::min(a.size(), b.size()));
		double sum = 0;
		for (int i = 0; i < n; ++i) {
			sum += double(a[i]) * b[i];
		}
		return sum;
	}

	double sigmoid(double x)
	{
		if (x >= 0) {
			const double z = std::exp(-x);
			return 1.0 / (1.0 + z);
		}
		const double z = std::exp(x);
		return z / (1.0 + z);
	}

	struct WeightedVec
	{
		QString key;
		QVector<float> vec;
		double weight = 1.0;
	};

	QList<VisualCluster> buildSphericalClusters(const QList<WeightedVec> &items, int k, int dim)
	{
		QList<VisualCluster> clusters;
		if (items.isEmpty() || k <= 0 || dim <= 0) {
			return clusters;
		}
		const int actualK = std::min(k, int(items.size()));
		QList<QVector<float>> centroids;
		centroids.reserve(actualK);

		// First centroid: highest-weight positive item (lexicographic tiebreak for determinism).
		int firstIdx = 0;
		for (int i = 1; i < items.size(); ++i) {
			if (items[i].weight > items[firstIdx].weight
				|| (items[i].weight == items[firstIdx].weight && items[i].key < items[firstIdx].key)) {
				firstIdx = i;
			}
		}
		centroids.append(items[firstIdx].vec);

		// Deterministic K-Means++ initialization maximizing weight * d^2 from nearest chosen centroid.
		QVector<double> bestSim(items.size(), -1.0);
		for (int c = 1; c < actualK; ++c) {
			int nextIdx = -1;
			double bestScore = -1.0;
			for (int i = 0; i < items.size(); ++i) {
				const double s = dotProduct(items[i].vec, centroids.last());
				bestSim[i] = std::max(bestSim[i], s);
				const double dist = std::max(0.0, 1.0 - bestSim[i]);
				const double cand = items[i].weight * dist * dist;
				if (cand > bestScore || (cand == bestScore && nextIdx >= 0 && items[i].key < items[nextIdx].key)) {
					bestScore = cand;
					nextIdx = i;
				}
			}
			if (nextIdx < 0) {
				break;
			}
			centroids.append(items[nextIdx].vec);
		}

		QVector<int> assign(items.size(), 0);
		for (int iter = 0; iter < 15; ++iter) {
			bool changed = false;
			for (int i = 0; i < items.size(); ++i) {
				int bestC = 0;
				double maxS = dotProduct(items[i].vec, centroids[0]);
				for (int c = 1; c < centroids.size(); ++c) {
					const double s = dotProduct(items[i].vec, centroids[c]);
					if (s > maxS) {
						maxS = s;
						bestC = c;
					}
				}
				if (assign[i] != bestC) {
					assign[i] = bestC;
					changed = true;
				}
			}
			if (!changed && iter > 0) {
				break;
			}
			for (int c = 0; c < centroids.size(); ++c) {
				QVector<float> sum(dim, 0.0f);
				double totalW = 0;
				for (int i = 0; i < items.size(); ++i) {
					if (assign[i] == c) {
						const float w = float(items[i].weight);
						for (int d = 0; d < dim; ++d) {
							sum[d] += w * items[i].vec[d];
						}
						totalW += items[i].weight;
					}
				}
				if (totalW > 0) {
					QVector<float> norm = l2Normalize(sum);
					if (!norm.isEmpty()) {
						centroids[c] = std::move(norm);
					}
				}
			}
		}

		for (int c = 0; c < centroids.size(); ++c) {
			QList<QPair<double, QString>> members;
			double weightSum = 0;
			for (int i = 0; i < items.size(); ++i) {
				if (assign[i] == c) {
					const double sim = dotProduct(items[i].vec, centroids[c]);
					weightSum += items[i].weight;
					members.append({sim * (0.85 + 0.15 * std::min(3.0, items[i].weight)), items[i].key});
				}
			}
			if (members.isEmpty()) {
				continue;
			}
			std::sort(members.begin(), members.end(), [](const auto &a, const auto &b) {
				return a.first != b.first ? a.first > b.first : a.second < b.second;
			});
			VisualCluster cluster;
			cluster.centroid = centroids[c];
			cluster.weight = weightSum;
			for (const auto &m : members.mid(0, 2)) {
				if (!m.second.isEmpty()) {
					cluster.exemplars.append(m.second);
				}
			}
			clusters.append(std::move(cluster));
		}
		return clusters;
	}
}

void VisualTasteModel::clear()
{
	m_positives.clear();
	m_background.clear();
	m_negatives.clear();
	m_dim = 0;
	m_centerAlpha = 0.0;
	m_mean.clear();
	m_clusters.clear();
	m_negCentroids.clear();
	m_weights.clear();
	m_bias = 0.0;
	m_hasClassifier = false;
	m_posSimMean = 0.7;
	m_posSimStd = 0.12;
}

void VisualTasteModel::setPositives(const QList<VisualSeed> &positives)
{
	m_positives = positives;
}

void VisualTasteModel::setBackground(const QList<QVector<float>> &background)
{
	m_background = background;
}

void VisualTasteModel::pruneNegatives()
{
	if (m_negatives.size() <= MaxStrongNegatives + MaxWeakNegatives) {
		return;
	}
	QList<VisualNegative> strongList, weakList;
	for (auto it = m_negatives.constBegin(); it != m_negatives.constEnd(); ++it) {
		if (it->strong) {
			strongList.append(it.value());
		} else {
			weakList.append(it.value());
		}
	}
	auto byOldest = [](const VisualNegative &a, const VisualNegative &b) {
		return a.timestamp != b.timestamp ? a.timestamp < b.timestamp : a.key < b.key;
	};
	if (strongList.size() > MaxStrongNegatives) {
		std::sort(strongList.begin(), strongList.end(), byOldest);
		for (int i = 0; i < strongList.size() - MaxStrongNegatives; ++i) {
			m_negatives.remove(strongList[i].key);
		}
	}
	if (weakList.size() > MaxWeakNegatives) {
		std::sort(weakList.begin(), weakList.end(), byOldest);
		for (int i = 0; i < weakList.size() - MaxWeakNegatives; ++i) {
			m_negatives.remove(weakList[i].key);
		}
	}
}

void VisualTasteModel::addNegative(const VisualNegative &negative)
{
	if (negative.key.isEmpty() || !isValidRawVector(negative.vector, 0)) {
		return;
	}
	VisualNegative item = negative;
	if (item.timestamp <= 0) {
		item.timestamp = QDateTime::currentSecsSinceEpoch();
	}
	const auto existing = m_negatives.constFind(item.key);
	if (existing != m_negatives.constEnd() && existing->strong && !item.strong) {
		// Explicit dismissal takes priority over implicit skip.
		return;
	}
	m_negatives.insert(item.key, std::move(item));
	pruneNegatives();
}

bool VisualTasteModel::removeNegative(const QString &key)
{
	return m_negatives.remove(key) > 0;
}

void VisualTasteModel::clearStrongNegatives()
{
	for (auto it = m_negatives.begin(); it != m_negatives.end();) {
		it = it->strong ? m_negatives.erase(it) : std::next(it);
	}
}

void VisualTasteModel::clearNegatives()
{
	m_negatives.clear();
}

QVector<float> VisualTasteModel::centerNormalize(const QVector<float> &raw) const
{
	if (m_dim <= 0 || raw.size() != m_dim) {
		return {};
	}
	QVector<float> vec = l2Normalize(raw);
	if (vec.isEmpty()) {
		return {};
	}
	if (m_centerAlpha > 0.0 && m_mean.size() == m_dim) {
		const float alpha = float(m_centerAlpha);
		for (int d = 0; d < m_dim; ++d) {
			vec[d] -= alpha * m_mean[d];
		}
		vec = l2Normalize(std::move(vec));
	}
	return vec;
}

void VisualTasteModel::fit()
{
	m_clusters.clear();
	m_negCentroids.clear();
	m_weights.clear();
	m_mean.clear();
	m_bias = 0.0;
	m_hasClassifier = false;
	m_dim = 0;
	m_centerAlpha = 0.0;
	m_posSimMean = 0.7;
	m_posSimStd = 0.12;

	for (const auto &seed : m_positives) {
		if (seed.weight > 0 && isValidRawVector(seed.vector, 0)) {
			m_dim = int(seed.vector.size());
			break;
		}
	}
	if (m_dim <= 0) {
		return;
	}

	QList<WeightedVec> rawPos;
	rawPos.reserve(m_positives.size());
	for (const auto &seed : m_positives) {
		if (seed.weight > 0 && isValidRawVector(seed.vector, m_dim)) {
			rawPos.append({seed.key, l2Normalize(seed.vector), seed.weight});
		}
	}
	if (rawPos.isEmpty()) {
		return;
	}

	QList<WeightedVec> rawStrongNeg, rawWeakNeg;
	for (auto it = m_negatives.constBegin(); it != m_negatives.constEnd(); ++it) {
		if (it->weight > 0 && isValidRawVector(it->vector, m_dim)) {
			WeightedVec item {it->key, l2Normalize(it->vector), it->weight};
			if (it->strong) {
				rawStrongNeg.append(std::move(item));
			} else {
				rawWeakNeg.append(std::move(item));
			}
		}
	}

	QList<QVector<float>> rawBg;
	for (const auto &bg : m_background) {
		if (isValidRawVector(bg, m_dim)) {
			rawBg.append(l2Normalize(bg));
		}
	}

	// Only subtract shared domain cone when we have a genuine reference pool beyond the rated positives.
	const int refCount = int(rawBg.size() + rawStrongNeg.size() + rawWeakNeg.size());
	m_centerAlpha = std::min(1.0, double(refCount) / 8.0);
	if (m_centerAlpha > 0.0) {
		QVector<double> sum(m_dim, 0.0);
		double totalW = 0.0;
		for (const auto &item : rawPos) {
			const double w = std::sqrt(std::max(0.1, item.weight));
			for (int d = 0; d < m_dim; ++d) {
				sum[d] += w * item.vec[d];
			}
			totalW += w;
		}
		for (const auto &item : rawStrongNeg) {
			for (int d = 0; d < m_dim; ++d) {
				sum[d] += 0.5 * item.vec[d];
			}
			totalW += 0.5;
		}
		for (const auto &item : rawWeakNeg) {
			for (int d = 0; d < m_dim; ++d) {
				sum[d] += 0.25 * item.vec[d];
			}
			totalW += 0.25;
		}
		for (const auto &bg : rawBg) {
			for (int d = 0; d < m_dim; ++d) {
				sum[d] += bg[d];
			}
			totalW += 1.0;
		}
		m_mean.resize(m_dim);
		if (totalW > 0) {
			const double inv = 1.0 / totalW;
			for (int d = 0; d < m_dim; ++d) {
				m_mean[d] = float(sum[d] * inv);
			}
		}
	}

	QList<WeightedVec> posCentered;
	posCentered.reserve(rawPos.size());
	for (const auto &item : rawPos) {
		QVector<float> c = centerNormalize(item.vec);
		if (!c.isEmpty()) {
			posCentered.append({item.key, std::move(c), item.weight});
		}
	}
	if (posCentered.isEmpty()) {
		return;
	}

	const int nPos = int(posCentered.size());
	const int k = nPos <= 2 ? nPos : std::clamp(int(std::lround(std::sqrt(double(nPos) / 3.0))), 2, 16);
	m_clusters = buildSphericalClusters(posCentered, k, m_dim);

	// Calibrate centered cluster similarity statistics on the training positives.
	double wSum = 0, simMean = 0;
	QVector<double> trainSims;
	trainSims.reserve(posCentered.size());
	for (const auto &item : posCentered) {
		double maxS = -1.0;
		for (const auto &cluster : m_clusters) {
			maxS = std::max(maxS, dotProduct(item.vec, cluster.centroid));
		}
		trainSims.append(maxS);
		simMean += item.weight * maxS;
		wSum += item.weight;
	}
	if (wSum > 0) {
		m_posSimMean = simMean / wSum;
		double var = 0;
		for (int i = 0; i < posCentered.size(); ++i) {
			const double diff = trainSims[i] - m_posSimMean;
			var += posCentered[i].weight * diff * diff;
		}
		m_posSimStd = std::max(0.06, std::sqrt(var / wSum));
	}

	QList<WeightedVec> negCentered;
	QList<WeightedVec> strongNegCentered;
	for (const auto &item : rawStrongNeg) {
		QVector<float> c = centerNormalize(item.vec);
		if (!c.isEmpty()) {
			strongNegCentered.append({item.key, c, item.weight});
			negCentered.append({item.key, std::move(c), item.weight});
		}
	}
	for (const auto &item : rawWeakNeg) {
		QVector<float> c = centerNormalize(item.vec);
		if (!c.isEmpty()) {
			negCentered.append({item.key, std::move(c), item.weight});
		}
	}

	if (strongNegCentered.size() >= 4) {
		const int kNeg = std::clamp(int(strongNegCentered.size()) / 3, 1, 4);
		const auto negClusters = buildSphericalClusters(strongNegCentered, kNeg, m_dim);
		for (const auto &nc : negClusters) {
			m_negCentroids.append(nc.centroid);
		}
	}

	// Contrastive L2-regularized logistic regression via Nesterov Accelerated Gradient Descent.
	if (posCentered.size() >= 3 && negCentered.size() >= 3) {
		double totalPosW = 0, totalNegW = 0;
		for (const auto &p : posCentered) {
			totalPosW += p.weight;
		}
		for (const auto &n : negCentered) {
			totalNegW += n.weight;
		}
		if (totalPosW > 0 && totalNegW > 0) {
			m_weights.fill(0.0f, m_dim);
			QVector<double> w(m_dim, 0.0), y(m_dim, 0.0), wPrev(m_dim, 0.0);
			double b = 0.0, yb = 0.0, bPrev = 0.0;
			constexpr double Reg = 0.02;
			constexpr double Lr = 0.8;
			constexpr double Momentum = 0.85;

			for (int iter = 0; iter < 60; ++iter) {
				QVector<double> grad(m_dim, 0.0);
				double gradB = 0.0;
				for (const auto &p : posCentered) {
					double z = yb;
					for (int d = 0; d < m_dim; ++d) {
						z += y[d] * p.vec[d];
					}
					const double err = (sigmoid(z) - 1.0) * (p.weight / totalPosW);
					gradB += err;
					for (int d = 0; d < m_dim; ++d) {
						grad[d] += err * p.vec[d];
					}
				}
				for (const auto &n : negCentered) {
					double z = yb;
					for (int d = 0; d < m_dim; ++d) {
						z += y[d] * n.vec[d];
					}
					const double err = sigmoid(z) * (n.weight / totalNegW);
					gradB += err;
					for (int d = 0; d < m_dim; ++d) {
						grad[d] += err * n.vec[d];
					}
				}
				for (int d = 0; d < m_dim; ++d) {
					grad[d] += Reg * y[d];
					const double next = y[d] - Lr * grad[d];
					y[d] = next + Momentum * (next - wPrev[d]);
					wPrev[d] = next;
					w[d] = next;
				}
				const double nextB = yb - Lr * gradB;
				yb = nextB + Momentum * (nextB - bPrev);
				bPrev = nextB;
				b = nextB;
			}
			for (int d = 0; d < m_dim; ++d) {
				m_weights[d] = float(w[d]);
			}
			m_bias = b;
			m_hasClassifier = true;
		}
	}
}

bool VisualTasteModel::isActive() const { return !m_clusters.isEmpty(); }
bool VisualTasteModel::hasClassifier() const { return m_hasClassifier; }
int VisualTasteModel::positiveCount() const { return int(m_positives.size()); }
int VisualTasteModel::dimension() const { return m_dim; }
const QList<VisualCluster> &VisualTasteModel::clusters() const { return m_clusters; }
const QHash<QString, VisualNegative> &VisualTasteModel::negatives() const { return m_negatives; }

int VisualTasteModel::strongNegativeCount() const
{
	int count = 0;
	for (auto it = m_negatives.constBegin(); it != m_negatives.constEnd(); ++it) {
		if (it->strong) {
			++count;
		}
	}
	return count;
}

int VisualTasteModel::weakNegativeCount() const
{
	return int(m_negatives.size()) - strongNegativeCount();
}

VisualMatch VisualTasteModel::score(const QVector<float> &rawVector) const
{
	VisualMatch match;
	if (!isActive()) {
		return match;
	}
	const QVector<float> centered = centerNormalize(rawVector);
	if (centered.isEmpty()) {
		return match;
	}

	double bestSim = -1.0;
	int bestIdx = -1;
	for (int i = 0; i < m_clusters.size(); ++i) {
		const double sim = dotProduct(centered, m_clusters[i].centroid);
		if (sim > bestSim) {
			bestSim = sim;
			bestIdx = i;
		}
	}
	match.clusterIndex = bestIdx;
	if (bestIdx >= 0 && !m_clusters[bestIdx].exemplars.isEmpty()) {
		match.matchedKey = m_clusters[bestIdx].exemplars.first();
	}

	const double threshold = std::clamp(m_posSimMean - 1.4 * m_posSimStd, 0.15, 0.50);
	const double z = (bestSim - threshold) / std::max(0.12, m_posSimStd * 1.5);
	match.clusterSim = sigmoid(2.0 * z);

	if (m_hasClassifier) {
		match.linearProb = sigmoid(dotProduct(m_weights, centered) + m_bias);
	} else {
		match.linearProb = match.clusterSim;
	}

	double maxNeg = -1.0;
	for (const auto &nc : m_negCentroids) {
		maxNeg = std::max(maxNeg, dotProduct(centered, nc));
	}
	if (maxNeg > 0.35) {
		double penalty = (maxNeg - 0.35) * 0.7;
		if (bestSim > maxNeg + 0.15) {
			penalty *= 0.4;
		}
		match.negPenalty = std::clamp(penalty, 0.0, 0.35);
	}

	const double raw = m_hasClassifier ? (0.55 * match.linearProb + 0.45 * match.clusterSim) : match.clusterSim;
	match.score = std::clamp(raw - match.negPenalty, 0.0, 1.0);
	return match;
}

double VisualTasteModel::scoreSimilarTo(const QVector<float> &seedRaw, const QVector<float> &candidateRaw) const
{
	if (seedRaw.isEmpty() || seedRaw.size() != candidateRaw.size()) {
		return 0.0;
	}
	QVector<float> a, b;
	if (m_dim == seedRaw.size() && m_centerAlpha > 0.0 && m_mean.size() == m_dim) {
		a = centerNormalize(seedRaw);
		b = centerNormalize(candidateRaw);
	} else {
		a = l2Normalize(seedRaw);
		b = l2Normalize(candidateRaw);
	}
	if (a.isEmpty() || b.isEmpty()) {
		return 0.0;
	}
	const double sim = dotProduct(a, b);
	return std::clamp(sigmoid(4.0 * (sim - 0.35)), 0.0, 1.0);
}

QList<int> VisualTasteModel::selectDiverse(const QList<DiverseCandidate> &candidates, int count, double lambda, int maxPerArtist)
{
	QList<int> selected;
	if (candidates.isEmpty() || count <= 0) {
		return selected;
	}
	const int target = std::min(count, int(candidates.size()));
	const double mix = std::clamp(lambda, 0.0, 1.0);
	QVector<bool> used(candidates.size(), false);
	QHash<QString, int> artistCounts;
	QList<QVector<float>> normalized;
	normalized.reserve(candidates.size());
	for (const auto &cand : candidates) {
		normalized.append(cand.vector.isEmpty() ? QVector<float>{} : l2Normalize(cand.vector));
	}

	auto pickRound = [&](bool enforceArtistCap) {
		while (selected.size() < target) {
			int bestIdx = -1;
			double bestVal = -1e9;
			for (int i = 0; i < candidates.size(); ++i) {
				if (used[i]) {
					continue;
				}
				const QString &artist = candidates[i].artist;
				if (enforceArtistCap && maxPerArtist > 0 && !artist.isEmpty() && artistCounts.value(artist, 0) >= maxPerArtist) {
					continue;
				}
				double maxSim = 0.0;
				if (!selected.isEmpty() && !normalized[i].isEmpty()) {
					for (int selIdx : selected) {
						if (!normalized[selIdx].isEmpty() && normalized[selIdx].size() == normalized[i].size()) {
							maxSim = std::max(maxSim, dotProduct(normalized[i], normalized[selIdx]));
						}
					}
				}
				const double val = mix * candidates[i].score - (1.0 - mix) * maxSim;
				if (bestIdx < 0 || val > bestVal || (val == bestVal && candidates[i].key < candidates[bestIdx].key)) {
					bestVal = val;
					bestIdx = i;
				}
			}
			if (bestIdx < 0) {
				break;
			}
			used[bestIdx] = true;
			selected.append(bestIdx);
			if (!candidates[bestIdx].artist.isEmpty()) {
				artistCounts[candidates[bestIdx].artist] += 1;
			}
		}
	};

	pickRound(true);
	// Never return empty if the only remaining picks belong to one artist.
	if (selected.isEmpty() && maxPerArtist > 0) {
		pickRound(false);
	}
	return selected;
}

QString VisualTasteModel::cachePath(const QString &profileDirectory)
{
	return QDir(profileDirectory).filePath(QStringLiteral("recommendations/taste-negatives.bin"));
}

bool VisualTasteModel::loadNegatives(const QString &path, const QString &modelId, const QString &modelSha256, int dim)
{
	m_negatives.clear();
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly) || file.size() < 24 || file.size() > MaxNegativeCacheBytes) {
		return false;
	}
	const QByteArray raw = file.readAll();
	QDataStream stream(raw);
	stream.setVersion(QDataStream::Qt_6_0);
	stream.setByteOrder(QDataStream::LittleEndian);
	stream.setFloatingPointPrecision(QDataStream::SinglePrecision);

	char magic[4]{};
	if (stream.readRawData(magic, 4) != 4 || std::memcmp(magic, NegativeMagic, 4) != 0) {
		return false;
	}
	quint32 version = 0, storedDim = 0, count = 0;
	QByteArray idBytes, shaBytes;
	stream >> version >> storedDim >> idBytes >> shaBytes >> count;
	if (stream.status() != QDataStream::Ok || version != NegativeVersion || int(storedDim) != dim
		|| QString::fromUtf8(idBytes) != modelId || QString::fromUtf8(shaBytes) != modelSha256
		|| count > quint32(MaxStrongNegatives + MaxWeakNegatives + 64)) {
		return false;
	}
	for (quint32 i = 0; i < count; ++i) {
		QByteArray keyBytes;
		quint8 strongFlag = 0;
		float weight = 1.0f;
		qint64 ts = 0;
		stream >> keyBytes >> strongFlag >> weight >> ts;
		if (stream.status() != QDataStream::Ok) {
			m_negatives.clear();
			return false;
		}
		QVector<float> vector(dim);
		for (int d = 0; d < dim; ++d) {
			stream >> vector[d];
		}
		if (stream.status() != QDataStream::Ok) {
			m_negatives.clear();
			return false;
		}
		const QString key = QString::fromUtf8(keyBytes);
		if (!key.isEmpty() && isValidRawVector(vector, dim)) {
			m_negatives.insert(key, {key, std::move(vector), double(weight), strongFlag != 0, ts});
		}
	}
	pruneNegatives();
	return true;
}

bool VisualTasteModel::saveNegatives(const QString &path, const QString &modelId, const QString &modelSha256, int dim) const
{
	if (!ensureFileParent(path)) {
		return false;
	}
	QList<VisualNegative> valid;
	for (auto it = m_negatives.constBegin(); it != m_negatives.constEnd(); ++it) {
		if (!it->key.isEmpty() && isValidRawVector(it->vector, dim)) {
			valid.append(it.value());
		}
	}
	std::sort(valid.begin(), valid.end(), [](const VisualNegative &a, const VisualNegative &b) {
		return a.key < b.key;
	});

	QByteArray bytes;
	bytes.reserve(64 + valid.size() * (48 + dim * int(sizeof(float))));
	QDataStream stream(&bytes, QIODevice::WriteOnly);
	stream.setVersion(QDataStream::Qt_6_0);
	stream.setByteOrder(QDataStream::LittleEndian);
	stream.setFloatingPointPrecision(QDataStream::SinglePrecision);

	stream.writeRawData(NegativeMagic, 4);
	stream << NegativeVersion << quint32(dim) << modelId.toUtf8() << modelSha256.toUtf8() << quint32(valid.size());
	for (const auto &neg : valid) {
		stream << neg.key.toUtf8() << quint8(neg.strong ? 1 : 0) << float(neg.weight) << neg.timestamp;
		for (float v : neg.vector) {
			stream << v;
		}
	}
	if (bytes.size() > MaxNegativeCacheBytes) {
		return false;
	}
	return safeWriteBinaryFile(path, bytes);
}
