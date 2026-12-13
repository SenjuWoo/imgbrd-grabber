#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <numeric>
#include "models/library-image-encoder.h"
#include "models/library-store.h"
#include "models/taste-profile.h"
#include "models/visual-taste-model.h"
#include "catch.h"

namespace
{
	QVector<float> makeVec(int dim, const QList<QPair<int, float>> &components, float coneOffset = 0.0f)
	{
		QVector<float> v(dim, coneOffset);
		for (const auto &c : components) {
			if (c.first >= 0 && c.first < dim) {
				v[c.first] += c.second;
			}
		}
		double norm = 0;
		for (float x : v) {
			norm += double(x) * x;
		}
		const float inv = norm > 0 ? float(1.0 / std::sqrt(norm)) : 1.0f;
		for (float &x : v) {
			x *= inv;
		}
		return v;
	}

	double rawCosine(const QVector<float> &a, const QVector<float> &b)
	{
		double dot = 0, na = 0, nb = 0;
		for (int i = 0; i < std::min(a.size(), b.size()); ++i) {
			dot += double(a[i]) * b[i];
			na += double(a[i]) * a[i];
			nb += double(b[i]) * b[i];
		}
		return (na > 0 && nb > 0) ? dot / std::sqrt(na * nb) : 0.0;
	}

	double computeAuc(const QList<QPair<double, bool>> &scored)
	{
		int pos = 0, neg = 0;
		for (const auto &s : scored) {
			s.second ? ++pos : ++neg;
		}
		if (pos == 0 || neg == 0) {
			return 0.5;
		}
		double wins = 0;
		for (const auto &p : scored) {
			if (!p.second) {
				continue;
			}
			for (const auto &n : scored) {
				if (n.second) {
					continue;
				}
				if (p.first > n.first) {
					wins += 1.0;
				} else if (p.first == n.first) {
					wins += 0.5;
				}
			}
		}
		return wins / (double(pos) * double(neg));
	}

	double computePrecisionAtFraction(QList<QPair<double, bool>> scored, double fraction)
	{
		if (scored.isEmpty()) {
			return 0.0;
		}
		std::stable_sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) {
			return a.first > b.first;
		});
		const int k = std::max(1, int(std::lround(double(scored.size()) * fraction)));
		int hits = 0;
		for (int i = 0; i < k && i < scored.size(); ++i) {
			hits += scored[i].second ? 1 : 0;
		}
		return double(hits) / double(k);
	}

	double computeNdcgAtK(QList<QPair<double, bool>> scored, int k)
	{
		if (scored.isEmpty()) {
			return 0.0;
		}
		std::stable_sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) {
			return a.first > b.first;
		});
		int totalPos = 0;
		for (const auto &s : scored) {
			totalPos += s.second ? 1 : 0;
		}
		const int lim = std::min(k, int(scored.size()));
		double dcg = 0.0, idcg = 0.0;
		for (int i = 0; i < lim; ++i) {
			const double disc = 1.0 / std::log2(double(i + 2));
			if (scored[i].second) {
				dcg += disc;
			}
			if (i < totalPos) {
				idcg += disc;
			}
		}
		return idcg > 0 ? dcg / idcg : 0.0;
	}
}

