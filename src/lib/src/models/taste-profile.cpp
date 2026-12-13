#include "models/taste-profile.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <algorithm>
#include <array>
#include <functional>
#include <cmath>

namespace
{
	struct RatedTag
	{
		QString name;
		QString type;
	};

	QList<RatedTag> ratedTags(const LibraryEntry &entry)
	{
		QList<RatedTag> result;
		QSet<QString> seen;
		auto add = [&](const QString &text, const QString &type) {
			const QString name = TasteProfile::normalize(text);
			if (name.isEmpty() || seen.contains(name) || TasteProfile::isMetaTag(name, type)) {
				return;
			}
			seen.insert(name);
			result.append({name, type.isEmpty() || type == QLatin1String("unknown") ? QString() : type.toLower()});
		};
		const auto value = entry.image.value("tags");
		if (value.isString()) {
			for (const auto &tag : value.toString().split(' ', Qt::SkipEmptyParts)) {
				add(tag, {});
			}
		} else {
			for (const auto &tag : value.toArray()) {
				if (tag.isObject()) {
					const auto object = tag.toObject();
					add(object.value("text").toString(), object.value("type").toString());
				} else {
					add(tag.toString(), {});
				}
			}
		}
		for (const auto &tag : entry.image.value("local_import").toObject().value("tags").toArray()) {
			add(tag.toString(), {});
		}
		return result;
	}

	// Structural tags that describe almost every picture; they make poor searches.
	bool isGeneric(const QString &name)
	{
		static const QSet<QString> generic {
			"1girl", "1girls", "1boy", "1boys", "2girls", "2boys", "multiple_girls", "multiple_boys", "solo", "solo_focus",
			"female", "male", "human", "humanoid", "mammal", "looking_at_viewer", "smile", "blush", "open_mouth", "closed_mouth",
			"simple_background", "white_background", "transparent_background", "standing", "sitting", "full_body", "upper_body",
			"cowboy_shot", "bangs", "day", "night", "outdoors", "indoors", "holding", "text", "english_text", "dialogue",
			"speech_bubble", "hair", "eyes", "teeth", "tongue", "lips", "eyelashes", "fingernails", "navel", "collarbone",
			"long_hair", "short_hair", "medium_hair", "brown_hair", "black_hair", "blonde_hair", "blue_eyes", "brown_eyes",
			"red_eyes", "green_eyes", "nude", "naked", "clothed", "clothing", "female_focus", "male_focus", "duo", "group",
			"looking_back", "from_behind", "from_side", "from_above", "from_below", "rating:safe", "rating:questionable", "rating:explicit",
		};
		return generic.contains(name);
	}

	double typeBoost(const QString &type)
	{
		if (type == QLatin1String("artist")) {
			return 1.6;
		}
		if (type == QLatin1String("character")) {
			return 1.4;
		}
		if (type == QLatin1String("copyright")) {
			return 1.15;
		}
		return type.isEmpty() ? 0.9 : 1.0;
	}

	// A source tag is data, not an instruction to add a search operator.
	bool queryable(const QString &name)
	{
		return !name.isEmpty() && name.size() <= 160 && !name.contains(':') && !name.startsWith('-') && !name.startsWith('~')
			&& std::none_of(name.begin(), name.end(), [](QChar ch) { return ch.isSpace() || ch.category() == QChar::Other_Control; });
	}

	// Spellings that differ only by separators name one thing ("body_paint", "bodypaint"). Plurals do not ("ball", "balls").
	QString spellingKey(const QString &name)
	{
		QString key = name;
		return key.remove('_').remove('-');
	}

	bool crossSiteType(const QString &type)
	{
		return type == QLatin1String("artist") || type == QLatin1String("character") || type == QLatin1String("copyright");
	}

	double recency(const QString &savedAt, const QDateTime &now)
	{
		const QDateTime saved = QDateTime::fromString(savedAt, Qt::ISODateWithMs);
		if (!saved.isValid() || !now.isValid()) {
			return 1.0;
		}
		const double days = std::max<qint64>(0, saved.daysTo(now));
		return 0.4 + 0.6 * std::exp(-days / 120.0);
	}

	template <typename T>
	QStringList sortedKeys(const QHash<QString, T> &hash)
	{
		QStringList keys = hash.keys();
		std::sort(keys.begin(), keys.end());
		return keys;
	}

	// Sources sampled this much are trusted for tag frequencies; samples beyond the cap fade so tastes in posts can drift.
	constexpr double MinSourcePosts = 60;
	constexpr double MaxSourcePosts = 4000;
	constexpr int MaxSourceTags = 3000;

	// Expected share of shown pictures that get rated, and how many showings that guess is worth.
	constexpr double FeedbackBaseline = 0.04;
	constexpr double FeedbackPrior = 25;

	// Searches come from the strongest tags only; hundreds of faint ones otherwise outweigh the few real themes.
	constexpr int QueryPool = 30;

	double feedbackBoost(const QHash<QString, DiscoveryFeedback> &feedback, const QString &name)
	{
		const auto it = feedback.constFind(name);
		if (it == feedback.constEnd()) {
			return 1.0;
		}
		const double rate = (it->rated + FeedbackBaseline * FeedbackPrior) / (std::max(0.0, it->shown) + FeedbackPrior);
		return std::clamp(rate / FeedbackBaseline, 0.2, 4.0);
	}

	// Empirical Bayes post-impression CTR shrinkage used gently during taste weighting.
	double implicitCtrMultiplier(const QHash<QString, DiscoveryFeedback> &tagFeedback, const QString &name)
	{
		const auto it = tagFeedback.constFind(name);
		if (it == tagFeedback.constEnd() || it->shown <= 0) {
			return 1.0;
		}
		constexpr double PriorRate = 0.08;
		constexpr double PriorStrength = 8.0;
		const double rate = (std::max(0.0, it->rated) + PriorRate * PriorStrength) / (std::max(0.0, it->shown) + PriorStrength);
		return std::clamp(rate / PriorRate, 0.55, 1.35);
	}

