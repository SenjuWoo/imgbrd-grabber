#include <QJsonDocument>
#include <QJsonObject>
#include <QScopedPointer>
#include <QSettings>
#include <QTemporaryDir>
#include "catch.h"
#include "cli.h"
#include "cli-commands/site/site-list-cli-command.h"
#include "models/profile.h"
#include "models/site.h"
#include "source-helpers.h"


TEST_CASE("The source list in JSON says what an agent needs and no secret")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = profile->getSites().value("danbooru.donmai.us");
	REQUIRE(site != nullptr);
	profile->getSettings()->setValue("sites", QStringList { site->url() });
	site->setSetting("auth/pseudo", "agent-user", "");
	site->setSetting("auth/password", "hunter2-secret", "");

	const QJsonArray sources = SiteListCliCommand::describe(profile.data());
	REQUIRE(sources.size() == profile->getSites().size());
	QJsonObject danbooru;
	for (const auto &source : sources) {
		if (source.toObject().value("url").toString() == "danbooru.donmai.us") {
			danbooru = source.toObject();
		}
	}
	REQUIRE(!danbooru.isEmpty());
	REQUIRE(danbooru.value("type").toString() == "Danbooru (2.0)");
	REQUIRE(!danbooru.value("name").toString().isEmpty());
	REQUIRE(danbooru.value("apis").toArray().size() > 0);
	REQUIRE(danbooru.value("selected").toBool());
	REQUIRE(danbooru.value("login").isBool());

	const QByteArray json = QJsonDocument(sources).toJson();
	REQUIRE_FALSE(json.contains("agent-user"));
	REQUIRE_FALSE(json.contains("hunter2-secret"));
}

TEST_CASE("Only a leading command word starts the command-style CLI")
{
	REQUIRE(usesCommandParser({ "Grabber-cli", "source", "list" }));
	REQUIRE(usesCommandParser({ "Grabber", "-c", "source-registry", "list" }));
	REQUIRE(usesCommandParser({ "Grabber", "--cli", "source", "list", "--json" }));
	// A search for the tag "source" is a search, not the source command.
	REQUIRE_FALSE(usesCommandParser({ "Grabber-cli", "-t", "source", "-s", "danbooru.donmai.us", "--ri" }));
	REQUIRE_FALSE(usesCommandParser({ "Grabber-cli", "-t", "source-registry" }));
	REQUIRE_FALSE(usesCommandParser({ "Grabber-cli" }));
}
