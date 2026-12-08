#include <QElapsedTimer>
#include <QJSEngine>
#include <QMutex>
#include <QScopedPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryFile>
#include <QTest>
#include <QUrlQuery>
#include "custom-network-access-manager.h"
#include "models/api/javascript-api.h"
#include "models/image.h"
#include "models/page.h"
#include "models/page-api.h"
#include "models/profile.h"
#include "models/search-query/search-query.h"
#include "models/site.h"
#include "models/source.h"
#include "tags/tag.h"
#include "catch.h"
#include "source-helpers.h"


TEST_CASE("PageApi")
{
	setupSource("Danbooru (2.0)");
	setupSite("Danbooru (2.0)", "danbooru.donmai.us");

	setupSource("Gelbooru (0.2)");
	setupSite("Gelbooru (0.2)", "gelbooru.com");

	QString path = "tests/resources/sites/Danbooru (2.0)/danbooru.donmai.us/defaults.ini";
	QSettings settings(path, QSettings::IniFormat);
	settings.setValue("auth/pseudo", "user");
	settings.setValue("auth/apiKey", "test-api-key");
	settings.setValue("download/throttle_retry", 0);
	settings.sync();

	const QScopedPointer<Profile> pProfile(makeProfile());
	auto *profile = pProfile.data();

	QList<Site*> sites { profile->getSites().value("danbooru.donmai.us") };
	REQUIRE(sites[0] != nullptr);

	SECTION("ParseUrlBasic")
	{
		Site *site = profile->getSites().value("gelbooru.com");
		REQUIRE(site != nullptr);

		QStringList tags = QStringList() << "test" << "tag";
		Page page(profile, site, sites, tags);
		PageApi pageApi(&page, profile, site, site->getApis().first(), tags);

		REQUIRE(pageApi.url().toString() == QString("https://gelbooru.com/index.php?page=dapi&s=post&q=index&limit=25&pid=0&tags=test tag"));
	}

	SECTION("ParseUrlLogin")
	{
		Site *site = sites.first();

		QStringList tags = QStringList() << "test" << "tag";
		Page page(profile, site, sites, tags);
		PageApi pageApi(&page, profile, site, site->getApis().first(), tags);

		REQUIRE(pageApi.url().toString() == QString("https://danbooru.donmai.us/posts.xml?limit=25&page=1&tags=test tag&login=user&api_key=test-api-key"));
	}

	SECTION("ParseUrlAltPage")
	{
		Site *site = sites.first();

		QStringList tags = QStringList() << "test" << "tag";
		Page prevPage(profile, site, sites, tags, 1000);
		Page page(profile, site, sites, tags, 1001);
		PageApi pageApi(&page, profile, site, site->getApis().first(), tags, 1001);
		pageApi.setLastPage(prevPage.pageInformation());

		REQUIRE(pageApi.url().toString() == QString("https://danbooru.donmai.us/posts.xml?limit=25&page=b0&tags=test tag&login=user&api_key=test-api-key"));
	}

	SECTION("RateLimitRetriesWaitInThePage")
	{
		// A 429/503/509 retries from the page itself (not behind the site's shared 60 s Retry queue) and gives up after the retry limit.
		const QString statusCode = GENERATE(QString("429"), QString("503"), QString("509"));
		Site *site = sites.first();
		site->setSetting("download/throttle_retry", 0, 60);
		CustomNetworkAccessManager::NextFiles.clear();
		for (int i = 0; i < 3; ++i) {
			CustomNetworkAccessManager::NextFiles.enqueue(statusCode);
		}

		QStringList tags = QStringList() << "test";
		Page page(profile, site, sites, tags);
		PageApi pageApi(&page, profile, site, site->getApis().first(), tags);
		QSignalSpy spy(&pageApi, &PageApi::finishedLoading);
		QElapsedTimer clock;
		clock.start();
		pageApi.load();
		REQUIRE(spy.wait(5000));
		REQUIRE(clock.elapsed() < 3000);
		REQUIRE(CustomNetworkAccessManager::NextFiles.isEmpty());

		// Aborting during the wait cancels the retry.
		site->setSetting("download/throttle_retry", 3600, 60);
		CustomNetworkAccessManager::NextFiles.clear();
		for (int i = 0; i < 2; ++i) {
			CustomNetworkAccessManager::NextFiles.enqueue("429");
		}
		spy.clear();
		pageApi.load();
		QTest::qWait(2000);
		pageApi.abort();
		REQUIRE_FALSE(spy.wait(500));
		REQUIRE(CustomNetworkAccessManager::NextFiles.size() == 1);
		CustomNetworkAccessManager::NextFiles.clear();
	}

	SECTION("A second page waits for the same limit instead of failing")
	{
		// Every page of a limited site waits out one shared limit and retries: dropping the followers made
		// searches come back with only the pictures of whichever request happened to be first.
		Site *site = sites.first();
		// The shortest real wait (1 s) still proves the follower waits and retries instead of failing.
		site->setSetting("download/throttle_retry", 1, 60);
		CustomNetworkAccessManager::NextFiles.clear();
		CustomNetworkAccessManager::NextFiles.enqueue("429");
		CustomNetworkAccessManager::NextFiles.enqueue("429");

		QStringList tags = QStringList() << "test";
		Page waiting(profile, site, sites, tags);
		PageApi waitingApi(&waiting, profile, site, site->getApis().first(), tags);
		QSignalSpy waitingSpy(&waitingApi, &PageApi::finishedLoading);
		waitingApi.load(); // 429, then waits out the site's retry window.
		QTest::qWait(500);
		REQUIRE(waitingSpy.isEmpty());

		Page follower(profile, site, sites, tags);
		PageApi followerApi(&follower, profile, site, site->getApis().first(), tags);
		QSignalSpy followerSpy(&followerApi, &PageApi::finishedLoading);
		followerApi.load(); // The same limit, moments later: same wait, then a retry.
		REQUIRE(followerSpy.wait(30000));
		// It retried instead of giving up, and both queued replies were used.
		REQUIRE(CustomNetworkAccessManager::NextFiles.isEmpty());
		waitingApi.abort();
	}

	SECTION("A new request waits for a cooldown another request started")
	{
		// Starting a search on a site that is visibly cooling down used to send the request anyway and get a
		// 429 back. It now waits for the same deadline, so a search costs one wait instead of two failures.
		Site *site = sites.first();
		site->setSetting("download/throttle_retry", 3600, 60);
		CustomNetworkAccessManager::NextFiles.clear();
		CustomNetworkAccessManager::NextFiles.enqueue("429");

		QStringList tags = QStringList() << "test";
		Page limited(profile, site, sites, tags);
		PageApi limitedApi(&limited, profile, site, site->getApis().first(), tags);
		limitedApi.load(); // 429: starts the site's cooldown.
		QTest::qWait(300);
		REQUIRE(site->rateLimitRemaining() > 0);

		// The queue is empty now: a request sent during the cooldown would fail at once with an error.
		Page fresh(profile, site, sites, tags);
		PageApi freshApi(&fresh, profile, site, site->getApis().first(), tags);
		QSignalSpy spy(&freshApi, &PageApi::finishedLoading);
		freshApi.load();
		QTest::qWait(300);
		REQUIRE(spy.isEmpty());
		REQUIRE(CustomNetworkAccessManager::NextFiles.isEmpty());

		// Aborting cancels the wait at once.
		freshApi.abort();
		REQUIRE_FALSE(spy.wait(300));
		limitedApi.abort();
		CustomNetworkAccessManager::NextFiles.clear();
	}
}

