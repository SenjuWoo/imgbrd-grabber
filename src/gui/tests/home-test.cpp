#include <QApplication>
#include <QFile>
#include <QSpinBox>
#include <QFileInfo>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QTableWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedPointer>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include "catch.h"
#include "custom-network-access-manager.h"
#include "discover-dialogs.h"
#include "discovery-feed.h"
#include "models/image.h"
#include "models/library-recommendations.h"
#include "models/library-store.h"
#include "models/profile.h"
#include "models/site.h"
#include "source-helpers.h"
#include "tabs/home-tab.h"
#include "tabs/search-tab.h"
#include "tabs/tabs-loader.h"
#include "tabs/tag-tab.h"
#include "tags/tag.h"
#include "ui/image-grid.h"
#include "ui/toast.h"
#include "viewer/viewer-window.h"

namespace
{
	QString saveRated(Profile *profile, int id, const QString &md5, const QString &tags, bool favorite, Site *site = nullptr)
	{
		Image image(site != nullptr ? site : profile->getSites().value("danbooru.donmai.us"), {{"id", QString::number(id)}, {"md5", md5},
			{"file_url", "https://test.invalid/" + QString::number(id) + ".png"}, {"tags", tags}}, profile);
		QList<Tag> imageTags;
		for (const auto &tag : tags.split(' ', Qt::SkipEmptyParts)) {
			imageTags.append(Tag(tag, "general"));
		}
		image.setTags(imageTags);
		QPixmap preview(64, 80);
		preview.fill(Qt::darkGreen);
		image.setPreviewImage(preview);
		const QString key = profile->library()->saveImage(image);
		REQUIRE(!key.isEmpty());
		REQUIRE((favorite ? profile->library()->setFavorite(key, true) : profile->library()->setLiked(key, true)));
		return key;
	}

	Site *jsonDanbooru(Profile *profile)
	{
		auto *site = profile->getSites().value("danbooru.donmai.us");
		REQUIRE(site != nullptr);
		site->setSetting("sources/usedefault", false, true);
		site->setSetting("sources/source_1", "Json", "Xml");
		site->setSetting("sources/source_2", "", "Json");
		site->setSetting("sources/source_3", "", "Regex");
		site->setSetting("sources/source_4", "", "Rss");
		site->loadConfig();
		profile->getSettings()->setValue("sites", QStringList{site->url()});
		return site;
	}

	QString writePreview(const QTemporaryDir &directory, const QString &name, const QColor &color)
	{
		QImage image(48, 60, QImage::Format_RGB32);
		image.fill(color);
		const QString path = directory.filePath(name);
		REQUIRE(image.save(path));
		return path;
	}

	QString writePosts(const QTemporaryDir &directory, const QString &name, const QJsonArray &posts)
	{
		QFile file(directory.filePath(name));
		REQUIRE(file.open(QIODevice::WriteOnly));
		REQUIRE(file.write(QJsonDocument(posts).toJson()) > 0);
		return file.fileName();
	}

	QJsonObject post(int id, const QString &md5, const QString &tags)
	{
		return {{"id", id}, {"md5", md5}, {"file_url", QStringLiteral("https://test.invalid/%1.png").arg(id)}, {"tag_string", tags}, {"image_width", 800}, {"image_height", 1000}};
	}

	// A well-sampled source, so Discover searches right away instead of sampling newest posts first.
	void seedTagBackground(Profile *profile, const QString &website)
	{
		const QJsonObject background {{website, QJsonObject {{"posts", 400}, {"tags", QJsonObject {{"forest", 4}}}}}};
		QFile file(DiscoveryFeed::statePath(profile->getPath()));
		REQUIRE(file.open(QIODevice::WriteOnly));
		REQUIRE(file.write(QJsonDocument(QJsonObject {{"version", 2}, {"background", background}}).toJson()) > 0);
	}

	// Two sources of the same type with one rated tag each, so every Discover round asks both of them once.
	Profile *twoSourceProfile(const QTemporaryDir &directory)
	{
		const QString sourceDir = QDir::cleanPath(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath() + "/../../sites");
		const QString target = directory.path() + "/sites/Danbooru (2.0)";
		REQUIRE(QDir().mkpath(target + "/second.test"));
		{
			QFile sites(target + "/sites.txt");
			REQUIRE(sites.open(QIODevice::WriteOnly));
			REQUIRE(sites.write("danbooru.donmai.us\nsecond.test") > 0);
		}
		REQUIRE(QFile::copy(sourceDir + "/Danbooru (2.0)/danbooru.donmai.us/defaults.ini", target + "/second.test/defaults.ini"));
		Profile *profile = makeLibraryProfile(directory.path());
		Site *first = jsonDanbooru(profile);
		Site *second = profile->getSites().value("second.test");
		REQUIRE(second != nullptr);
		second->setSetting("sources/usedefault", false, true);
		second->setSetting("sources/source_1", "Json", "Xml");
		second->setSetting("sources/source_2", "", "Json");
		second->setSetting("sources/source_3", "", "Regex");
		second->setSetting("sources/source_4", "", "Rss");
		second->loadConfig();
		profile->getSettings()->setValue("sites", QStringList{first->url(), second->url()});
		{
			// Each source knows one of the two tags, so every batch has a request for each of them.
			const QJsonObject forests {{"posts", 400}, {"tags", QJsonObject {{"forest", 4}}}};
			const QJsonObject rivers {{"posts", 400}, {"tags", QJsonObject {{"river", 4}}}};
			QFile file(DiscoveryFeed::statePath(profile->getPath()));
			REQUIRE(file.open(QIODevice::WriteOnly));
			REQUIRE(file.write(QJsonDocument(QJsonObject {{"version", 2}, {"background", QJsonObject {{first->url(), forests}, {second->url(), rivers}}}}).toJson()) > 0);
		}
		// Discover searches a general tag on the sources where it was rated, so each source gets its own.
		saveRated(profile, 801, QString(32, '8'), "forest", true);
		saveRated(profile, 802, QString(32, '9'), "river", true, second);
		return profile;
	}
}