	int typePriority(const QString &type)
	{
		if (type == QLatin1String("artist")) {
			return 5;
		}
		if (type == QLatin1String("character")) {
			return 4;
		}
		if (type == QLatin1String("copyright")) {
			return 3;
		}
		if (type == QLatin1String("species")) {
			return 2;
		}
		if (!type.isEmpty()) {
			return 1;
		}
		return 0;
	}

	double sourceWeightForSite(const QString &website, const QHash<QString, double> &siteWeights, double totalRatedMass, int unratedCount, int variety)
	{
		if (totalRatedMass <= 0) {
			return 1.0;
		}
		const double rated = siteWeights.value(website, 0.0);
		if (rated > 0) {
			return std::max(0.05, rated / totalRatedMass);
		}
		if (variety == TasteTuning::Familiar || unratedCount <= 0) {
			return 0.0;
		}
		const double exploreTotal = variety == TasteTuning::Adventurous ? 0.20 : 0.08;
		return exploreTotal / double(unratedCount);
	}

	QString weightedPick(const QHash<QString, double> &weights, QRandomGenerator &rng)
	{
		double total = 0;
		for (const double weight : weights) {
			total += std::max(0.0, weight);
		}
		if (total <= 0) {
			return {};
		}
		double target = rng.generateDouble() * total;
		const QStringList keys = sortedKeys(weights);
		for (const QString &key : keys) {
			target -= std::max(0.0, weights[key]);
			if (target <= 0) {
				return key;
			}
		}
		return keys.last();
	}
}

void TagBackground::add(const QString &website, const QStringList &tags)
{
	if (website.isEmpty()) {
		return;
	}
	auto &counts = m_counts[website];
	QSet<QString> unique;
	for (const QString &tag : tags) {
		const QString name = TasteProfile::normalize(tag);
		if (!name.isEmpty() && !unique.contains(name)) {
			unique.insert(name);
			counts[name] += 1;
		}
	}
	double &posts = m_posts[website];
	posts += 1;
	if (posts > MaxSourcePosts) {
		posts /= 2;
		for (auto it = counts.begin(); it != counts.end();) {
			it.value() /= 2;
			it = it.value() < 0.5 ? counts.erase(it) : std::next(it);
		}
	}
	if (counts.size() > MaxSourceTags * 3 / 2) {
		QList<double> values = counts.values();
		std::nth_element(values.begin(), values.begin() + MaxSourceTags, values.end(), std::greater<double>());
		const double threshold = values[MaxSourceTags];
		for (auto it = counts.begin(); it != counts.end();) {
			it = it.value() <= threshold ? counts.erase(it) : std::next(it);
		}
	}
}

double TagBackground::frequency(const QString &tag, const QHash<QString, double> &ratedOn) const
{
	if (ratedOn.isEmpty()) {
		double result = -1;
		for (auto it = m_posts.constBegin(); it != m_posts.constEnd(); ++it) {
			if (it.value() >= MinSourcePosts) {
				result = std::max(result, m_counts.value(it.key()).value(tag) / it.value());
			}
		}
		return result;
	}
	double sum = 0, covered = 0, total = 0;
	for (auto it = ratedOn.constBegin(); it != ratedOn.constEnd(); ++it) {
		total += it.value();
		const double posts = m_posts.value(it.key());
		if (posts >= MinSourcePosts) {
			sum += it.value() * m_counts.value(it.key()).value(tag) / posts;
			covered += it.value();
		}
	}
	return covered > 0 && covered * 2 >= total ? sum / covered : -1;
}

QHash<QString, double> TagBackground::common(double minimumShare) const
{
	QHash<QString, double> result;
	for (auto site = m_posts.constBegin(); site != m_posts.constEnd(); ++site) {
		if (site.value() < MinSourcePosts) {
			continue;
		}
		const auto &counts = m_counts[site.key()];
		for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
			const double share = it.value() / site.value();
			if (share >= minimumShare && share > result.value(it.key())) {
				result.insert(it.key(), share);
			}
		}
	}
	return result;
}

double TagBackground::share(const QString &website, const QString &tag) const
{
	const double posts = m_posts.value(website);
	return posts > 0 ? m_counts.value(website).value(tag) / posts : 0;
}

QSet<QString> TagBackground::vocabulary() const
{
	QSet<QString> result;
	for (const auto &counts : m_counts) {
		for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
			result.insert(it.key());
		}
	}
	return result;
}

QStringList TagBackground::websites() const
{
	QStringList result;
	for (auto it = m_posts.constBegin(); it != m_posts.constEnd(); ++it) {
		if (it.value() > 0) {
			result.append(it.key());
		}
	}
	std::sort(result.begin(), result.end());
	return result;
}

double TagBackground::posts(const QString &website) const
{
	if (!website.isEmpty()) {
		return m_posts.value(website);
	}
	double best = 0;
	for (const double posts : m_posts) {
		best = std::max(best, posts);
	}
	return best;
}

QJsonObject TagBackground::toJson() const
{
	QJsonObject sites;
	for (auto site = m_posts.constBegin(); site != m_posts.constEnd(); ++site) {
		QJsonObject tags;
		const auto &counts = m_counts[site.key()];
		for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
			tags.insert(it.key(), it.value());
		}
		sites.insert(site.key(), QJsonObject {{"posts", site.value()}, {"tags", tags}});
	}
	return sites;
}

TagBackground TagBackground::fromJson(const QJsonObject &json)
{
	TagBackground result;
	for (auto site = json.constBegin(); site != json.constEnd(); ++site) {
		const auto object = site.value().toObject();
		const double posts = object.value("posts").toDouble();
		if (site.key().isEmpty() || posts <= 0 || posts > MaxSourcePosts) {
			continue;
		}
		result.m_posts.insert(site.key(), posts);
		auto &counts = result.m_counts[site.key()];
		const auto tags = object.value("tags").toObject();
		for (auto it = tags.constBegin(); it != tags.constEnd() && counts.size() < MaxSourceTags * 3 / 2; ++it) {
			const double count = it.value().toDouble();
			if (count > 0) {
				counts.insert(it.key(), std::min(count, posts));
			}
		}
	}
	return result;
}