TEST_CASE("PageApi pagination uses response evidence and the effective API limit")
{
	setupSource("Danbooru (2.0)");
	setupSite("Danbooru (2.0)", "danbooru.donmai.us");
	const QScopedPointer<Profile> profile(makeProfile());
	auto *site = profile->getSites().value("danbooru.donmai.us");
	REQUIRE(site != nullptr);
	site->setAutoLogin(false);
	Page parentPage(profile.data(), site, {site}, QStringList{"forest"}, 2, 400);
	REQUIRE(parentPage.imagesPerPage() == 200);
	REQUIRE(QUrlQuery(parentPage.url()).queryItemValue("limit") == "200");

	QJSEngine engine;
	QMutex mutex;
	QJSValue source = engine.evaluate(R"(({
		apis: {json: {maxLimit: 2, search: {
			url: function(query, opts) { return "/posts.json?page=" + query.page + "&limit=" + opts.limit; },
			parse: function(src) { return JSON.parse(src); }
		}}}
	}))");
	JavascriptApi api(&engine, source, &mutex, "json");
	PageApi page(&parentPage, profile.data(), site, &api, QStringList{"forest"}, 2, 400);
	REQUIRE(page.imagesPerPage() == 2);
	REQUIRE(QUrlQuery(page.url()).queryItemValue("limit") == "2");
	REQUIRE_FALSE(page.hasNext());

	QTemporaryFile response;
	REQUIRE(response.open());
	auto load = [&](const QByteArray &json) {
		REQUIRE(response.resize(0));
		REQUIRE(response.seek(0));
		REQUIRE(response.write(json) == json.size());
		REQUIRE(response.flush());
		CustomNetworkAccessManager::NextFiles.enqueue(response.fileName());
		QSignalSpy finished(&page, &PageApi::finishedLoading);
		page.load();
		REQUIRE(finished.wait());
		REQUIRE(finished.size() == 1);
		REQUIRE(finished.first().at(1).value<PageApi::LoadResult>() == PageApi::Ok);
	};
	const QByteArray image = R"({"id":7,"md5":"0123456789abcdef0123456789abcdef","file_url":"https://example.com/forest.png","tags":"forest"})";

	SECTION("Tag upper bounds and short unknown pages do not end a search")
	{
		load("{\"images\":[" + image + "],\"tags\":[{\"name\":\"forest\",\"count\":1}]}");
		REQUIRE(page.imagesCount() == 1);
		REQUIRE(page.pagesCount() == 1);
		REQUIRE_FALSE(page.isImageCountSure());
		REQUIRE(page.hasNext());
		load(R"({"images":[]})");
		REQUIRE_FALSE(page.hasNext());
	}
	SECTION("Advancing cursor wins over a stale exact total")
	{
		load("{\"images\":[" + image + "],\"pageCount\":2,\"urlNextPage\":\"/posts.json?after=next\"}");
		REQUIRE(page.pagesCount(false) == 2);
		REQUIRE(page.hasNext());
		PageInformation previous = page.pageInformation();
		PageApi next(&parentPage, profile.data(), site, &api, QStringList{"forest"}, 3, 400, PostFilter(), false, nullptr, 0, previous);
		REQUIRE(QUrlQuery(next.url()).queryItemValue("after") == "next");
		// Reload must not retain the old cursor or mark an estimate as exact.
		load("{\"images\":[" + image + "],\"tags\":[{\"name\":\"forest\",\"count\":1}]}");
		REQUIRE(page.nextPage().isEmpty());
		REQUIRE_FALSE(page.isPageCountSure());
		REQUIRE_FALSE(page.isImageCountSure());
		REQUIRE(page.hasNext());
	}
	SECTION("Known final and empty pages stop, including a nonadvancing cursor")
	{
		load("{\"images\":[" + image + "],\"imageCount\":4}");
		REQUIRE(page.pagesCount(false) == 2);
		REQUIRE_FALSE(page.hasNext());
		load("{\"images\":[],\"urlNextPage\":\"" + page.url().toString().toUtf8() + "\"}");
		REQUIRE_FALSE(page.hasNext());
	}
	SECTION("A nonadvancing cursor stops even when the response contains pictures")
	{
		load("{\"images\":[" + image + "],\"urlNextPage\":\"" + page.url().toString().toUtf8() + "\"}");
		REQUIRE(page.pageImageCount() == 1);
		REQUIRE(page.pagesCount(false) == -1);
		REQUIRE_FALSE(page.hasNext());
	}
	SECTION("Post filtering never hides continuation evidence")
	{
		PageApi filtered(&parentPage, profile.data(), site, &api, QStringList{"forest"}, 2, 400, PostFilter(QStringList{"-forest"}));
		const QByteArray json = "{\"images\":[" + image + "]}";
		REQUIRE(response.write(json) == json.size());
		REQUIRE(response.flush());
		CustomNetworkAccessManager::NextFiles.enqueue(response.fileName());
		QSignalSpy finished(&filtered, &PageApi::finishedLoading);
		filtered.load();
		REQUIRE(finished.wait());
		REQUIRE(filtered.images().isEmpty());
		REQUIRE(filtered.pageImageCount() == 1);
		REQUIRE(filtered.filteredImageCount() == 1);
		REQUIRE(filtered.hasNext());
	}
	SECTION("Forced API page size still honors the requested smart result cap")
	{
		source.property("apis").property("json").setProperty("forcedLimit", 5);
		PageApi forced(&parentPage, profile.data(), site, &api, QStringList{"forest"}, 1, 1, PostFilter(), true);
		REQUIRE(forced.imagesPerPage() == 5);
		const QByteArray json = "{\"images\":[" + image + "," + image + "],\"imageCount\":10}";
		REQUIRE(response.write(json) == json.size());
		REQUIRE(response.flush());
		CustomNetworkAccessManager::NextFiles.enqueue(response.fileName());
		QSignalSpy finished(&forced, &PageApi::finishedLoading);
		forced.load();
		REQUIRE(finished.wait());
		REQUIRE(forced.images().size() == 1);
		REQUIRE(forced.pageImageCount() == 2);
		REQUIRE(forced.pagesCount(false) == 2);
		REQUIRE(forced.hasNext());
	}
	SECTION("Fixed-size source pages are joined to fill the requested page")
	{
		source.property("apis").property("json").setProperty("forcedLimit", 3);
		PageApi joined(&parentPage, profile.data(), site, &api, QStringList{"forest"}, 2, 5);
		REQUIRE(joined.imagesPerPage() == 5);
		REQUIRE(QUrlQuery(joined.url()).queryItemValue("page") == "2");
		REQUIRE(QUrlQuery(joined.url()).queryItemValue("limit") == "3");
		// Items 5-9 of the search live on source pages 2-4 (items 3-11); the last one is short, so the search ends there.
		QList<QTemporaryFile*> files;
		for (const auto &ids : QList<QList<int>> {{3, 4, 5}, {6, 7, 8}, {9}}) {
			QStringList posts;
			for (const int id : ids) {
				posts.append(QStringLiteral(R"({"id":%1,"md5":"%2","file_url":"https://example.com/%1.png","tags":"forest"})").arg(id).arg(id, 32, 16, QChar('0')));
			}
			auto *file = new QTemporaryFile(&joined);
			REQUIRE(file->open());
			file->write("{\"images\":[" + posts.join(',').toUtf8() + "]}");
			file->flush();
			CustomNetworkAccessManager::NextFiles.enqueue(file->fileName());
		}
		QSignalSpy finished(&joined, &PageApi::finishedLoading);
		joined.load();
		REQUIRE(finished.wait());
		REQUIRE(finished.size() == 1);
		REQUIRE(QUrlQuery(joined.url()).queryItemValue("page") == "4");
		QList<qulonglong> ids;
		for (const auto &image : joined.images()) {
			ids.append(image->id());
		}
		REQUIRE(ids == QList<qulonglong> {5, 6, 7, 8, 9});
		REQUIRE_FALSE(joined.hasNext());
	}
	SECTION("A saved address never replaces a joined page")
	{
		// A restored tab hands back the last address each API read. For a joined page that is the last of
		// the source's own pages, and replaying it used to show the wrong slice with the wrong size.
		source.property("apis").property("json").setProperty("forcedLimit", 3);
		SearchQuery query(QStringList{"forest"});
		query.urls.insert(api.getName(), QStringLiteral("https://danbooru.donmai.us/posts.json?page=9&limit=3"));
		PageApi joined(&parentPage, profile.data(), site, &api, query, 1, 5);
		REQUIRE(joined.joinsSitePages());
		REQUIRE(joined.imagesPerPage() == 5);
		REQUIRE(QUrlQuery(joined.url()).queryItemValue("page") == "1");
		// Without joining, the saved address is still what gets loaded.
		source.property("apis").property("json").setProperty("forcedLimit", 0);
		PageApi plain(&parentPage, profile.data(), site, &api, query, 1, 5);
		REQUIRE_FALSE(plain.joinsSitePages());
		REQUIRE(QUrlQuery(plain.url()).queryItemValue("page") == "9");
	}
	SECTION("An empty answer from a data API is an empty page, not a failure")
	{
		QTemporaryFile empty;
		REQUIRE(empty.open());
		CustomNetworkAccessManager::NextFiles.enqueue(empty.fileName());
		QSignalSpy finished(&page, &PageApi::finishedLoading);
		page.load();
		REQUIRE(finished.wait());
		REQUIRE(finished.size() == 1);
		REQUIRE(finished.first().at(1).value<PageApi::LoadResult>() == PageApi::Ok);
		REQUIRE(page.images().isEmpty());
		REQUIRE(page.errors().isEmpty());
		REQUIRE_FALSE(page.hasNext());
	}
}