TEST_CASE("Discover learns from ratings and hides rated, blacklisted and dismissed pictures", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	const QString rated = saveRated(profile.data(), 801, "22222222222222222222222222222222", "forest", true);
	profile->addBlacklistedTag("spiders");
	const QString posts = writePosts(directory, "posts.json", {
		post(901, "11111111111111111111111111111111", "forest river"),
		post(801, "22222222222222222222222222222222", "forest"), // Already favorited.
		post(903, "33333333333333333333333333333333", "forest spiders"), // Blacklisted.
		post(904, "44444444444444444444444444444444", "forest lake"),
	});
	CustomNetworkAccessManager::NextFiles.enqueue(posts);
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	auto *grid = home.grid();
	auto *model = grid->gridModel();
	REQUIRE(QTest::qWaitFor([model]() { return model->rowCount() == 2; }, 8000));
	QStringList ids;
	for (const auto &key : model->keys()) {
		ids.append(QString::number(home.feed()->image(key)->id()));
		REQUIRE(model->item(model->row(key)).tooltip.contains("Because you like forest"));
	}
	ids.sort();
	REQUIRE(ids == QStringList {"901", "904"});
	REQUIRE(home.findChild<QLabel*>("pageSubtitle")->text().contains("1 favorite"));

	// Keyboard: L likes, L again removes it again, F favorites. Like and Favorite stay exclusive.
	const QString first = model->item(0).key;
	grid->setFocus();
	grid->selectionModel()->select(model->index(0), QItemSelectionModel::ClearAndSelect);
	grid->setCurrentIndex(model->index(0));
	QTest::keyClick(grid, Qt::Key_L);
	const QString libraryKey = profile->library()->keyForImage(*home.feed()->image(first));
	REQUIRE(profile->library()->entry(libraryKey).liked);
	// The search that found it gets credit once, for later batches.
	REQUIRE(home.feed()->feedback().value("forest").shown == 2);
	REQUIRE(home.feed()->feedback().value("forest").rated == 1);
	REQUIRE(model->item(0).liked);
	REQUIRE(profile->library()->entry(libraryKey).image.value("website").toString() == site->url());
	QTest::keyClick(grid, Qt::Key_L);
	// Un-rating asks whether to remove the picture from Library too.
	QMessageBox *ask = nullptr;
	REQUIRE(QTest::qWaitFor([&ask]() {
		for (auto *widget : QApplication::topLevelWidgets()) {
			auto *box = qobject_cast<QMessageBox*>(widget);
			ask = box != nullptr && box->isVisible() ? box : ask;
		}
		return ask != nullptr;
	}, 3000));
	REQUIRE(ask->text().contains("no longer liked"));
	for (auto *button : ask->buttons()) {
		if (button->text() == "Remove") {
			button->click();
		}
	}
	REQUIRE(QTest::qWaitFor([&]() { return !profile->library()->contains(libraryKey); }, 3000));
	QTest::keyClick(grid, Qt::Key_F);
	REQUIRE(profile->library()->entry(libraryKey).favorite);
	REQUIRE_FALSE(profile->library()->entry(libraryKey).liked);
	REQUIRE(model->item(0).favorite);

	// Hide: gone from the feed and remembered across sessions.
	const QString second = model->item(1).key;
	grid->selectionModel()->select(model->index(1), QItemSelectionModel::ClearAndSelect);
	QTest::keyClick(grid, Qt::Key_X);
	REQUIRE(model->rowCount() == 1);
	REQUIRE(home.feed()->dismissedCount() == 1);
	QFile state(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(state.open(QIODevice::ReadOnly));
	const auto saved = QJsonDocument::fromJson(state.readAll()).object();
	REQUIRE(saved.value("hidden").toArray().contains(second));
	// Shown pictures count as seen only once the next batch is fetched, so this one is not marked seen yet.
	REQUIRE_FALSE(home.feed()->isSeen(second));
	REQUIRE(profile->library()->entry(rated).favorite);
	REQUIRE(home.feed()->feedback().value("forest").rated == 1);
	REQUIRE(home.feed()->feedback().value("forest").shown == 4); // Hiding counts more than scrolling past.
	REQUIRE(saved.value("feedback").toObject().value("forest").toArray().at(0).toDouble() == 4);

	// Double-clicking a picture opens it in a visible viewer.
	const QRect tile(grid->visualRect(model->index(0)).topLeft(), grid->tileSize());
	QTest::mouseDClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, tile.center() - QPoint(0, tile.height() / 4));
	QWidget *viewer = nullptr;
	REQUIRE(QTest::qWaitFor([&viewer]() {
		for (auto *widget : QApplication::topLevelWidgets()) {
			if (qobject_cast<ViewerWindow*>(widget) != nullptr && widget->isVisible()) {
				viewer = widget;
			}
		}
		return viewer != nullptr;
	}, 3000));
	viewer->close();
	// The viewer deletes itself later and saves its video volume then. That must happen while this profile
	// exists: afterwards it wrote a settings.ini into the temp folder that was already removed.
	QCoreApplication::sendPostedEvents(viewer, QEvent::DeferredDelete);
}

TEST_CASE("Discover samples newest posts to learn how common tags are on each source", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	// All three searches go out at once, so the mocked replies are taken in order.
	site->setSetting("download/throttle_page", 0, 1);
	site->loadConfig();
	saveRated(profile.data(), 801, "22222222222222222222222222222222", "forest", true);
	profile->addBlacklistedTag("spiders");
	const QString posts = writePosts(directory, "posts.json", {
		post(901, "11111111111111111111111111111111", "forest river"),
		post(801, "22222222222222222222222222222222", "forest"),
		post(903, "33333333333333333333333333333333", "forest spiders"),
		post(904, "44444444444444444444444444444444", "forest lake"),
	});
	// One newest-post sample (one source still being learned) and the "forest" search, in any order, then two previews.
	for (int i = 0; i < 2; ++i) {
		CustomNetworkAccessManager::NextFiles.enqueue(posts);
	}
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	auto *model = home.grid()->gridModel();
	REQUIRE(QTest::qWaitFor([&home]() { return !home.feed()->isBusy() && home.grid()->gridModel()->rowCount() == 2; }, 8000));
	REQUIRE(model->rowCount() == 2); // Samples still never show rated, blacklisted or repeated pictures.
	// Every valid sampled post counts, rated and blacklisted ones too: they are part of what the source has.
	REQUIRE(home.feed()->background().posts(site->url()) == 4);
	QFile state(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(state.open(QIODevice::ReadOnly));
	const auto saved = QJsonDocument::fromJson(state.readAll()).object();
	REQUIRE(TagBackground::fromJson(saved.value("background").toObject()).frequency("forest") < 0); // Not yet well sampled.
	REQUIRE(saved.value("background").toObject().value(site->url()).toObject().value("posts").toDouble() == 4);
}

TEST_CASE("Discover marks shown pictures seen only once the next batch is fetched", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, '8'), "forest", true);
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "posts.json", {
		post(901, QString(32, '1'), "forest river"),
		post(902, QString(32, '2'), "forest lake"),
	}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	auto *feed = home.feed();
	REQUIRE(QTest::qWaitFor([&home]() { return !home.feed()->isBusy() && home.grid()->gridModel()->rowCount() == 2; }, 8000));
	const QString first = home.grid()->gridModel()->item(0).key;
	const QString second = home.grid()->gridModel()->item(1).key;
	// Loaded and on screen, but not asked past: still in the repeat window.
	REQUIRE_FALSE(feed->isSeen(first));
	REQUIRE_FALSE(feed->isSeen(second));

	feed->fetchMore(); // Asking for the next batch is what marks the shown one seen.
	REQUIRE(feed->isSeen(first));
	REQUIRE(feed->isSeen(second));
}

TEST_CASE("Discover reports failed sources and starts fresh without ratings", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	jsonDanbooru(profile.data());
	for (int i = 0; i < 6; ++i) {
		CustomNetworkAccessManager::NextFiles.enqueue("500");
	}
	HomeTab home(profile.data(), nullptr);
	home.resize(900, 700);
	home.show();
	REQUIRE(home.findChild<QLabel*>("pageSubtitle")->text().contains("Fresh pictures"));
	auto *status = home.findChild<QLabel*>("homeStatus");
	REQUIRE(QTest::qWaitFor([status]() { return status->text().contains("did not respond"); }, 8000));
	REQUIRE(home.grid()->gridModel()->rowCount() == 0);
	REQUIRE_FALSE(home.findChild<QFrame*>("homeAiBanner")->isVisible()); // Nothing to compare with yet.
}