QString TasteProfile::normalize(const QString &tag)
{
	QString result = tag.trimmed().toCaseFolded();
	result.replace(' ', '_');
	return result;
}

bool TasteProfile::isMetaTag(const QString &name, const QString &type)
{
	static const QSet<QString> meta {
		"highres", "absurdres", "lowres", "hi_res", "absurd_res", "high_res", "4k", "8k", "hd", "2d", "commentary", "commentary_request",
		"english_commentary", "translated", "translation_request", "partially_translated", "check_translation", "tagme", "md5_mismatch",
		"duplicate", "revision", "alternate_version_available", "alternate_version_at_source", "variant_set", "image_sample", "jpeg_artifacts",
		"watermark", "signature", "artist_name", "dated", "web_address", "logo", "character_name", "copyright_name", "official_art",
		"digital_media_(artwork)", "traditional_media", "third-party_edit", "sound", "webm", "mp4", "gif", "animated", "video",
		"ai_generated", "ai-generated", "ai_assisted", "stable_diffusion", "novelai", "nai_diffusion", "tall_image", "wide_image",
	};
	if (name.isEmpty() || type.compare(QLatin1String("meta"), Qt::CaseInsensitive) == 0 || meta.contains(name)) {
		return true;
	}
	static const QRegularExpression ratio(QStringLiteral("^\\d+:\\d+$")); // Aspect ratios such as e621's 3:4.
	return name.endsWith(QLatin1String("_request")) || name.startsWith(QLatin1String("commentary")) || name.startsWith(QLatin1String("bad_"))
		|| name.endsWith(QLatin1String("_(artwork)")) || ratio.match(name).hasMatch()
		|| name.contains(QLatin1String("resolution")) || name.endsWith(QLatin1String("_username")) || name.endsWith(QLatin1String("_id"))
		|| name.startsWith(QLatin1String("rating:"));
}

const QList<QStringList> &TasteProfile::synonymGroups()
{
	// Names sources give the same theme, each checked to exist on Danbooru, e621 or rule34.xxx (2026-10-11).
	// Other spellings ("buttplug", "butt_plug") are matched automatically.
	static const QList<QStringList> groups {
		{"1girl", "1girls"},
		{"hidden_sex_toy", "stealth_sex_toy"},
		{"hidden_vibrator", "discreet_vibrator"},
		{"stealth_masturbation", "secret_masturbation", "hidden_masturbation", "sneaky_masturbation"},
		{"stealth_sex", "secret_sex", "hidden_sex", "sneaky_sex"},
		{"remote_control_vibrator", "remote_controlled_vibrator", "remote_vibrator", "vibrator_remote"},
		{"vibrator_under_clothes", "vibrator_under_clothing"},
		{"dildo_under_clothes", "dildo_under_clothing"},
		{"sex_toy_under_clothes", "sex_toy_under_clothing"},
		{"public_nudity", "nude_in_public", "naked_in_public"},
		{"exhibitionism", "exhibitionist"},
		{"altered_common_sense", "change_in_common_sense"},
		{"oblivious", "unaware"},
		{"caught", "caught_in_the_act", "getting_caught"},
		{"netorare", "ntr", "cuckold", "cuckolding"},
		{"pretending_to_sleep", "feigning_sleep"},
		{"painted_clothes", "false_clothes", "fake_clothes"},
		{"bodypaint", "body_paint", "body_painting"},
		{"see-through", "see-through_clothes", "translucent_clothing", "transparent_clothing"},
		{"no_bra", "braless"},
		{"no_panties", "pantyless"},
		{"pussy_juice", "vaginal_fluids"},
		{"female_ejaculation", "pussy_ejaculation", "squirting"},
		{"anal_plug", "butt_plug", "buttplug"},
		{"egg_vibrator", "bullet_vibrator", "vibrator_egg"},
		{"monochrome", "greyscale", "grayscale", "black_and_white"},
	};
	return groups;
}

bool TasteTuning::isNeutral() const
{
	return tags.isEmpty() && focus.isEmpty() && variety == Balanced;
}

QJsonObject TasteTuning::toJson() const
{
	QJsonObject preferences;
	for (auto it = tags.constBegin(); it != tags.constEnd(); ++it) {
		preferences.insert(it.key(), it.value());
	}
	return {{"tags", preferences}, {"focus", QJsonArray::fromStringList(focus)}, {"variety", variety}, {"seenHours", seenHours}};
}

TasteTuning TasteTuning::fromJson(const QJsonObject &json)
{
	TasteTuning tuning;
	const auto preferences = json.value("tags").toObject();
	for (auto it = preferences.constBegin(); it != preferences.constEnd(); ++it) {
		const QString name = TasteProfile::normalize(it.key());
		const int value = it.value().toInt();
		if (!name.isEmpty() && (value == Never || value == Less || value == More || value == Neutral)) {
			tuning.tags.insert(name, value);
		}
	}
	for (const auto &value : json.value("focus").toArray()) {
		const QString name = TasteProfile::normalize(value.toString());
		if (!name.isEmpty() && !tuning.focus.contains(name)) {
			tuning.focus.append(name);
		}
	}
	tuning.variety = std::clamp(json.value("variety").toInt(Balanced), int(Familiar), int(Adventurous));
	tuning.seenHours = std::clamp(json.value("seenHours").toInt(tuning.seenHours), 0, 24 * 365);
	return tuning;
}

