#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include "models/story-store.h"
#include "catch.h"


TEST_CASE("Stories are kept per picture and still there after a restart", "[story]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());

	{
		StoryStore store(directory.path());
		REQUIRE(store.story("a").isEmpty());
		REQUIRE_FALSE(store.contains("a"));
		store.setStory("a", "  Once, at the edge of the water.  ", "model-x");
		store.setStory("b", "Later, in the same room.", "model-y");
		REQUIRE(store.story("a") == "Once, at the edge of the water.");
		REQUIRE(store.model("a") == "model-x");
		REQUIRE(store.count() == 2);
	}

	// A second instance reads what the first wrote, which is what happens after a restart.
	StoryStore reloaded(directory.path());
	REQUIRE(reloaded.contains("a"));
	REQUIRE(reloaded.story("b") == "Later, in the same room.");
	REQUIRE(reloaded.keys().size() == 2);

	reloaded.remove("a");
	REQUIRE_FALSE(reloaded.contains("a"));
	REQUIRE(StoryStore(directory.path()).count() == 1);
}

TEST_CASE("Two stores open at once never drop each other's stories", "[story]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());

	// The favorites batch keeps one store for its whole run while the story dialog writes through its own.
	StoryStore batch(directory.path());
	REQUIRE(batch.count() == 0);
	StoryStore(directory.path()).setStory("dialog", "Written from the dialog.", "model-a");
	batch.setStory("batch", "Written by the batch.", "model-b");

	StoryStore check(directory.path());
	REQUIRE(check.story("dialog") == "Written from the dialog.");
	REQUIRE(check.story("batch") == "Written by the batch.");

	// A story removed elsewhere is not brought back by the next write of the long-lived store.
	StoryStore(directory.path()).remove("dialog");
	batch.setStory("batch-2", "Written later by the batch.", "model-b");
	REQUIRE_FALSE(StoryStore(directory.path()).contains("dialog"));
	REQUIRE(StoryStore(directory.path()).count() == 2);
}

TEST_CASE("Stories survive a damaged store instead of being overwritten by it", "[story]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QString path = QDir(directory.path()).filePath("stories.json");

	// Half-written or corrupt JSON: the next save must not replace it with an empty store.
	{
		QFile file(path);
		REQUIRE(file.open(QIODevice::WriteOnly));
		file.write("{\"a\": {\"text\": \"Kept for recovery\"");
	}
	StoryStore store(directory.path());
	REQUIRE(store.count() == 0);
	REQUIRE_FALSE(store.contains("a"));
	store.setStory("b", "Written after the damage.", "model-z");

	const QStringList damaged = QDir(directory.path()).entryList(QStringList {"stories.json.corrupt-*"}, QDir::Files);
	REQUIRE(damaged.size() == 1);
	QFile kept(QDir(directory.path()).filePath(damaged.first()));
	REQUIRE(kept.open(QIODevice::ReadOnly));
	REQUIRE(kept.readAll().startsWith("{\"a\":"));
	REQUIRE(StoryStore(directory.path()).story("b") == "Written after the damage.");

	// No cap quietly drops the oldest story when the store grows.
	{
		QFile big(path);
		REQUIRE(big.open(QIODevice::WriteOnly));
		QJsonObject root;
		for (int i = 0; i < 6005; ++i) {
			root.insert("k" + QString::number(i), QJsonObject {{"text", "story " + QString::number(i)}, {"model", "m"}, {"at", "2026-01-01T00:00:00Z"}});
		}
		big.write(QJsonDocument(root).toJson());
	}
	StoryStore large(directory.path());
	REQUIRE(large.count() == 6005);
	REQUIRE(large.contains("k0"));
	large.setStory("k99999", "One more.", "m");
	REQUIRE(StoryStore(directory.path()).contains("k0"));
	REQUIRE(StoryStore(directory.path()).count() == 6006);
}

TEST_CASE("A store larger than the old 32 MB cap is read instead of discarded", "[story]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QString path = QDir(directory.path()).filePath("stories.json");
	// A single story file just above the old 32 MB cap: written as raw bytes so the test stays fast.
	{
		QFile file(path);
		REQUIRE(file.open(QIODevice::WriteOnly));
		file.write(R"({"k0":{"text":")");
		file.write(QByteArray(33 * 1024 * 1024, 'x'));
		file.write(R"(","model":"m","at":"2026-01-01T00:00:00Z"}})");
	}
	REQUIRE(QFileInfo(path).size() > 32 * 1024 * 1024);

	StoryStore store(directory.path());
	REQUIRE(store.count() == 1);
	REQUIRE(store.story("k0").size() == 33 * 1024 * 1024);
}

TEST_CASE("A store that cannot be moved aside is never overwritten", "[story]")
{
	#ifdef Q_OS_WIN
		QTemporaryDir directory;
		REQUIRE(directory.isValid());
		const QString path = QDir(directory.path()).filePath("stories.json");
		{
			QFile file(path);
			REQUIRE(file.open(QIODevice::WriteOnly));
			file.write("{broken");
		}

		// A second handle keeps the file open, so Windows refuses the rename to stories.json.corrupt-*.
		QFile lock(path);
		REQUIRE(lock.open(QIODevice::ReadOnly));
		StoryStore store(directory.path());
		REQUIRE(store.count() == 0);
		store.setStory("a", "This must not land on disk.", "m");
		lock.close();

		QFile check(path);
		REQUIRE(check.open(QIODevice::ReadOnly));
		REQUIRE(check.readAll() == QByteArray("{broken"));
		REQUIRE(QDir(directory.path()).entryList(QStringList {"stories.json.corrupt-*"}, QDir::Files).isEmpty());
	#endif
}