TEST_CASE("Picture grid shows actions only on selected tiles and fills the width", "[library][grid]")
{
	ImageGridView grid;
	grid.resize(900, 600);
	grid.setDensity(1);
	QList<ImageGridItem> items;
	for (int i = 0; i < 30; ++i) {
		QPixmap pixmap(60, 90);
		pixmap.fill(QColor::fromHsv(i * 12, 200, 200));
		items.append({QString::number(i), pixmap, {}, QString("Picture %1").arg(i), {}, {}, i == 0, i == 1, 0});
	}
	grid.gridModel()->setItems(items);
	grid.show();
	QApplication::processEvents();
	const int columns = grid.viewport()->width() / grid.gridSize().width();
	REQUIRE(columns >= 3);
	REQUIRE(grid.viewport()->width() - columns * grid.gridSize().width() < grid.gridSize().width());
	REQUIRE(grid.tileSize().height() > grid.tileSize().width()); // 4:5 portrait tiles.

	const QModelIndex index = grid.gridModel()->index(2);
	const QRect tile(grid.visualRect(index).topLeft(), grid.tileSize());
	const QPoint likeButton = grid.actionRect(tile, 0).center();
	REQUIRE(grid.actionAt(index, likeButton) == -1); // Clean tiles until selected.
	QSignalSpy actions(&grid, &ImageGridView::actionTriggered);
	QSignalSpy opened(&grid, &ImageGridView::openRequested);
	QTest::mouseClick(grid.viewport(), Qt::LeftButton, Qt::NoModifier, tile.center());
	REQUIRE(grid.selectedKeys() == QStringList {"2"});
	REQUIRE(grid.actionAt(index, likeButton) == 0);
	QTest::mouseClick(grid.viewport(), Qt::LeftButton, Qt::NoModifier, likeButton);
	REQUIRE(actions.count() == 1);
	REQUIRE(actions.first().at(0).value<ImageGridView::Action>() == ImageGridView::Like);
	REQUIRE(actions.first().at(1).toStringList() == QStringList {"2"});
	REQUIRE(grid.selectedKeys() == QStringList {"2"}); // Action clicks keep the selection.
	QTest::keyClick(&grid, Qt::Key_Return);
	REQUIRE(opened.count() == 1);
	QTest::keyClick(&grid, Qt::Key_D);
	REQUIRE(actions.last().at(0).value<ImageGridView::Action>() == ImageGridView::Download);

	grid.gridModel()->setRating("2", false, true);
	REQUIRE(grid.gridModel()->item(2).favorite);
	grid.gridModel()->remove("2");
	REQUIRE(grid.gridModel()->rowCount() == 29);
	REQUIRE(grid.gridModel()->row("3") == 2);
	grid.gridModel()->append({{QString("3"), {}, {}, {}, {}, {}, false, false, 0}});
	REQUIRE(grid.gridModel()->rowCount() == 29); // Duplicate keys are ignored.
}

TEST_CASE("Home and movable search tabs retain named and numeric session identities", "[library][home][session]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("preloadAllTabs", false);
	QTabWidget tabs;
	tabs.setMovable(true);
	auto *first = new TagTab(profile.data(), nullptr, nullptr);
	auto *second = new TagTab(profile.data(), nullptr, nullptr);
	first->setTags("forest", false);
	second->setTags("city", false);
	auto *home = new HomeTab(profile.data(), nullptr);
	tabs.addTab(first, "Forest");
	tabs.addTab(second, "City");
	tabs.addTab(home, "Home");
	tabs.tabBar()->moveTab(2, 0);
	QList<SearchTab*> searches {first, second};
	const QString path = directory.filePath("tabs.json");
	REQUIRE(TabsLoader::save(path, searches, home));
	QList<SearchTab*> restored;
	QVariant current;
	REQUIRE(TabsLoader::load(path, restored, current, profile.data(), nullptr, nullptr));
	REQUIRE(current.toString() == "home");
	REQUIRE(restored.size() == 2);
	REQUIRE(restored.first()->tags() == "forest");
	REQUIRE(restored.last()->tags() == "city");
	qDeleteAll(restored);
	restored.clear();
	REQUIRE(TabsLoader::save(path, searches, second));
	REQUIRE(TabsLoader::load(path, restored, current, profile.data(), nullptr, nullptr));
	REQUIRE(current.toInt() == 1);
	REQUIRE(tabs.indexOf(second) != current.toInt());
	REQUIRE(restored.value(current.toInt())->tags() == "city");
	qDeleteAll(restored);
}

namespace
{
	QImage paintedArt(QColor accent, const QSize &size = QSize(240, 300))
	{
		QImage art(size, QImage::Format_RGB32);
		art.fill(QColor(30, 40, 90));
		QPainter painter(&art);
		for (int i = 0; i < 10; ++i) {
			painter.fillRect(QRectF(size.width() * (i % 5) / 5.0, size.height() * (i / 5) / 2.0 + i * 3, size.width() / 7.0, size.height() / 5.0), QColor::fromHsv((i * 37 + accent.hue()) % 360, 220, 230));
		}
		return art;
	}

	QString writeArt(const QTemporaryDir &directory, const QString &name, const QImage &art)
	{
		const QString path = directory.filePath(name);
		REQUIRE(art.save(path));
		return path;
	}
}

TEST_CASE("Discover never shows Library pictures, even copies from other sources", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	// Liked earlier from another post: same picture, different file.
	const QImage liked = paintedArt(Qt::red);
	Image saved(site, {{"id", "700"}, {"md5", QString(32, '7')}, {"file_url", "https://test.invalid/700.png"}, {"tags", "forest"}}, profile.data());
	saved.setTags({Tag("forest", "general")});
	saved.setPreviewImage(QPixmap::fromImage(liked));
	const QString key = profile->library()->saveImage(saved);
	REQUIRE(profile->library()->setLiked(key, true));
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "posts.json", {
		post(901, QString(32, '1'), "forest river"),
		post(902, QString(32, '2'), "forest lake"),
		post(903, QString(32, '3'), "forest edit"),
	}));
	CustomNetworkAccessManager::NextFiles.enqueue(writeArt(directory, "copy.jpg", liked.scaled(120, 150, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)));
	CustomNetworkAccessManager::NextFiles.enqueue(writeArt(directory, "other.png", paintedArt(Qt::blue).mirrored(true, false)));
	// An edit of the liked picture (a caption added) is another picture: it shows up.
	QImage edit = liked;
	QPainter painter(&edit);
	painter.fillRect(QRect(20, 20, 140, 120), Qt::black);
	painter.end();
	CustomNetworkAccessManager::NextFiles.enqueue(writeArt(directory, "edit.png", edit));

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	auto *model = home.grid()->gridModel();
	REQUIRE(QTest::qWaitFor([&home, model]() { return !home.feed()->isBusy() && model->rowCount() > 0; }, 8000));
	REQUIRE(model->rowCount() == 2);
	QList<qulonglong> shown;
	for (int row = 0; row < model->rowCount(); ++row) {
		shown.append(home.feed()->image(model->item(row).key)->id());
	}
	REQUIRE(shown.contains(902));
	REQUIRE(shown.contains(903));
	for (int row = 0; row < model->rowCount(); ++row) {
		if (home.feed()->image(model->item(row).key)->id() == 902) {
			REQUIRE(model->item(row).tooltip.contains("Matches your taste: forest"));
		}
	}
}