void TasteProfile::applyTuning()
{
	for (auto it = m_tuning.tags.constBegin(); it != m_tuning.tags.constEnd(); ++it) {
		const QString named = normalize(it.key());
		if (named.isEmpty()) {
			continue;
		}
		// A preference covers every name of the tag; only the named one is searched.
		for (const QString &name : group(named)) {
			auto &tag = m_tags[name];
			tag.name = name;
			if (it.value() == TasteTuning::More) {
				// Asked-for tags rank with the strongest learned ones and can be searched on every source.
				tag.weight = std::max(tag.weight, 0.6) + 0.4;
				if (name == named) {
					m_pinned.insert(name);
				}
			} else if (it.value() == TasteTuning::Less) {
				tag.weight = std::max(-1.0, std::min(tag.weight, 0.0) - 0.6);
			} else if (it.value() == TasteTuning::Never) {
				tag.weight = -1.0;
				m_blocked.insert(name);
			} else if (it.value() == TasteTuning::Neutral) {
				tag.weight = 0;
			}
		}
	}
	for (const QString &focus : m_tuning.focus) {
		const QString name = normalize(focus);
		if (!name.isEmpty() && !m_blocked.contains(name)) {
			auto &tag = m_tags[name];
			tag.name = name;
			tag.weight = std::max(tag.weight, 0.5);
			m_pinned.insert(name);
		}
	}
	double squares = 0;
	for (const auto &tag : m_tags) {
		squares += tag.weight > 0 ? tag.weight * tag.weight : 0;
	}
	m_norm = std::sqrt(squares);
}

void TasteProfile::learnSynonyms(const TagBackground &background, const QHash<QString, int> &rated)
{
	// Synonyms and other spellings share what was learned, so a theme matches and is searched under every name.
	QSet<QString> vocabulary = background.vocabulary();
	for (auto it = rated.constBegin(); it != rated.constEnd(); ++it) {
		vocabulary.insert(it.key());
	}
	auto join = [this](const QStringList &names) {
		int target = -1;
		for (const QString &name : names) {
			target = target < 0 ? m_groupOf.value(name, -1) : target;
		}
		if (target < 0) {
			target = int(m_groups.size());
			m_groups.append(QStringList());
		}
		for (const QString &name : names) {
			const int current = m_groupOf.value(name, -1);
			if (current == target) {
				continue;
			}
			const QStringList moved = current < 0 ? QStringList {name} : m_groups[current];
			for (const QString &member : moved) {
				m_groupOf.insert(member, target);
				m_groups[target].append(member);
			}
			if (current >= 0) {
				m_groups[current].clear();
			}
		}
	};
	for (const QStringList &names : synonymGroups()) {
		join(names);
		for (const QString &name : names) {
			m_known.insert(name); // Checked to exist on real sources.
		}
	}
	QHash<QString, QStringList> spellings;
	for (const QString &name : std::as_const(vocabulary)) {
		if (!isMetaTag(name)) {
			spellings[spellingKey(name)].append(name);
		}
	}
	for (QStringList names : std::as_const(spellings)) {
		if (names.size() > 1) {
			std::sort(names.begin(), names.end());
			join(names);
		}
	}
	for (const QStringList &members : std::as_const(m_groups)) {
		QString best;
		for (const QString &member : members) {
			if (vocabulary.contains(member)) {
				m_known.insert(member);
			}
			const double weight = m_tags.value(member).weight;
			if (weight > 0 && (best.isEmpty() || weight > m_tags.value(best).weight || (weight == m_tags.value(best).weight && member < best))) {
				best = member;
			}
		}
		if (best.isEmpty()) {
			continue;
		}
		const TasteTag learned = m_tags.value(best);
		for (const QString &member : members) {
			auto &tag = m_tags[member];
			if (tag.name.isEmpty()) {
				tag = {member, learned.type, learned.weight, 0, best};
			} else {
				tag.weight = std::max(tag.weight, learned.weight);
			}
		}
	}
	// Where each liked tag, under any of its names, shows up in sampled posts: it can be searched there too.
	QStringList websites = m_siteWeights.keys();
	for (const QString &website : background.websites()) {
		if (!websites.contains(website)) {
			websites.append(website);
		}
	}
	for (auto it = m_tags.constBegin(); it != m_tags.constEnd(); ++it) {
		for (const QString &website : std::as_const(websites)) {
			const double share = it->weight > 0 ? background.share(website, it.key()) : 0;
			if (share > 0) {
				m_variantShares[it.key()].insert(website, share);
			}
		}
	}
}

bool TasteProfile::representative(const QString &name) const
{
	// One entry per theme: the strongest of its rated names, then the most used.
	const auto tag = m_tags.value(name);
	const QStringList names = group(name);
	return std::none_of(names.begin(), names.end(), [this, &tag, &name](const QString &member) {
		const auto other = m_tags.value(member);
		return member != name && other.sameAs.isEmpty()
		&& (other.weight > tag.weight || (other.weight == tag.weight && (other.count > tag.count || (other.count == tag.count && member < name))));
	});
}

QStringList TasteProfile::group(const QString &name) const
{
	const int index = m_groupOf.value(name, -1);
	return index < 0 ? QStringList {name} : m_groups[index];
}

QStringList TasteProfile::equivalents(const QString &tag) const
{
	const QString name = normalize(tag);
	QStringList result;
	for (const QString &member : group(name)) {
		if (member != name && m_known.contains(member)) {
			result.append(member);
		}
	}
	return result;
}

QString TasteProfile::anyOf(const QString &engine, const QString &host, const QStringList &names, int terms)
{
	// Each syntax was checked against the live sites (2026-10-11); a wrong guess would return nothing at all.
	if (names.size() < 2) {
		return {};
	}
	if (engine == QLatin1String("Modified Gelbooru (0.1)") || (engine == QLatin1String("Gelbooru (0.2)") && host == QLatin1String("gelbooru.com"))) {
		return "{" + names.join(" ~ ") + "}";
	}
	if (engine == QLatin1String("Gelbooru (0.2)") && (host.endsWith(QLatin1String("rule34.xxx")) || host == QLatin1String("safebooru.org"))) {
		return "( " + names.join(" ~ ") + " )";
	}
	// Danbooru counts every "~" term against its two-tag limit for anonymous searches.
	if (engine == QLatin1String("E621") || engine == QLatin1String("Moebooru") || (engine == QLatin1String("Danbooru (2.0)") && terms - 1 + names.size() <= 2)) {
		return "~" + names.join(" ~");
	}
	return {};
}