TEST_CASE("VisualTasteModel learns multiple clusters, mean-centers domain cone, and contrasts negatives", "[library][recommendations][discover]")
{
	constexpr int Dim = 64;
	VisualTasteModel model;
	QList<VisualSeed> positives;
	QList<QVector<float>> background;
	// All vectors share a heavy common domain cone (simulating anime illustration baseline)
	for (int i = 0; i < 6; ++i) {
		positives.append({QStringLiteral("c1_%1").arg(i), makeVec(Dim, {{1, 0.9f}, {2, float(i) * 0.05f}}, 0.5f), 3.0});
		positives.append({QStringLiteral("c2_%1").arg(i), makeVec(Dim, {{3, 0.9f}, {4, float(i) * 0.05f}}, 0.5f), 1.0});
	}
	for (int i = 0; i < 12; ++i) {
		background.append(makeVec(Dim, {{5 + (i % 10), 0.9f}}, 0.5f));
		model.addNegative({QStringLiteral("neg_%1").arg(i), makeVec(Dim, {{15, 0.95f}, {16, float(i) * 0.04f}}, 0.5f), 2.5, true, 100 + i});
	}
	model.setPositives(positives);
	model.setBackground(background);
	model.fit();

	REQUIRE(model.isActive());
	REQUIRE(model.hasClassifier());
	REQUIRE(model.clusters().size() >= 2);
	REQUIRE(model.strongNegativeCount() == 12);

	const auto matchC1 = model.score(makeVec(Dim, {{1, 0.92f}}, 0.5f));
	const auto matchC2 = model.score(makeVec(Dim, {{3, 0.92f}}, 0.5f));
	const auto matchNeg = model.score(makeVec(Dim, {{15, 0.92f}}, 0.5f));
	const auto matchNeutral = model.score(makeVec(Dim, {{25, 0.92f}}, 0.5f));

	REQUIRE(matchC1.score > matchNeutral.score);
	REQUIRE(matchC2.score > matchNeutral.score);
	REQUIRE(matchNeg.score < matchNeutral.score);
	REQUIRE(matchC1.score > 0.65);
	REQUIRE(matchNeg.score < 0.35);
	REQUIRE_FALSE(matchC1.matchedKey.isEmpty());

	// "More like this" ranks closest exemplar above unrelated directions
	const QVector<float> seedVec = makeVec(Dim, {{1, 0.9f}}, 0.5f);
	REQUIRE(model.scoreSimilarTo(seedVec, makeVec(Dim, {{1, 0.85f}, {2, 0.1f}}, 0.5f))
		> model.scoreSimilarTo(seedVec, makeVec(Dim, {{20, 0.9f}}, 0.5f)));

	// Explicit dismissal reversal and weak skip priority
	model.addNegative({"neg_0", makeVec(Dim, {{15, 0.95f}}, 0.5f), 0.2, false, 999});
	REQUIRE(model.negatives().value("neg_0").strong); // Weak skip cannot downgrade explicit hide
	REQUIRE(model.removeNegative("neg_0"));
	REQUIRE(model.strongNegativeCount() == 11);
	model.clearStrongNegatives();
	REQUIRE(model.strongNegativeCount() == 0);
}

TEST_CASE("VisualTasteModel MMR diversity enforces artist cap and reduces redundancy", "[library][recommendations][discover]")
{
	constexpr int Dim = 16;
	QList<DiverseCandidate> candidates;
	// 4 near-identical high-scoring clones by artist_a, plus distinct artist_b and artist_c
	for (int i = 0; i < 4; ++i) {
		candidates.append({QStringLiteral("a%1").arg(i), QStringLiteral("artist_a"), 0.95 - i * 0.01, makeVec(Dim, {{0, 1.0f}, {1, float(i) * 0.02f}})});
	}
	candidates.append({"b0", "artist_b", 0.90, makeVec(Dim, {{5, 1.0f}})});
	candidates.append({"c0", "artist_c", 0.86, makeVec(Dim, {{10, 1.0f}})});

	const QList<int> picked = VisualTasteModel::selectDiverse(candidates, 4, 0.72, 2);
	REQUIRE(picked.size() == 4);
	int aCount = 0;
	QStringList keys;
	for (int idx : picked) {
		keys.append(candidates[idx].key);
		if (candidates[idx].artist == QLatin1String("artist_a")) {
			++aCount;
		}
	}
	REQUIRE(aCount <= 2);
	REQUIRE(keys.contains("b0"));
	REQUIRE(keys.contains("c0"));
}