TEST_CASE("Discover lets users say what is not interesting, undo it and restore hidden pictures", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, '8'), "forest", true);
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "posts.json", {
		post(901, QString(32, '1'), "forest river"),
		post(902, QString(32, '2'), "forest lake"),
	}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	auto *grid = home.grid();
	auto *model = grid->gridModel();
	REQUIRE(QTest::qWaitFor([&home, model]() { return !home.feed()->isBusy() && model->rowCount() == 2; }, 8000));
	auto *feed = home.feed();

	// X hides at once; Undo in the toast brings the picture back where it was.
	const QString first = model->item(0).key;
	grid->setFocus();
	grid->selectionModel()->select(model->index(0), QItemSelectionModel::ClearAndSelect);
	QTest::keyClick(grid, Qt::Key_X);
	REQUIRE(model->rowCount() == 1);
	REQUIRE(feed->dismissedCount() == 1);
	auto *toast = home.findChild<Toast*>(QString(), Qt::FindDirectChildrenOnly);
	REQUIRE(toast != nullptr);
	REQUIRE(toast->text().contains("Undo"));
	emit toast->linkActivated("action");
	REQUIRE(model->rowCount() == 2);
	REQUIRE(model->item(0).key == first);
	REQUIRE(feed->dismissedCount() == 0);
	REQUIRE(feed->taste().weight("river") >= 0); // Its tags were not held against it.

	// Naming a tag affects only that tag, and the picture can be restored later.
	const QString lakeKey = feed->image(model->item(1).key)->id() == 902 ? model->item(1).key : model->item(0).key;
	feed->dismiss(lakeKey, {"lake"}, false);
	REQUIRE(feed->tuning().tags.value("lake") == TasteTuning::Less);
	REQUIRE(feed->taste().weight("lake") < 0);
	REQUIRE(feed->taste().weight("forest") > 0);
	REQUIRE(feed->hiddenPictures().size() == 1);
	REQUIRE(feed->hiddenPictures().first().image->id() == 902);

	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "c.png", Qt::blue));
	{
		DiscoverHiddenDialog dialog(feed, &home);
		dialog.show();
		auto *list = dialog.findChild<QListWidget*>("discoverHiddenList");
		REQUIRE(list->count() == 1);
		list->item(0)->setSelected(true);
		auto *restore = dialog.findChild<QPushButton*>("discoverRestoreSelected");
		REQUIRE(restore->isEnabled());
		QTest::mouseClick(restore, Qt::LeftButton);
		REQUIRE(list->count() == 0);
		REQUIRE(dialog.restoredCount() == 1);
	}
	REQUIRE(feed->dismissedCount() == 0);
	REQUIRE(feed->hiddenPictures().isEmpty());

	// A search hides pictures Discover never showed, and Never applies to searches too.
	auto searched = QSharedPointer<Image>::create(site, QMap<QString, QString> {{"id", "950"}, {"md5", QString(32, 'e')}, {"file_url", "https://test.invalid/950.png"}, {"tags", "forest spiders"}}, profile.data());
	const QString searchedKey = LibraryStore::imageKey(*searched);
	feed->dismiss(searchedKey, {"spiders"}, true, searched);
	REQUIRE(feed->isHidden(searchedKey));
	REQUIRE(feed->neverShown({"forest", "Spiders"}) == "Spiders");
	REQUIRE(feed->hiddenPictures().first().image->id() == 950);
	feed->restore({searchedKey});
	feed->setTuning({});
	REQUIRE_FALSE(feed->isHidden(searchedKey));
	REQUIRE(feed->neverShown({"spiders"}).isEmpty());

	// Hidden pictures and tuning survive a restart.
	feed->dismiss(lakeKey, {"lake"}, false);
	DiscoveryFeed reloaded(profile.data(), nullptr);
	REQUIRE(reloaded.dismissedCount() == 1);
	REQUIRE(reloaded.hiddenPictures().size() == 1);
	REQUIRE(reloaded.tuning().tags.value("lake") == TasteTuning::Less);

	// Pictures hidden before previews were kept still get a row and can be restored one by one.
	QFile state(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(state.open(QIODevice::ReadOnly));
	QJsonObject json = QJsonDocument::fromJson(state.readAll()).object();
	state.close();
	QJsonArray hidden = json.value("hidden").toArray();
	hidden.prepend(QString(64, 'f'));
	json.insert("hidden", hidden);
	REQUIRE(state.open(QIODevice::WriteOnly | QIODevice::Truncate));
	state.write(QJsonDocument(json).toJson());
	state.close();
	DiscoveryFeed legacy(profile.data(), nullptr);
	REQUIRE(legacy.legacyHidden() == QStringList {QString(64, 'f')});
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "d.png", Qt::blue));
	DiscoverHiddenDialog dialog(&legacy, &home);
	auto *list = dialog.findChild<QListWidget*>("discoverHiddenList");
	REQUIRE(list->count() == 2);
	REQUIRE(list->item(1)->text().contains("No preview kept"));
	list->item(1)->setSelected(true);
	QTest::mouseClick(dialog.findChild<QPushButton*>("discoverRestoreSelected"), Qt::LeftButton);
	REQUIRE(legacy.legacyHidden().isEmpty());
	REQUIRE(legacy.dismissedCount() == 1);
}

TEST_CASE("A restore that cannot be saved keeps the picture in the seen history", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());

	auto image = QSharedPointer<Image>::create(site, QMap<QString, QString> {{"id", "961"}, {"md5", QString(32, 'e')}, {"file_url", "https://test.invalid/961.png"}, {"tags", "forest"}}, profile.data());
	const QString key = LibraryStore::imageKey(*image);
	const QString seenPath = QDir(profile->getPath()).filePath("discover-seen.txt");
	{
		QFile seen(seenPath);
		REQUIRE(seen.open(QIODevice::WriteOnly));
		seen.write((key + "\nkeyOther\n").toUtf8());
	}
	QFile stateFile(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(stateFile.open(QIODevice::WriteOnly));
	stateFile.write(QJsonDocument(QJsonObject {{"tuning", QJsonObject {{"seenHours", 0}}}}).toJson());
	stateFile.close();

	DiscoveryFeed feed(profile.data(), nullptr);
	REQUIRE(feed.isSeen(key));
	feed.dismiss(key, {"forest"}, true, image);

	// A directory in place of the history file makes the rewrite fail on every platform: the picture must
	// stay hidden and seen, not look restored while the file still remembers it.
	REQUIRE(QFile::remove(seenPath));
	REQUIRE(QDir().mkpath(seenPath));
	feed.restore({key});
	REQUIRE(feed.isHidden(key));
	REQUIRE(feed.isSeen(key));

	// Once the file can be written again, the same restore goes through and survives a restart.
	REQUIRE(QDir(seenPath).removeRecursively());
	{
		QFile recreated(seenPath);
		REQUIRE(recreated.open(QIODevice::WriteOnly));
	}
	feed.restore({key});
	REQUIRE_FALSE(feed.isHidden(key));
	REQUIRE_FALSE(feed.isSeen(key));
	DiscoveryFeed reloaded(profile.data(), nullptr);
	REQUIRE_FALSE(reloaded.isSeen(key));
	REQUIRE(reloaded.isSeen("keyOther"));
}