TasteProfile TasteProfile::build(const QList<LibraryEntry> &entries, const QHash<QString, double> &dislikedTags, const QDateTime &now, const TagBackground &background, const TasteTuning &tuning, const QHash<QString, DiscoveryFeedback> &tagFeedback)
{
	TasteProfile profile;
	profile.m_tuning = tuning;
	struct Seed
	{
		QString key;
		QString website;
		double weight;
		QList<RatedTag> tags;
	};
	QList<Seed> rawSeeds;
	QHash<QString, QHash<QString, int>> typeCounts;
	for (const auto &entry : entries) {
		if (!entry.liked && !entry.favorite) {
			continue;
		}
		entry.favorite ? ++profile.m_favorites : ++profile.m_likes;
		const double weight = (entry.favorite ? 3.0 : 1.0) * recency(entry.savedAt, now);
		profile.m_seedWeights.insert(entry.key, weight);
		Seed seed {entry.key, entry.image.value("website").toString(), weight, ratedTags(entry)};
		if (!seed.website.isEmpty()) {
			profile.m_siteWeights[seed.website] += weight;
		}
		for (const auto &tag : seed.tags) {
			if (!tag.type.isEmpty()) {
				typeCounts[tag.name][tag.type] += 1;
			}
		}
		if (!seed.tags.isEmpty()) {
			rawSeeds.append(std::move(seed));
		}
	}
	if (rawSeeds.isEmpty()) {
		profile.applyTuning();
		return profile;
	}

	// Cross-site tag type inference: fill missing/unknown tag types using consensus across other entries.
	QHash<QString, QString> inferredTypes;
	for (auto it = typeCounts.constBegin(); it != typeCounts.constEnd(); ++it) {
		QString bestType;
		int bestCount = -1;
		for (auto t = it.value().constBegin(); t != it.value().constEnd(); ++t) {
			if (t.value() > bestCount || (t.value() == bestCount && typePriority(t.key()) > typePriority(bestType))) {
				bestCount = t.value();
				bestType = t.key();
			}
		}
		if (!bestType.isEmpty()) {
			inferredTypes.insert(it.key(), bestType);
		}
	}

	QList<Seed> seeds;
	seeds.reserve(rawSeeds.size());
	QHash<QString, int> documentFrequency;
	QHash<QString, double> termWeight;
	QHash<QString, QString> types;
	double totalWeight = 0;
	for (Seed &seed : rawSeeds) {
		for (RatedTag &tag : seed.tags) {
			if (tag.type.isEmpty()) {
				tag.type = inferredTypes.value(tag.name);
			}
			++documentFrequency[tag.name];
			termWeight[tag.name] += seed.weight;
			if (!tag.type.isEmpty() && (types.value(tag.name).isEmpty() || typePriority(tag.type) > typePriority(types.value(tag.name)))) {
				types.insert(tag.name, tag.type);
			}
			if (!seed.website.isEmpty()) {
				profile.m_sites[tag.name][seed.website] += seed.weight;
			}
		}
		totalWeight += seed.weight;
		seeds.append(std::move(seed));
	}

	const double documents = seeds.size();
	const double sampled = background.posts();
	const bool contrast = sampled >= MinSourcePosts;
	auto inverse = [&](const QString &name) { return std::log((documents + 1.0) / (documentFrequency.value(name) + 0.5)); };
	double strongest = 0;
	for (const QString &name : sortedKeys(termWeight)) {
		const QString type = types.value(name);
		double weight = 0;
		bool known = false;
		if (contrast) {
			// General tags depend on each site's vocabulary ("1girls" vs "1girl"): compare them only where they were rated.
			const double frequency = background.frequency(name, crossSiteType(type) ? QHash<QString, double>() : profile.m_sites.value(name));
			if (frequency >= 0) {
				known = true;
				// Lift: a theme in 20% of ratings but 1% of posts says far more than breasts in 60% of both.
				const double base = std::max(frequency, 0.5 / sampled);
				const double lift = std::clamp(std::log(termWeight.value(name) / totalWeight / base), -2.0, 6.0);
				const double confidence = 1.0 - std::exp(-documentFrequency.value(name) / 3.0);
				// Rarer in ratings than on the sites is not dislike ("solo" in a third of them): only hiding and tuning lower a tag.
				weight = lift > 0 ? confidence * lift * typeBoost(type) : 0;
			}
		}
		if (!known) {
			// The sources these ratings came from are not sampled yet (or not at all): weigh the tag by how
			// often it was rated instead of dropping it.
			const bool singleton = documentFrequency.value(name) < 2 && !crossSiteType(type) && termWeight.value(name) < 3.0;
			weight = termWeight.value(name) / totalWeight * (0.3 + inverse(name)) * typeBoost(type);
			if (singleton) {
				weight *= 0.35;
			}
			if (isGeneric(name)) {
				weight *= 0.5;
			}
		}
		if (weight > 0) {
			weight *= implicitCtrMultiplier(tagFeedback, name);
		}
		profile.m_tags.insert(name, {name, type, weight, documentFrequency.value(name)});
		strongest = std::max(strongest, weight);
	}
	strongest = strongest > 0 ? strongest : 1.0;
	for (auto it = profile.m_tags.begin(); it != profile.m_tags.end(); ++it) {
		it->weight = std::max(-1.0, it->weight / strongest);
	}

	// Pair tags that appear together so searches stay coherent with real tastes.
	for (const auto &seed : seeds) {
		QList<QPair<double, QString>> ranked;
		for (const auto &tag : seed.tags) {
			if (!isGeneric(tag.name)) {
				ranked.append({profile.m_tags.value(tag.name).weight, tag.name});
			}
		}
		std::sort(ranked.begin(), ranked.end(), [](const auto &left, const auto &right) { return left.first != right.first ? left.first > right.first : left.second < right.second; });
		ranked = ranked.mid(0, 24);
		for (const auto &left : ranked) {
			for (const auto &right : ranked) {
				if (left.second != right.second) {
					profile.m_cooccurrences[left.second][right.second] += seed.weight;
				}
			}
		}
	}

	profile.learnSynonyms(background, documentFrequency);
	QSet<QString> ratedSpellings;
	for (auto it = documentFrequency.constBegin(); it != documentFrequency.constEnd(); ++it) {
		ratedSpellings.insert(spellingKey(it.key()));
	}

	for (auto it = dislikedTags.constBegin(); it != dislikedTags.constEnd(); ++it) {
		const QString name = normalize(it.key());
		// A plain "hide" says little about any one tag: only tags absent from every rating and shared by several hidden pictures count.
		const QStringList names = profile.group(name);
		if (name.isEmpty() || it.value() < 2 || isMetaTag(name) || isGeneric(name) || ratedSpellings.contains(spellingKey(name))
			|| std::any_of(names.begin(), names.end(), [&documentFrequency](const QString &member) { return documentFrequency.contains(member); })) {
			continue;
		}
		auto &tag = profile.m_tags[name];
		tag.name = name;
		tag.weight = std::max(-1.0, std::min(tag.weight, 0.0) - 0.3 * std::log1p(it.value()));
	}

	profile.applyTuning();
	return profile;
}