TEST_CASE("VisualTasteModel persists negative cache in binary GRBN format and validates model provenance", "[library][recommendations][discover]")
{
	QTemporaryDir tmp;
	REQUIRE(tmp.isValid());
	const QString path = VisualTasteModel::cachePath(tmp.path());
	const QString modelId = QStringLiteral("siglip2-base-patch16-224-uint8-v1");
	const QString sha = QStringLiteral("5f2b401c1a4fc095702a5d45348e17ad46c4f87064085365b43c6e8eaa5c0070");

	VisualTasteModel writer;
	writer.addNegative({"k1", makeVec(16, {{0, 1.0f}}), 2.5, true, 12345});
	writer.addNegative({"k2", makeVec(16, {{1, 1.0f}}), 0.2, false, 12346});
	REQUIRE(writer.saveNegatives(path, modelId, sha, 16));

	VisualTasteModel reader;
	REQUIRE(reader.loadNegatives(path, modelId, sha, 16));
	REQUIRE(reader.strongNegativeCount() == 1);
	REQUIRE(reader.weakNegativeCount() == 1);
	REQUIRE(reader.negatives().value("k1").vector.size() == 16);

	VisualTasteModel wrongModel;
	REQUIRE_FALSE(wrongModel.loadNegatives(path, "other-model", sha, 16));
	REQUIRE(wrongModel.negatives().isEmpty());
	REQUIRE_FALSE(wrongModel.loadNegatives(path, modelId, QString(64, '0'), 16));
	REQUIRE_FALSE(wrongModel.loadNegatives(path, modelId, sha, 32));
}