TEST_CASE("Restoring a hidden picture forgets it from the permanent history too", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());

	// "Never" with two pictures already remembered, one of which is then hidden and restored.
	auto image = QSharedPointer<Image>::create(site, QMap<QString, QString> {{"id", "960"}, {"md5", QString(32, 'd')}, {"file_url", "https://test.invalid/960.png"}, {"tags", "forest"}}, profile.data());
	const QString key = LibraryStore::imageKey(*image);
	{
		QFile seen(QDir(profile->getPath()).filePath("discover-seen.txt"));
		REQUIRE(seen.open(QIODevice::WriteOnly));
		seen.write((key + "\nkeyOther\n").toUtf8());
	}
	const QJsonObject state {{"tuning", QJsonObject {{"seenHours", 0}}}};
	QFile stateFile(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(stateFile.open(QIODevice::WriteOnly));
	stateFile.write(QJsonDocument(state).toJson());
	stateFile.close();

	DiscoveryFeed feed(profile.data(), nullptr);
	REQUIRE(feed.isSeen(key));
	feed.dismiss(key, {"forest"}, true, image);
	REQUIRE(feed.isHidden(key));
	feed.restore({key});

	// It may come back now, and the rest of the history is untouched.
	REQUIRE_FALSE(feed.isSeen(key));
	REQUIRE(feed.isSeen("keyOther"));

	// Both facts survive a restart: the restored one is gone from the file, the other is still in it.
	DiscoveryFeed reloaded(profile.data(), nullptr);
	REQUIRE_FALSE(reloaded.isSeen(key));
	REQUIRE(reloaded.isSeen("keyOther"));
	QFile check(QDir(profile->getPath()).filePath("discover-seen.txt"));
	REQUIRE(check.open(QIODevice::ReadOnly));
	REQUIRE(check.readAll().contains("keyOther"));
}

TEST_CASE("Restoring a hidden picture takes back its tag preference and its copies on other sources", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	auto image = QSharedPointer<Image>::create(site, QMap<QString, QString> {{"id", "961"}, {"md5", QString(32, 'E')}, {"file_url", "https://test.invalid/961.png"}, {"tags", "forest river"}}, profile.data());
	const QString key = LibraryStore::imageKey(*image);
	const QString alias = "md5:" + QString(32, 'e');
	// A timed window, with the picture and another source's copy of it shown a minute ago.
	const double minuteAgo = double(QDateTime::currentSecsSinceEpoch() - 60);
	const QJsonObject state {{"tuning", QJsonObject {{"seenHours", 24}}}, {"seenAt", QJsonObject {{key, minuteAgo}, {alias, minuteAgo}}}};
	QFile stateFile(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(stateFile.open(QIODevice::WriteOnly));
	stateFile.write(QJsonDocument(state).toJson());
	stateFile.close();

	DiscoveryFeed feed(profile.data(), nullptr);
	REQUIRE(feed.isSeen(key));
	REQUIRE(feed.isSeen(alias));
	feed.dismiss(key, {"forest"}, true, image);
	REQUIRE(feed.neverShown({"forest"}) == "forest");
	feed.restore({key});
	// "Can show up again" is true: the preference hiding it set is gone, and so is the copy's alias.
	REQUIRE(feed.neverShown({"forest"}).isEmpty());
	REQUIRE_FALSE(feed.isSeen(key));
	REQUIRE_FALSE(feed.isSeen(alias));

	// A preference the user set again after hiding is theirs, and stays.
	feed.dismiss(key, {"river"}, false, image);
	TasteTuning tuning = feed.tuning();
	tuning.tags.insert("river", TasteTuning::More);
	feed.setTuning(tuning);
	feed.restore({key});
	REQUIRE(feed.tuning().tags.value("river") == TasteTuning::More);

	DiscoveryFeed reloaded(profile.data(), nullptr);
	REQUIRE(reloaded.neverShown({"forest"}).isEmpty());
	REQUIRE(reloaded.tuning().tags.value("river") == TasteTuning::More);
}

TEST_CASE("Switching from Never to a timed window keeps recently seen pictures out", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	const QJsonObject state {{"tuning", QJsonObject {{"seenHours", 0}}}, {"seenAt", QJsonObject {{"recent", double(QDateTime::currentSecsSinceEpoch() - 60)}}}};
	QFile stateFile(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(stateFile.open(QIODevice::WriteOnly));
	stateFile.write(QJsonDocument(state).toJson());
	stateFile.close();

	DiscoveryFeed feed(profile.data(), nullptr);
	REQUIRE(feed.isSeen("recent"));
	REQUIRE(feed.seenCount() == 1);
	TasteTuning tuning = feed.tuning();
	tuning.seenHours = 24;
	feed.setTuning(tuning);
	// Seen a minute ago: "come back after 24 hours" must hold for it too.
	REQUIRE(feed.isSeen("recent"));
	DiscoveryFeed reloaded(profile.data(), nullptr);
	REQUIRE(reloaded.isSeen("recent"));
}

TEST_CASE("Discover's Never keeps a shown picture out for good, past the 30 000 record cap", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));

	// A profile that chose Never, with more shown pictures than the timed history holds (30 000).
	QJsonObject seenAt;
	for (int i = 0; i < 30050; ++i) {
		seenAt.insert("key" + QString::number(i), double(1));
	}
	const QJsonObject state {
		{"tuning", QJsonObject {{"seenHours", 0}}},
		{"seenAt", seenAt},
	};
	QFile stateFile(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(stateFile.open(QIODevice::WriteOnly));
	stateFile.write(QJsonDocument(state).toJson());
	stateFile.close();

	DiscoveryFeed feed(profile.data(), nullptr);
	// The oldest record used to be forgotten by the cap; "Never" means it stays.
	REQUIRE(feed.isSeen("key0"));
	REQUIRE(feed.seenCount() == 30050);

	// It survives a restart, from its own file rather than the JSON map.
	DiscoveryFeed reloaded(profile.data(), nullptr);
	REQUIRE(reloaded.isSeen("key0"));
	REQUIRE(reloaded.seenCount() == 30050);

	// Forgetting is a deliberate action, and it sticks.
	reloaded.resetSeen();
	REQUIRE_FALSE(reloaded.isSeen("key0"));
	REQUIRE(reloaded.seenCount() == 0);
	DiscoveryFeed after(profile.data(), nullptr);
	REQUIRE_FALSE(after.isSeen("key0"));

	// A timed window still expires on its own: 48 h of history, one record from a week ago.
	QJsonObject old;
	old.insert("keyOld", double(QDateTime::currentSecsSinceEpoch() - 8 * 24 * 3600));
	const QJsonObject timed {
		{"tuning", QJsonObject {{"seenHours", 48}}},
		{"seenAt", old},
	};
	QFile timedFile(DiscoveryFeed::statePath(profile->getPath()));
	REQUIRE(timedFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
	timedFile.write(QJsonDocument(timed).toJson());
	timedFile.close();
	DiscoveryFeed window(profile.data(), nullptr);
	REQUIRE_FALSE(window.isSeen("keyOld"));
}

TEST_CASE("The taste dialog explains Discover and edits focus, variety and tag preferences", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, '8'), "forest", true);
	saveRated(profile.data(), 802, QString(32, '9'), "forest river", false);
	DiscoveryFeed feed(profile.data(), nullptr);
	DiscoverTasteDialog dialog(&feed);
	REQUIRE(dialog.findChild<QLabel*>("discoverHow")->text().contains("How Discover picks pictures"));
	REQUIRE(dialog.findChild<QLabel*>("discoverStats")->text().contains("1 favorite"));
	auto *table = dialog.findChild<QTableWidget*>("discoverTasteTags");
	int forest = -1;
	for (int row = 0; row < table->rowCount(); ++row) {
		forest = table->item(row, 0)->text() == "forest" ? row : forest;
	}
	REQUIRE(forest >= 0);
	REQUIRE(table->item(forest, 3)->text() == "2");
	REQUIRE(dialog.findChild<QPushButton*>("discoverShowHidden")->text().contains("Hidden pictures (0)"));
	for (int row = 0; row < table->rowCount(); ++row) {
		if (table->item(row, 0)->data(Qt::UserRole).toString() == "river") {
			auto *river = static_cast<QComboBox*>(table->cellWidget(row, 5));
			river->setCurrentIndex(river->findData(int(TasteTuning::Neutral)));
		}
	}
	auto *choice = static_cast<QComboBox*>(table->cellWidget(forest, 5));
	choice->setCurrentIndex(choice->findData(int(TasteTuning::Never)));
	dialog.findChild<QLineEdit*>("discoverFocus")->setText("Umbrella, beach");
	auto *variety = dialog.findChild<QComboBox*>("discoverVariety");
	variety->setCurrentIndex(variety->findData(int(TasteTuning::Adventurous)));
	dialog.findChild<QLineEdit*>("discoverNewTag")->setText("rainy day");
	QTest::mouseClick(dialog.findChild<QPushButton*>("discoverAdd3"), Qt::LeftButton); // More
	const QString screenshot = qEnvironmentVariable("GRABBER_TASTE_SCREENSHOT");
	if (!screenshot.isEmpty()) {
		dialog.show();
		QApplication::processEvents();
		REQUIRE(dialog.grab().save(screenshot));
	}
	const auto tuning = dialog.tuning();
	REQUIRE(tuning.focus == QStringList({"umbrella", "beach"}));
	REQUIRE(tuning.variety == TasteTuning::Adventurous);
	REQUIRE(tuning.tags.value("forest") == TasteTuning::Never);
	REQUIRE(tuning.tags.value("rainy_day") == TasteTuning::More);
	REQUIRE(tuning.tags.value("river") == TasteTuning::Neutral);
	feed.setTuning(tuning);
	REQUIRE(feed.taste().blocks({"forest"}));
	REQUIRE(feed.taste().weight("river") == 0);
	REQUIRE(feed.taste().queries({site->url()}, 5, 3).first().reason.contains("focus"));

	QTest::mouseClick(dialog.findChild<QPushButton*>("discoverResetTuning"), Qt::LeftButton);
	REQUIRE(dialog.tuning().isNeutral());
}