bool TasteProfile::isEmpty() const { return m_norm <= 0; }
int TasteProfile::likes() const { return m_likes; }
int TasteProfile::favorites() const { return m_favorites; }
const QHash<QString, double> &TasteProfile::seedWeights() const { return m_seedWeights; }
const QHash<QString, double> &TasteProfile::siteWeights() const { return m_siteWeights; }

double TasteProfile::weight(const QString &tag) const
{
	return m_tags.value(normalize(tag)).weight;
}

TasteTag TasteProfile::info(const QString &tag) const
{
	return m_tags.value(normalize(tag));
}

QList<TasteTag> TasteProfile::topTags(int limit, const QSet<QString> &types) const
{
	QList<TasteTag> result;
	for (const auto &tag : m_tags) {
		if (tag.weight > 0 && tag.sameAs.isEmpty() && (types.isEmpty() || types.contains(tag.type)) && representative(tag.name)) {
			result.append(tag);
		}
	}
	std::sort(result.begin(), result.end(), [](const TasteTag &left, const TasteTag &right) {
		return left.weight != right.weight ? left.weight > right.weight : left.name < right.name;
	});
	return result.mid(0, std::max(0, limit));
}

QList<TasteTag> TasteProfile::avoidedTags(int limit) const
{
	QList<TasteTag> result;
	for (const auto &tag : m_tags) {
		// Unseen other names of an avoided tag would only clutter the list.
		if (tag.weight < -0.05 && (m_known.contains(tag.name) || !m_groupOf.contains(tag.name) || m_tuning.tags.contains(tag.name))) {
			result.append(tag);
		}
	}
	std::sort(result.begin(), result.end(), [](const TasteTag &left, const TasteTag &right) {
		return left.weight != right.weight ? left.weight < right.weight : left.name < right.name;
	});
	return result.mid(0, std::max(0, limit));
}

QStringList TasteProfile::matches(const QStringList &tags, int limit) const
{
	QList<QPair<double, QString>> ranked;
	QSet<QString> unique;
	for (const QString &tag : tags) {
		const QString name = normalize(tag);
		const double value = m_tags.value(name).weight;
		if (value > 0.05 && !isMetaTag(name) && !isGeneric(name) && !unique.contains(name)) {
			unique.insert(name);
			ranked.append({value, name});
		}
	}
	std::sort(ranked.begin(), ranked.end(), [](const auto &left, const auto &right) { return left.first != right.first ? left.first > right.first : left.second < right.second; });
	QStringList result;
	for (const auto &entry : ranked.mid(0, std::max(0, limit))) {
		result.append(entry.second);
	}
	return result;
}

bool TasteProfile::blocks(const QStringList &tags) const
{
	if (m_blocked.isEmpty()) {
		return false;
	}
	return std::any_of(tags.begin(), tags.end(), [this](const QString &tag) { return m_blocked.contains(normalize(tag)); });
}

const TasteTuning &TasteProfile::tuning() const { return m_tuning; }

double TasteProfile::qualityScore(int postScore, const QString &)
{
	if (postScore < 0) {
		return std::clamp(0.45 * std::exp(double(postScore) / 5.0), 0.10, 0.45);
	}
	if (postScore == 0) {
		return 0.48;
	}
	return std::clamp(0.48 + 0.52 * (1.0 - std::exp(-std::log1p(double(postScore)) / 3.2)), 0.48, 1.0);
}

double TasteProfile::score(const QStringList &tags) const
{
	if (m_norm <= 0) {
		return 0;
	}
	QSet<QString> unique;
	double sum = 0;
	bool focused = false;
	for (const QString &tag : tags) {
		const QString name = normalize(tag);
		if (isMetaTag(name) || unique.contains(name)) {
			continue;
		}
		unique.insert(name);
		sum += m_tags.value(name).weight;
		focused = focused || m_tuning.focus.contains(name);
	}
	// Today's focus outranks everything else that is merely close to the usual taste.
	return unique.isEmpty() ? 0 : sum / (std::sqrt(double(unique.size())) * m_norm) + (focused ? 1.0 : 0.0);
}

double TasteProfile::calibratedScore(const QStringList &tags) const
{
	const double raw = score(tags);
	if (raw <= -1.0) {
		return 0.0;
	}
	return std::clamp(1.0 / (1.0 + std::exp(-4.5 * (raw - 0.12))), 0.0, 1.0);
}