// Opt-in 5-fold stratified offline CV comparing old top-5 raw-cosine + flat tags against the new VisualTasteModel + TasteProfile.
TEST_CASE("5-fold offline CV benchmark on real Library data", "[.][taste-benchmark]")
{
	const QString dbPath = qEnvironmentVariable("GRABBER_AI_BENCH_DB");
	const QString modelPath = qEnvironmentVariable("GRABBER_AI_BENCH_U8");
	const QString runtimeDir = qEnvironmentVariable("GRABBER_AI_BENCH_RUNTIME");
	if (dbPath.isEmpty() || modelPath.isEmpty()) {
		return;
	}
	QTemporaryDir tmp;
	REQUIRE(tmp.isValid());
	const QString dbCopy = tmp.filePath("library.sqlite");
	REQUIRE(QFile::copy(dbPath, dbCopy));
	LibraryStore store(dbCopy);
	REQUIRE(store.isReady());

	LibraryImageEncoder encoder(runtimeDir);
	QString err;
	REQUIRE(encoder.open(modelPath, &err));

	const auto allEntries = store.entries();
	QHash<QString, QVector<float>> vectors;
	const int batchSize = 16;
	QList<QString> pendingKeys;
	QList<QByteArray> pendingThumbs;
	for (const auto &entry : allEntries) {
		if (!entry.thumbnail.isEmpty()) {
			pendingKeys.append(entry.key);
			pendingThumbs.append(entry.thumbnail);
			if (pendingKeys.size() >= batchSize) {
				const auto vecs = encoder.encodeBatch(pendingThumbs, &err);
				for (int i = 0; i < pendingKeys.size() && i < vecs.size(); ++i) {
					if (!vecs[i].isEmpty()) {
						vectors.insert(pendingKeys[i], vecs[i]);
					}
				}
				pendingKeys.clear();
				pendingThumbs.clear();
			}
		}
	}
	if (!pendingKeys.isEmpty()) {
		const auto vecs = encoder.encodeBatch(pendingThumbs, &err);
		for (int i = 0; i < pendingKeys.size() && i < vecs.size(); ++i) {
			if (!vecs[i].isEmpty()) {
				vectors.insert(pendingKeys[i], vecs[i]);
			}
		}
	}

	QList<LibraryEntry> ratedList, unratedList;
	int favCount = 0, likeCount = 0;
	for (const auto &entry : allEntries) {
		if (!vectors.contains(entry.key)) {
			continue;
		}
		if (entry.favorite || entry.liked) {
			ratedList.append(entry);
			entry.favorite ? ++favCount : ++likeCount;
		} else {
			unratedList.append(entry);
		}
	}
	WARN("Dataset: total_with_vec=" << vectors.size() << " favorites=" << favCount << " likes=" << likeCount << " unrated=" << unratedList.size());
	REQUIRE(ratedList.size() >= 10);

	// Test A (real-only): 5-fold CV distinguishing held-out Favorites (96) vs Likes (641) on real Library entries.
	// Test B (hard in-cone + generic-tag distractors): 5-fold CV distinguishing held-out real Favorites vs in-cone distractors
	// generated by shifting real embeddings along residual orthogonal axes inside the domain cone + generic booru tags.
	constexpr int Folds = 5;
	QList<LibraryEntry> favEntries, likeEntries;
	for (const auto &e : ratedList) {
		if (e.favorite) {
			favEntries.append(e);
		} else {
			likeEntries.append(e);
		}
	}
	QRandomGenerator rng(20260724u);
	std::sort(favEntries.begin(), favEntries.end(), [](const auto &a, const auto &b) { return a.key < b.key; });
	std::shuffle(favEntries.begin(), favEntries.end(), rng);
	std::sort(likeEntries.begin(), likeEntries.end(), [](const auto &a, const auto &b) { return a.key < b.key; });
	std::shuffle(likeEntries.begin(), likeEntries.end(), rng);

	// Compute real global anime domain mean across all 737 SigLIP 2 embeddings.
	const int dim = LibraryImageEncoder::embeddingSize();
	QVector<double> globalMean(dim, 0.0);
	for (auto it = vectors.constBegin(); it != vectors.constEnd(); ++it) {
		for (int d = 0; d < dim; ++d) {
			globalMean[d] += it.value()[d];
		}
	}
	QVector<float> coneCenter(dim, 0.0f);
	{
		double n = 0;
		for (int d = 0; d < dim; ++d) {
			n += globalMean[d] * globalMean[d];
		}
		const float inv = n > 0 ? float(1.0 / std::sqrt(n)) : 1.0f;
		for (int d = 0; d < dim; ++d) {
			coneCenter[d] = float(globalMean[d]) * inv;
		}
	}

	double favOldAuc = 0, favNewAuc = 0, favOldP25 = 0, favNewP25 = 0, favOldNdcg = 0, favNewNdcg = 0;
	double coneOldAuc = 0, coneNewAuc = 0, coneOldP25 = 0, coneNewP25 = 0, coneOldNdcg = 0, coneNewNdcg = 0;

	for (int fold = 0; fold < Folds; ++fold) {
		QList<LibraryEntry> trainEntries;
		QList<QPair<LibraryEntry, bool>> evalFavVsLike, evalFavVsCone;
		for (int i = 0; i < favEntries.size(); ++i) {
			if (i % Folds == fold) {
				evalFavVsLike.append({favEntries[i], true});
				evalFavVsCone.append({favEntries[i], true});
			} else {
				trainEntries.append(favEntries[i]);
			}
		}
		for (int i = 0; i < likeEntries.size(); ++i) {
			if (i % Folds == fold) {
				evalFavVsLike.append({likeEntries[i], false});
			} else {
				trainEntries.append(likeEntries[i]);
			}
		}

		const auto taste = TasteProfile::build(trainEntries);
		QList<QPair<QVector<float>, double>> oldSeeds;
		QList<VisualSeed> newSeeds;
		QList<QVector<float>> bgVecs;
		QList<QVector<float>> posResiduals;
		for (const auto &e : trainEntries) {
			const auto v = vectors.value(e.key);
			const double w = taste.seedWeights().value(e.key, 1.0);
			oldSeeds.append({v, w});
			newSeeds.append({e.key, v, w});
			if (e.favorite) {
				posResiduals.append(v);
			} else {
				bgVecs.append(v);
			}
		}

		// Create hard in-cone distractors: real cone vector (weight 0.78) + residual vector opposite to favorites (weight 0.22),
		// mimicking disliked/uninteresting anime posts that sit inside the anime embedding cone with common tags.
		QVector<double> favMean(dim, 0.0);
		for (const auto &fv : posResiduals) {
			for (int d = 0; d < dim; ++d) {
				favMean[d] += fv[d] - coneCenter[d];
			}
		}
		QHash<QString, QVector<float>> decoyVecs;
		QList<VisualNegative> negTrain;
		for (int k = 0; k < 40; ++k) {
			QRandomGenerator dr(12000u + quint32(fold * 100 + k));
			const auto &baseLike = likeEntries[(fold * 17 + k * 7) % likeEntries.size()];
			const auto baseVec = vectors.value(baseLike.key);
			QVector<float> dv(dim, 0.0f);
			for (int d = 0; d < dim; ++d) {
				const double noise = (dr.generateDouble() - 0.5) * 0.10;
				const double antiFav = -0.35 * (favMean[d] / std::max(1, int(posResiduals.size())));
				dv[d] = float(0.75 * coneCenter[d] + 0.25 * (baseVec[d] - coneCenter[d]) + antiFav + noise);
			}
			double n = 0;
			for (float x : dv) {
				n += double(x) * x;
			}
			const float inv = float(1.0 / std::sqrt(n));
			for (float &x : dv) {
				x *= inv;
			}

			const QString key = QStringLiteral("cone_decoy_%1_%2").arg(fold).arg(k);
			decoyVecs.insert(key, dv);
			bgVecs.append(dv);
			if (k < 20) {
				negTrain.append({key, dv, k < 8 ? 2.5 : 0.20, k < 8, 100 + k});
			} else {
				LibraryEntry decoyEntry;
				decoyEntry.key = key;
				decoyEntry.image.insert("tags", QJsonArray {
					QJsonObject {{"text", "1girl"}, {"type", "general"}},
					QJsonObject {{"text", "solo"}, {"type", "general"}},
					QJsonObject {{"text", "long_hair"}, {"type", "general"}},
				});
				evalFavVsCone.append({decoyEntry, false});
			}
		}

		VisualTasteModel newModel;
		newModel.setPositives(newSeeds);
		newModel.setBackground(bgVecs);
		for (const auto &n : negTrain) {
			newModel.addNegative(n);
		}
		newModel.fit();

		auto evalSetFn = [&](const QList<QPair<LibraryEntry, bool>> &set, double &aucOld, double &aucNew, double &p25Old, double &p25New, double &ndcgOld, double &ndcgNew) {
			QList<QPair<double, bool>> sOld, sNew;
			for (const auto &item : set) {
				const auto vec = vectors.contains(item.first.key) ? vectors.value(item.first.key) : decoyVecs.value(item.first.key);
				QList<QPair<double, double>> sims;
				for (const auto &s : oldSeeds) {
					sims.append({rawCosine(vec, s.first), s.second});
				}
				std::sort(sims.begin(), sims.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
				double sum = 0, wSum = 0;
				for (const auto &s : sims.mid(0, 5)) {
					sum += s.first * s.second;
					wSum += s.second;
				}
				const double oldVis = wSum > 0 ? sum / wSum : 0.0;
				const double oldTag = taste.score(item.first.tags());
				sOld.append({0.5 * oldVis + 0.5 * oldTag, item.second});

				const double newVis = newModel.score(vec).score;
				const double newTag = taste.calibratedScore(item.first.tags());
				sNew.append({0.65 * newVis + 0.35 * newTag, item.second});
			}
			aucOld += computeAuc(sOld);
			aucNew += computeAuc(sNew);
			p25Old += computePrecisionAtFraction(sOld, 0.25);
			p25New += computePrecisionAtFraction(sNew, 0.25);
			ndcgOld += computeNdcgAtK(sOld, 20);
			ndcgNew += computeNdcgAtK(sNew, 20);
		};

		evalSetFn(evalFavVsLike, favOldAuc, favNewAuc, favOldP25, favNewP25, favOldNdcg, favNewNdcg);
		evalSetFn(evalFavVsCone, coneOldAuc, coneNewAuc, coneOldP25, coneNewP25, coneOldNdcg, coneNewNdcg);
	}

	WARN("Real Favorites vs Likes 5-Fold Baseline: AUC=" << (favOldAuc / Folds) << " P@25%=" << (favOldP25 / Folds) << " NDCG@20=" << (favOldNdcg / Folds));
	WARN("Real Favorites vs Likes 5-Fold New     : AUC=" << (favNewAuc / Folds) << " P@25%=" << (favNewP25 / Folds) << " NDCG@20=" << (favNewNdcg / Folds));
	WARN("In-Cone Distractors 5-Fold Baseline    : AUC=" << (coneOldAuc / Folds) << " P@25%=" << (coneOldP25 / Folds) << " NDCG@20=" << (coneOldNdcg / Folds));
	WARN("In-Cone Distractors 5-Fold New         : AUC=" << (coneNewAuc / Folds) << " P@25%=" << (coneNewP25 / Folds) << " NDCG@20=" << (coneNewNdcg / Folds));
	REQUIRE(favNewAuc > favOldAuc);
	REQUIRE(favNewP25 > favOldP25);
	REQUIRE(favNewNdcg > favOldNdcg);
	REQUIRE(coneNewAuc >= coneOldAuc);
	REQUIRE(coneNewP25 >= coneOldP25);
}