TEST_CASE("Discover resets tag preferences softly and can start the taste over", "[library][home][discovery]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, '8'), "forest", true);
	saveRated(profile.data(), 802, QString(32, '9'), "forest river", false);

	DiscoveryFeed feed(profile.data(), nullptr);
	TasteTuning tuning = feed.tuning();
	tuning.tags.insert("forest", TasteTuning::Never);
	tuning.tags.insert("river", TasteTuning::Less);
	tuning.tags.insert("lake", TasteTuning::More);
	tuning.tags.insert("sunset", TasteTuning::Neutral);
	tuning.focus = {"beach"};
	tuning.variety = TasteTuning::Adventurous;
	feed.setTuning(tuning);
	REQUIRE_FALSE(feed.background().websites().isEmpty());

	// The soft reset clears what the tag-only engine piled up, keeps the hard block and the tuning.
	REQUIRE(feed.resetTagPreferences() == 3);
	REQUIRE(feed.tuning().tags.value("forest") == TasteTuning::Never);
	REQUIRE_FALSE(feed.tuning().tags.contains("river"));
	REQUIRE_FALSE(feed.tuning().tags.contains("lake"));
	REQUIRE_FALSE(feed.tuning().tags.contains("sunset"));
	REQUIRE(feed.tuning().focus == QStringList({"beach"}));
	REQUIRE(feed.tuning().variety == TasteTuning::Adventurous);
	// The learned taste is untouched by it, and the reset survives a restart.
	REQUIRE_FALSE(feed.background().websites().isEmpty());
	{
		DiscoveryFeed reloaded(profile.data(), nullptr);
		REQUIRE(reloaded.tuning().tags.value("forest") == TasteTuning::Never);
		REQUIRE_FALSE(reloaded.tuning().tags.contains("lake"));
		REQUIRE(reloaded.tuning().variety == TasteTuning::Adventurous);
	}

	// A fresh taste keeps the tags marked Less or Never and forgets what was learned.
	tuning = feed.tuning();
	tuning.tags.insert("lake", TasteTuning::More);
	tuning.tags.insert("river", TasteTuning::Less);
	feed.setTuning(tuning);
	REQUIRE(feed.resetTaste() == 1); // lake: river is Less and forest is Never
	REQUIRE(feed.tuning().tags.value("forest") == TasteTuning::Never);
	REQUIRE(feed.tuning().tags.value("river") == TasteTuning::Less);
	REQUIRE_FALSE(feed.tuning().tags.contains("lake"));
	REQUIRE(feed.background().websites().isEmpty());
	REQUIRE(feed.feedback().isEmpty());
	REQUIRE(feed.tagFeedback().isEmpty());
	REQUIRE(feed.hiddenTags().isEmpty());
	{
		DiscoveryFeed reloaded(profile.data(), nullptr);
		REQUIRE(reloaded.tuning().tags.value("forest") == TasteTuning::Never);
		REQUIRE(reloaded.tuning().tags.value("river") == TasteTuning::Less);
		REQUIRE_FALSE(reloaded.tuning().tags.contains("lake"));
		REQUIRE(reloaded.background().websites().isEmpty());
	}

	// Both actions are in the dialog, next to the existing full reset.
	DiscoverTasteDialog dialog(&feed);
	REQUIRE(dialog.findChild<QPushButton*>("discoverResetPreferences") != nullptr);
	REQUIRE(dialog.findChild<QPushButton*>("discoverResetTaste") != nullptr);
	REQUIRE(dialog.findChild<QPushButton*>("discoverResetTuning") != nullptr);
}