QList<DiscoveryQuery> TasteProfile::queries(const QStringList &sources, int count, quint32 seed, const QHash<QString, DiscoveryFeedback> &feedback) const
{
	QList<DiscoveryQuery> result;
	QStringList available = sources;
	available.removeDuplicates();
	available.removeAll(QString());
	std::sort(available.begin(), available.end());
	if (available.isEmpty() || count <= 0) {
		return result;
	}
	QRandomGenerator rng(seed);
	if (isEmpty()) {
		// Cold start: newest posts, spread over the selected sources.
		std::shuffle(available.begin(), available.end(), rng);
		for (int i = 0; i < count; ++i) {
			result.append({available[i % available.size()], {}, QCoreApplication::translate("TasteProfile", "Fresh from %1").arg(available[i % available.size()])});
		}
		return result;
	}

	const QSet<QString> selected(available.begin(), available.end());
	const int variety = std::clamp(m_tuning.variety, int(TasteTuning::Familiar), int(TasteTuning::Adventurous));

	// Global source affinity: strongly prefer sources with actual rated pictures; unrated sources get small exploration only.
	double totalRatedMass = 0.0;
	int unratedCount = 0;
	for (const QString &src : available) {
		const double w = m_siteWeights.value(src, 0.0);
		if (w > 0) {
			totalRatedMass += w;
		} else {
			++unratedCount;
		}
	}
	QHash<QString, double> globalSourceAffinity;
	for (const QString &src : available) {
		const double w = sourceWeightForSite(src, m_siteWeights, totalRatedMass, unratedCount, variety);
		if (w > 0) {
			globalSourceAffinity.insert(src, w);
		}
	}

	const int poolSize = std::array<int, 3> {12, QueryPool, 80}[variety];
	const double exponent = std::array<double, 3> {3.0, 2.0, 1.0}[variety];
	QList<QPair<double, QString>> artistCandidates, distinctiveCandidates, generalCandidates;

	auto ratedSites = [this, &selected, &globalSourceAffinity, totalRatedMass](const QString &name) {
		QHash<QString, double> sites;
		const QStringList names = group(name);
		for (const QString &member : names) {
			const auto siteCounts = m_sites.value(member);
			for (auto it = siteCounts.constBegin(); it != siteCounts.constEnd(); ++it) {
				if (selected.contains(it.key())) {
					sites[it.key()] += it.value() * (totalRatedMass > 0 ? std::max(0.15, globalSourceAffinity.value(it.key(), 0.15)) : 1.0);
				}
			}
		}
		for (const QString &member : names) {
			const auto shares = m_variantShares.value(member);
			for (auto it = shares.constBegin(); it != shares.constEnd(); ++it) {
				if (selected.contains(it.key()) && !sites.contains(it.key())) {
					const double aff = globalSourceAffinity.value(it.key(), 0.0);
					if (aff > 0) {
						sites.insert(it.key(), 0.35 * aff);
					}
				}
			}
		}
		return sites;
	};

	for (const QString &name : sortedKeys(m_tags)) {
		const auto &tag = m_tags[name];
		if (tag.weight <= 0.02 || !tag.sameAs.isEmpty() || isGeneric(name) || !queryable(name) || m_tuning.focus.contains(name)) {
			continue;
		}
		if (!representative(name)) {
			continue;
		}
		const bool onSelected = !ratedSites(name).isEmpty();
		if (!onSelected && !crossSiteType(tag.type) && !m_pinned.contains(name)) {
			continue;
		}
		const double priority = std::pow(tag.weight, exponent) * typeBoost(tag.type) * feedbackBoost(feedback, name);
		if (tag.type == QLatin1String("artist")) {
			artistCandidates.append({priority, name});
		} else if (tag.type == QLatin1String("character") || tag.type == QLatin1String("copyright") || tag.weight >= 0.45) {
			distinctiveCandidates.append({priority, name});
		} else {
			generalCandidates.append({priority, name});
		}
	}

	const auto byPriority = [](const auto &left, const auto &right) {
		return left.first != right.first ? left.first > right.first : left.second < right.second;
	};
	auto sampleBucket = [&](QList<QPair<double, QString>> &bucket, int limit) {
		std::sort(bucket.begin(), bucket.end(), byPriority);
		QList<QPair<double, QString>> sampled;
		for (const auto &entry : bucket.mid(0, limit)) {
			sampled.append({std::pow(std::max(1e-12, rng.generateDouble()), 1.0 / std::max(1e-6, entry.first)), entry.second});
		}
		std::sort(sampled.begin(), sampled.end(), byPriority);
		QStringList out;
		for (const auto &entry : sampled) {
			out.append(entry.second);
		}
		return out;
	};

	QList<QPair<double, QString>> allEligible = artistCandidates + distinctiveCandidates + generalCandidates;
	const QStringList allPool = sampleBucket(allEligible, poolSize);
	const QStringList artistPool = sampleBucket(artistCandidates, std::max(4, poolSize / 2));
	const QStringList distinctivePool = sampleBucket(distinctiveCandidates, poolSize);
	const QStringList generalPool = sampleBucket(generalCandidates, poolSize);

	enum class SlotKind { Focus, Artist, Distinctive, Pair, Explore };
	struct PickSlot { QString tag; SlotKind kind; };
	QList<PickSlot> picks;

	QStringList focus;
	for (const QString &name : m_tuning.focus) {
		if (queryable(name) && !m_blocked.contains(name)) {
			focus.append(name);
		}
	}
	std::shuffle(focus.begin(), focus.end(), rng);
	const int focused = focus.isEmpty() ? 0 : std::max(1, (count * 3 + 4) / 5);
	for (int i = 0; i < focused; ++i) {
		picks.append({focus[i % focus.size()], SlotKind::Focus});
	}

	const int rem = count - focused;
	if (rem > 0) {
		QSet<QString> usedPrimary;
		int aIdx = 0, dIdx = 0, gIdx = 0, allIdx = 0;
		auto nextUnique = [&](const QStringList &list, int &idx) -> QString {
			while (idx < list.size()) {
				const QString &cand = list[idx++];
				if (!usedPrimary.contains(cand)) {
					usedPrimary.insert(cand);
					return cand;
				}
			}
			return {};
		};
		if (rem >= 3) {
			const int nArtist = artistPool.isEmpty() ? 0 : std::max(1, int(std::lround(rem * 0.28)));
			const int nDistinct = distinctivePool.isEmpty() ? 0 : std::max(1, int(std::lround(rem * 0.32)));
			const int nExplore = variety == TasteTuning::Familiar ? 0 : std::min(rem, int(std::lround(rem * (variety == TasteTuning::Adventurous ? 0.20 : 0.10))));
			const int nPair = std::max(0, rem - nArtist - nDistinct - nExplore);
			for (int i = 0; i < nArtist; ++i) {
				const QString t = nextUnique(artistPool, aIdx);
				if (!t.isEmpty()) {
					picks.append({t, SlotKind::Artist});
				}
			}
			for (int i = 0; i < nDistinct; ++i) {
				const QString t = nextUnique(distinctivePool, dIdx);
				if (!t.isEmpty()) {
					picks.append({t, SlotKind::Distinctive});
				}
			}
			for (int i = 0; i < nPair; ++i) {
				QString t = nextUnique(allPool, allIdx);
				if (t.isEmpty()) {
					t = nextUnique(generalPool, gIdx);
				}
				if (!t.isEmpty()) {
					picks.append({t, SlotKind::Pair});
				}
			}
			for (int i = 0; i < nExplore; ++i) {
				QString t = nextUnique(generalPool, gIdx);
				if (t.isEmpty()) {
					t = nextUnique(allPool, allIdx);
				}
				if (!t.isEmpty()) {
					picks.append({t, SlotKind::Explore});
				}
			}
		}
		while (picks.size() < count) {
			const QString t = nextUnique(allPool, allIdx);
			if (t.isEmpty()) {
				break;
			}
			picks.append({t, SlotKind::Distinctive});
		}
	}

	for (const auto &pick : picks) {
		const QString &primary = pick.tag;
		const auto tag = m_tags.value(primary);
		QString website = weightedPick(ratedSites(primary), rng);
		if (website.isEmpty()) {
			website = weightedPick(globalSourceAffinity, rng);
		}
		if (website.isEmpty()) {
			website = available[int(rng.bounded(quint32(available.size())))];
		}
		QString searched = primary;
		double evidence = 0;
		for (const QString &member : group(primary)) {
			const double score = m_sites.value(member).value(website) * 1000 + m_variantShares.value(member).value(website);
			if (score > evidence && queryable(member) && !m_blocked.contains(member)) {
				evidence = score;
				searched = member;
			}
		}
		DiscoveryQuery query {
			website,
			{searched},
			pick.kind == SlotKind::Focus
				? QCoreApplication::translate("TasteProfile", "Today's focus: %1").arg(primary)
				: QCoreApplication::translate("TasteProfile", "Because you like %1").arg(primary)
		};
		const double pairChance = pick.kind == SlotKind::Focus ? 0.4
			: pick.kind == SlotKind::Pair ? 0.90
			: pick.kind == SlotKind::Explore ? 0.25
			: (crossSiteType(tag.type) ? 0.30 : 0.70);
		if (rng.generateDouble() < pairChance) {
			QHash<QString, double> partners;
			const auto cooccurring = m_cooccurrences.value(primary);
			for (auto it = cooccurring.constBegin(); it != cooccurring.constEnd(); ++it) {
				const auto partner = m_tags.value(it.key());
				if (partner.weight > 0.05 && partner.name != searched && !isGeneric(partner.name) && queryable(partner.name)
					&& m_sites.value(partner.name).contains(website)
					&& !(tag.type == QLatin1String("artist") && partner.type == QLatin1String("artist"))) {
					const double pmi = it.value() / std::sqrt(std::max(1e-4, tag.weight * partner.weight));
					partners.insert(partner.name, pmi * partner.weight * feedbackBoost(feedback, partner.name));
				}
			}
			const QString partner = weightedPick(partners, rng);
			if (!partner.isEmpty()) {
				query.tags.append(partner);
				query.reason = pick.kind == SlotKind::Focus
					? QCoreApplication::translate("TasteProfile", "Today's focus: %1, with %2").arg(primary, partner)
					: QCoreApplication::translate("TasteProfile", "Because you like %1 and %2").arg(primary, partner);
			}
		}
		result.append(query);
	}
	return result;
}