TEST_CASE("Discover fills an empty feed again when it returns to the screen", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, '8'), "forest", true);
	const QString posts = writePosts(directory, "posts.json", {
		post(901, QString(32, '1'), "forest river"),
		post(902, QString(32, '2'), "forest lake"),
	});
	CustomNetworkAccessManager::NextFiles.enqueue(posts);

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	REQUIRE(home.feed()->isBusy());
	// What every start does: the saved tab opens while the first batch is still loading.
	home.hide();
	REQUIRE_FALSE(home.feed()->isBusy());
	REQUIRE(home.grid()->gridModel()->rowCount() == 0);
	// Being interrupted is not "no new pictures".
	REQUIRE_FALSE(home.findChild<QLabel*>("homeStatus")->text().contains("No new pictures"));

	CustomNetworkAccessManager::NextFiles.clear();
	CustomNetworkAccessManager::NextFiles.enqueue(posts);
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));
	home.show();
	// Without asking again the feed stayed empty until a manual Refresh.
	REQUIRE(QTest::qWaitFor([&home]() { return home.grid()->gridModel()->rowCount() == 2; }, 10000));
}

TEST_CASE("A failed source does not stop Discover from asking the others", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(twoSourceProfile(directory));

	// One request fails; the other only finds pictures already in Library.
	const QString known = writePosts(directory, "known.json", {post(801, QString(32, '8'), "forest"), post(802, QString(32, '9'), "river")});
	CustomNetworkAccessManager::NextFiles.enqueue("500");
	for (int i = 0; i < 3; ++i) {
		CustomNetworkAccessManager::NextFiles.enqueue(known);
	}

	HomeTab home(profile.data(), nullptr);
	QSignalSpy busy(home.feed(), &DiscoveryFeed::busyChanged);
	home.resize(900, 700);
	home.show();
	// The source that failed rests; the batch that showed nothing is followed by another one for the rest.
	REQUIRE(QTest::qWaitFor([&busy]() {
		int started = 0;
		for (const auto &arguments : busy) {
			started += arguments.at(0).toBool() ? 1 : 0;
		}
		return started >= 2;
	}, 10000));
}

TEST_CASE("Discover does not wait for a rate-limited source", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(twoSourceProfile(directory));
	for (Site *site : profile->getSites()) {
		site->setSetting("download/throttle_retry", 3, 60); // The limited request asks again after 3 s.
	}
	// One of the two requests is refused with 429; the other answers. Which source draws the 429 does not matter.
	CustomNetworkAccessManager::NextFiles.enqueue("429");
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "quick.json", {post(901, QString(32, '1'), "forest river"), post(902, QString(32, '2'), "forest river lake")}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));
	// What the limited source answers once its wait is over.
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "late.json", {post(903, QString(32, '3'), "forest river"), post(904, QString(32, '4'), "forest river lake")}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "c.png", Qt::green));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "d.png", Qt::yellow));

	LibraryRecommendations recommendations(profile.data());
	DiscoveryFeed feed(profile.data(), &recommendations);
	int shown = 0;
	QObject::connect(&feed, &DiscoveryFeed::itemsReady, &feed, [&shown](const QList<DiscoveryItem> &items) { shown += int(items.size()); });
	QElapsedTimer clock;
	clock.start();
	feed.fetchMore();
	REQUIRE(feed.isBusy());
	REQUIRE(QTest::qWaitFor([&feed]() { return !feed.isBusy(); }, 15000));
	const qint64 waited = clock.elapsed();
	WARN("Discover round with one rate-limited source: ready for the next round after " << waited << " ms, " << shown << " picture(s) shown");
	// The feed is ready for more as soon as the source that answered is shown, not after the other one's wait.
	REQUIRE(shown == 2);
	REQUIRE(waited < 2000);
	// The limited source is not asked again on top of its waiting request, and its answer is not lost.
	REQUIRE(QTest::qWaitFor([&shown]() { return shown == 4; }, 15000));
	REQUIRE(QTest::qWaitFor([&feed]() { return !feed.isBusy(); }, 5000));
	REQUIRE(CustomNetworkAccessManager::NextFiles.isEmpty());
}

TEST_CASE("A source that never answers a Discover round rests instead of stalling every round", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, '8'), "forest", true);
	// The only request is refused and waits 5 s before asking again: longer than this round is willing to wait.
	CustomNetworkAccessManager::NextFiles.enqueue("429");

	LibraryRecommendations recommendations(profile.data());
	DiscoveryFeed feed(profile.data(), &recommendations);
	DiscoveryFeed::Timing timing;
	timing.round = 400;
	feed.setTiming(timing);
	QStringList statuses;
	QObject::connect(&feed, &DiscoveryFeed::statusChanged, &feed, [&statuses](const QString &status) { statuses.append(status); });
	int shown = 0;
	QObject::connect(&feed, &DiscoveryFeed::itemsReady, &feed, [&shown](const QList<DiscoveryItem> &items) { shown += int(items.size()); });
	feed.fetchMore();
	REQUIRE(QTest::qWaitFor([&feed]() { return !feed.isBusy(); }, 5000));
	REQUIRE(statuses.last().contains("did not respond"));
	// The source rests: asking again spends no request on it.
	feed.fetchMore();
	REQUIRE_FALSE(feed.isBusy());
	REQUIRE(statuses.last().contains("asks again in a few minutes"));
	REQUIRE(CustomNetworkAccessManager::NextFiles.isEmpty());

	// Refresh asks now, and the page that was never shown is asked again rather than skipped.
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "posts.json", {post(901, QString(32, '1'), "forest river"), post(902, QString(32, '2'), "forest lake")}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "a.png", Qt::red));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "b.png", Qt::blue));
	feed.setTiming({}); // The request first waits out the site's 5 s rate limit.
	feed.restart();
	feed.fetchMore();
	REQUIRE(QTest::qWaitFor([&shown]() { return shown == 2; }, 12000));
}

// Not part of the gate: prints what a long feed costs the GUI thread. Run with "[discoverbench]".
TEST_CASE("Picture grid cost with a long feed", "[.][discoverbench]")
{
	ImageGridView grid;
	grid.resize(1400, 900);
	grid.show();
	REQUIRE(QTest::qWaitForWindowExposed(&grid));
	QPixmap preview(180, 240);
	preview.fill(Qt::darkCyan);
	int next = 0;
	const auto batch = [&next, &preview](int count) {
		QList<ImageGridItem> tiles;
		for (int i = 0; i < count; ++i) {
			ImageGridItem tile;
			tile.key = QStringLiteral("k%1").arg(next++);
			tile.pixmap = preview;
			tiles.append(tile);
		}
		return tiles;
	};
	for (const int size : {0, 1000, 5000, 20000}) {
		grid.gridModel()->append(batch(size - grid.gridModel()->rowCount()));
		QCoreApplication::processEvents();
		grid.scrollToBottom();
		QCoreApplication::processEvents();
		QElapsedTimer clock;
		clock.start();
		grid.gridModel()->append(batch(20));
		QCoreApplication::processEvents();
		const qint64 append = clock.nsecsElapsed();
		clock.restart();
		grid.viewport()->repaint();
		const qint64 paint = clock.nsecsElapsed();
		clock.restart();
		grid.scrollToBottom();
		QCoreApplication::processEvents();
		grid.viewport()->repaint();
		const qint64 scroll = clock.nsecsElapsed();
		WARN("grid with " << size << " tiles: append 20 = " << append / 1000 << " us, repaint = " << paint / 1000 << " us, scroll to end + repaint = " << scroll / 1000 << " us");
	}
}

TEST_CASE("Restoring tabs keeps the chosen sources, and ticking a source remembers it", "[library][home][session]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	profile->getSettings()->setValue("preloadAllTabs", false);
	Site *site = profile->getSites().value("danbooru.donmai.us");
	REQUIRE(site != nullptr);
	const QString path = directory.filePath("tabs.json");

	// A tab saved without any source, restored while a source is chosen for new tabs and Discover.
	{
		auto *bare = new TagTab(profile.data(), nullptr, nullptr);
		bare->setTags("forest", false);
		bare->setSources({});
		QList<SearchTab*> searches {bare};
		REQUIRE(TabsLoader::save(path, searches, bare));
		delete bare;
	}
	profile->getSettings()->setValue("sites", QStringList{site->url()});
	QList<SearchTab*> restored;
	QVariant current;
	REQUIRE(TabsLoader::load(path, restored, current, profile.data(), nullptr, nullptr));
	REQUIRE(restored.size() == 1);
	REQUIRE(restored.first()->sources().isEmpty());
	// The restored tab's own sources used to overwrite the choice: the last tab of a session decided it.
	REQUIRE(profile->getSettings()->value("sites").toStringList() == QStringList{site->url()});

	// Ticking a source in the bar is a choice and is remembered.
	profile->getSettings()->setValue("sites", QStringList());
	REQUIRE(QMetaObject::invokeMethod(restored.first(), "toggleSource", Q_ARG(QString, site->url())));
	REQUIRE(restored.first()->sources() == QList<Site*>{site});
	REQUIRE(profile->getSettings()->value("sites").toStringList() == QStringList{site->url()});
	REQUIRE(QMetaObject::invokeMethod(restored.first(), "toggleSource", Q_ARG(QString, site->url())));
	REQUIRE(profile->getSettings()->value("sites").toStringList().isEmpty());
	qDeleteAll(restored);
	restored.clear();

	// A tab on page 6 comes back on page 6, even when its source is not among the chosen ones.
	{
		auto *deep = new TagTab(profile.data(), nullptr, nullptr);
		deep->setTags("forest", false);
		deep->setSources({site});
		deep->findChild<QSpinBox*>("spinPage")->setValue(6);
		QList<SearchTab*> searches {deep};
		REQUIRE(TabsLoader::save(path, searches, deep));
		delete deep;
	}
	profile->getSettings()->setValue("sites", QStringList());
	REQUIRE(TabsLoader::load(path, restored, current, profile.data(), nullptr, nullptr));
	REQUIRE(restored.size() == 1);
	REQUIRE(restored.first()->sources() == QList<Site*>{site});
	REQUIRE(restored.first()->findChild<QSpinBox*>("spinPage")->value() == 6);
	qDeleteAll(restored);
}

// Developer aid: GRABBER_DIAG_PROFILE=<copy of a full profile folder> GRABBER_TASTE_SCREENSHOT=<png> gui-tests "[tastediag]".
TEST_CASE("Taste dialog screenshot for a profile copy", "[.][tastediag]")
{
	const QString directory = qEnvironmentVariable("GRABBER_DIAG_PROFILE");
	const QString screenshot = qEnvironmentVariable("GRABBER_TASTE_SCREENSHOT");
	REQUIRE((!directory.isEmpty() && !screenshot.isEmpty()));
	Profile profile(directory);
	DiscoveryFeed feed(&profile, nullptr);
	DiscoverTasteDialog dialog(&feed);
	dialog.resize(1100, 900);
	dialog.show();
	QApplication::processEvents();
	REQUIRE(dialog.grab().save(screenshot));
	auto *table = dialog.findChild<QTableWidget*>("discoverTasteTags");
	REQUIRE(table->grab().save(QString(screenshot).replace(".png", "-table.png")));
	table->scrollToBottom();
	QApplication::processEvents();
	REQUIRE(table->grab().save(QString(screenshot).replace(".png", "-bottom.png")));
}

TEST_CASE("Discover conviction cut, band fingerprint cache, shown cap, and More Like This UI work cleanly", "[library][home][discovery]")
{
	auto clearReplies = qScopeGuard([]() { CustomNetworkAccessManager::NextFiles.clear(); });
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
	Site *site = jsonDanbooru(profile.data());
	seedTagBackground(profile.data(), site->url());
	saveRated(profile.data(), 801, QString(32, 'a'), "forest", true);

	// Legacy discover.json without tagFeedback loads cleanly alongside conviction slicing.
	QJsonArray batch;
	for (int i = 0; i < 30; ++i) {
		batch.append(post(1000 + i, QString("%1").arg(i + 1, 32, 16, QChar('0')),
			i < 8 ? QString("forest sky") : QString("beach")));
	}
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "batch.json", batch));
	for (int i = 0; i < 30; ++i) {
		CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, QString("p%1.png").arg(i), QColor::fromHsv((i * 19) % 360, 210, 210)));
	}

	HomeTab home(profile.data(), nullptr);
	home.resize(1100, 800);
	home.show();
	auto *model = home.grid()->gridModel();
	REQUIRE(QTest::qWaitFor([&home, model]() { return !home.feed()->isBusy() && model->rowCount() > 0; }, 10000));
	// Balanced keeps top ~28% (<= 20) from the pooled 30 candidates instead of dumping 80%.
	REQUIRE(model->rowCount() >= 6);
	REQUIRE(model->rowCount() <= 16);
	REQUIRE(home.feed()->shownCacheCount() == model->rowCount());
	REQUIRE(home.feed()->fingerprintCacheCount() == model->rowCount());
	REQUIRE(home.feed()->shownCacheCount() <= DiscoveryFeed::maxShownCache());

	// "More like this" opens focus banner and "Back to My Feed" clears it.
	const QString firstKey = model->item(0).key;
	const auto seedImg = home.feed()->image(firstKey);
	REQUIRE(seedImg != nullptr);
	CustomNetworkAccessManager::NextFiles.clear();
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "seed.json", {
		post(2001, QString(32, 'b'), "forest night")
	}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "seed_out.png", Qt::cyan));
	home.showSimilar(firstKey, seedImg);
	auto *banner = home.findChild<QFrame*>("homeSeedBanner");
	REQUIRE(banner != nullptr);
	REQUIRE(banner->isVisible());
	REQUIRE(home.feed()->hasSeedPicture());
	REQUIRE(QTest::qWaitFor([&home]() { return !home.feed()->isBusy() && home.grid()->gridModel()->rowCount() == 1; }, 8000));

	auto *backBtn = home.findChild<QPushButton*>("homeSeedBack");
	REQUIRE(backBtn != nullptr);
	CustomNetworkAccessManager::NextFiles.clear();
	CustomNetworkAccessManager::NextFiles.enqueue(writePosts(directory, "myfeed.json", {
		post(2002, QString(32, 'c'), "forest moss")
	}));
	CustomNetworkAccessManager::NextFiles.enqueue(writePreview(directory, "myfeed.png", Qt::magenta));
	QTest::mouseClick(backBtn, Qt::LeftButton);
	REQUIRE_FALSE(home.feed()->hasSeedPicture());
	REQUIRE_FALSE(banner->isVisible());
	REQUIRE(QTest::qWaitFor([&home]() { return !home.feed()->isBusy(); }, 8000));
}