QList<DiscoveryQuery> TasteProfile::queriesForSeed(const QStringList &seedTags, const QStringList &sources, int count, quint32 seed) const
{
	QList<DiscoveryQuery> result;
	QStringList available = sources;
	available.removeDuplicates();
	available.removeAll(QString());
	std::sort(available.begin(), available.end());
	if (available.isEmpty() || count <= 0) {
		return result;
	}
	QList<QPair<double, QString>> ranked;
	QSet<QString> seen;
	for (const QString &raw : seedTags) {
		const QString name = normalize(raw);
		if (name.isEmpty() || seen.contains(name) || isMetaTag(name) || isGeneric(name) || !queryable(name) || m_blocked.contains(name)) {
			continue;
		}
		seen.insert(name);
		const auto info = m_tags.value(name);
		double prio = typeBoost(info.type);
		if (info.weight > 0) {
			prio *= (1.0 + info.weight);
		}
		ranked.append({prio, name});
	}
	std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
		return a.first != b.first ? a.first > b.first : a.second < b.second;
	});
	if (ranked.isEmpty()) {
		return queries(available, count, seed);
	}

	QRandomGenerator rng(seed);
	QHash<QString, double> sourceAffinity;
	double totalMass = 0;
	for (const QString &src : available) {
		totalMass += m_siteWeights.value(src, 0.0);
	}
	for (const QString &src : available) {
		sourceAffinity.insert(src, totalMass > 0 ? std::max(0.10, m_siteWeights.value(src, 0.0) / totalMass) : 1.0);
	}

	const int poolLen = std::min(8, int(ranked.size()));
	for (int i = 0; i < count; ++i) {
		const QString primary = ranked[i % poolLen].second;
		QString website = weightedPick(sourceAffinity, rng);
		if (website.isEmpty()) {
			website = available[i % available.size()];
		}
		QStringList qTags {primary};
		if (poolLen >= 2 && (i % 2 == 1 || !crossSiteType(m_tags.value(primary).type))) {
			const int partnerIdx = (i + 1) % poolLen;
			const QString partner = ranked[partnerIdx].second;
			if (partner != primary && !(m_tags.value(primary).type == QLatin1String("artist") && m_tags.value(partner).type == QLatin1String("artist"))) {
				qTags.append(partner);
			}
		}
		result.append({website, qTags, QCoreApplication::translate("TasteProfile", "More like %1").arg(QString(primary).replace('_', ' '))});
	}
	return result;
}
