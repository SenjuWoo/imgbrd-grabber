#include <QApplication>
#include <QDockWidget>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMenuBar>
#include <QPixmap>
#include <QPushButton>
#include <QScopedPointer>
#include <QSettings>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QToolButton>
#include "catch.h"
#include "main-window.h"
#include "models/profile.h"
#include "source-helpers.h"
#include "tabs/home-tab.h"
#include "tabs/library-tab.h"
#include "tabs/search-tab.h"
#include "ui/nav-rail.h"

namespace
{
	void writeLibraryTabs(const QString &profilePath)
	{
		QJsonObject root {
			{"version", 2},
			{"current", "library"},
			{"tabs", QJsonArray {QJsonObject {{"tags", ""}, {"type", "tag"}}}},
		};
		QFile file(profilePath + "/tabs.json");
		REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
		REQUIRE(file.write(QJsonDocument(root).toJson(QJsonDocument::Compact)) > 0);
	}

	QByteArray makeStateWithNavBar()
	{
		QMainWindow dummy;
		for (const char *name : {"dock_internet", "dock_kfl", "dock_favorites", "dock_wiki", "dockOptions"}) {
			auto *dock = new QDockWidget(QString::fromLatin1(name), &dummy);
			dock->setObjectName(QString::fromLatin1(name));
			dummy.addDockWidget(Qt::LeftDockWidgetArea, dock);
		}
		auto *bar = new QToolBar(QStringLiteral("Navigation"), &dummy);
		bar->setObjectName(QStringLiteral("navigationBar"));
		dummy.addToolBar(Qt::LeftToolBarArea, bar);
		return dummy.saveState();
	}

	QByteArray makeBrokenZeroToolbarState()
	{
		// Exact binary form Qt writes when ToolBarEx has 1 line for LeftDock with cnt=0 (zero toolbars).
		QByteArray state = makeStateWithNavBar();
		const int idx = state.lastIndexOf(QByteArray::fromHex("fc0000000100000000"));
		REQUIRE(idx > 0);
		state.truncate(idx);
		state.append(QByteArray::fromHex("fc000000010000000000000000"));
		return state;
	}

	void prepareUiProfile(Profile *profile)
	{
		QSettings *settings = profile->getSettings();
		settings->setValue("start", "restore");
		settings->setValue("crashed", false);
		settings->setValue("firstload", false);
		settings->setValue("confirm_close", false);
		settings->setValue("check_for_updates", -1);
		settings->setValue("send_usage_data", false);
		settings->setValue("sites", QStringList());
		settings->setValue("Log/show", true);
		settings->setValue("theme", "Woo Night");
		settings->setValue("baseStyle", "windowsvista");
		settings->sync();
	}

	void maybeDumpScreenshot(MainWindow *window, const QString &name)
	{
		const QString dumpDir = qEnvironmentVariable("GRABBER_DUMP_UI_DIR");
		if (dumpDir.isEmpty()) {
			return;
		}
		QDir().mkpath(dumpDir);
		window->grab().save(dumpDir + "/" + name + ".png");
	}

	void assertValidNavigationLayout(MainWindow *window)
	{
		auto *navBar = window->findChild<QToolBar*>("navigationBar");
		auto *nav = window->findChild<NavRail*>("navRail");
		REQUIRE(navBar != nullptr);
		REQUIRE(nav != nullptr);
		CHECK(navBar->isVisible());
		CHECK_FALSE(navBar->isFloating());
		CHECK(window->toolBarArea(navBar) == Qt::LeftToolBarArea);

		const QRect navBarRect = navBar->geometry();
		const QRect menuRect = window->menuBar()->geometry();
		const QRect centralRect = window->centralWidget()->geometry();

		INFO("navBarRect=" << navBarRect.x() << "," << navBarRect.y() << " " << navBarRect.width() << "x" << navBarRect.height()
			 << " menuRect=" << menuRect.x() << "," << menuRect.y() << " " << menuRect.width() << "x" << menuRect.height()
			 << " centralRect=" << centralRect.x() << "," << centralRect.y() << " " << centralRect.width() << "x" << centralRect.height()
			 << " stateTail=" << window->saveState().right(32).toHex().toStdString());

		CHECK(navBarRect.width() >= 72);
		CHECK(navBarRect.height() >= centralRect.height() - 40);
		CHECK_FALSE(navBarRect.intersects(menuRect));
		CHECK(centralRect.x() >= navBarRect.right() - 1);
		// Ensure QMainWindow::saveState() retains the navigationBar toolbar slot and never regresses to cnt=0.
		const QByteArray savedState = window->saveState();
		const QByteArray navUtf16Be = QByteArray::fromHex("006e0061007600690067006100740069006f006e004200610072");
		CHECK(savedState.contains(navUtf16Be));

		for (const char *id : {"discover", "search", "library", "following", "downloads", "monitors"}) {
			auto *btn = nav->button(QString::fromLatin1(id));
			REQUIRE(btn != nullptr);
			CHECK(btn->isVisible());
			CHECK(btn->width() >= 48);
			CHECK(btn->height() >= 40);
		}
	}
}

TEST_CASE("MainWindow recovers navigation rail across saved-state variants and never locks on Library", "[mainwindow][nav]")
{
	const QString label = GENERATE(
		QString("broken_zero_toolbar_state"),
		QString("pre723_with_navbar_state"),
		QString("fresh_empty_settings")
	);
	INFO("Scenario: " << label.toStdString());

	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		prepareUiProfile(profile.data());
		writeLibraryTabs(directory.path());
		if (label == "broken_zero_toolbar_state") {
			profile->getSettings()->setValue("state", makeBrokenZeroToolbarState());
		} else if (label == "pre723_with_navbar_state") {
			profile->getSettings()->setValue("state", makeStateWithNavBar());
		}
		profile->getSettings()->sync();

		auto *window = new MainWindow(profile.data());
		window->setAttribute(Qt::WA_DeleteOnClose, false);
		window->resize(1280, 800);
		window->init({}, {});
		window->show();
		QApplication::processEvents();
		QTest::qWait(50);

		if (label == "broken_zero_toolbar_state") {
			maybeDumpScreenshot(window, "01_library_" + label);
		}
		assertValidNavigationLayout(window);

		auto *nav = window->findChild<NavRail*>("navRail");
		auto *tabWidget = window->findChild<QTabWidget*>("tabWidget");
		REQUIRE(nav != nullptr);
		REQUIRE(tabWidget != nullptr);
		CHECK(qobject_cast<LibraryTab*>(tabWidget->currentWidget()) != nullptr);
		CHECK_FALSE(tabWidget->tabBar()->isVisible());

		QTest::mouseClick(nav->button("search"), Qt::LeftButton);
		QApplication::processEvents();
		CHECK(qobject_cast<SearchTab*>(tabWidget->currentWidget()) != nullptr);
		CHECK(tabWidget->tabBar()->isVisible());
		if (label == "broken_zero_toolbar_state") {
			maybeDumpScreenshot(window, "02_search_" + label);
		}

		QTest::mouseClick(nav->button("discover"), Qt::LeftButton);
		QApplication::processEvents();
		CHECK(qobject_cast<HomeTab*>(tabWidget->currentWidget()) != nullptr);
		if (label == "broken_zero_toolbar_state") {
			maybeDumpScreenshot(window, "03_discover_" + label);
		}

		window->close();
		delete window;
	}

	// Rebooting from the saved state must keep navigation intact.
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		auto *window = new MainWindow(profile.data());
		window->setAttribute(Qt::WA_DeleteOnClose, false);
		window->init({}, {});
		window->show();
		QApplication::processEvents();
		QTest::qWait(50);

		assertValidNavigationLayout(window);

		window->close();
		delete window;
	}
}

TEST_CASE("MainWindow preserves navigation rail across maximized close/reopen and offers View page actions + layout reset", "[mainwindow][nav]")
{
	QTemporaryDir directory;
	REQUIRE(directory.isValid());
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		prepareUiProfile(profile.data());
		writeLibraryTabs(directory.path());

		auto *window = new MainWindow(profile.data());
		window->setAttribute(Qt::WA_DeleteOnClose, false);
		window->init({}, {});
		window->showMaximized();
		QApplication::processEvents();
		QTest::qWait(50);

		assertValidNavigationLayout(window);

		QAction *searchAction = window->findChild<QAction*>("actionViewSearch");
		QAction *libraryAction = window->findChild<QAction*>("actionViewLibrary");
		QAction *discoverAction = window->findChild<QAction*>("actionViewDiscover");
		QAction *resetLayoutAction = window->findChild<QAction*>("actionResetWindowLayout");
		REQUIRE(searchAction != nullptr);
		REQUIRE(libraryAction != nullptr);
		REQUIRE(discoverAction != nullptr);
		REQUIRE(resetLayoutAction != nullptr);

		auto *tabWidget = window->findChild<QTabWidget*>("tabWidget");
		REQUIRE(tabWidget != nullptr);

		searchAction->trigger();
		QApplication::processEvents();
		CHECK(qobject_cast<SearchTab*>(tabWidget->currentWidget()) != nullptr);

		libraryAction->trigger();
		QApplication::processEvents();
		CHECK(qobject_cast<LibraryTab*>(tabWidget->currentWidget()) != nullptr);

		resetLayoutAction->trigger();
		QApplication::processEvents();
		assertValidNavigationLayout(window);

		discoverAction->trigger();
		QApplication::processEvents();
		CHECK(qobject_cast<HomeTab*>(tabWidget->currentWidget()) != nullptr);

		window->close();
		delete window;
	}

	// Reopen maximized saved state
	{
		const QScopedPointer<Profile> profile(makeLibraryProfile(directory.path()));
		auto *window = new MainWindow(profile.data());
		window->setAttribute(Qt::WA_DeleteOnClose, false);
		window->init({}, {});
		window->show();
		QApplication::processEvents();
		QTest::qWait(50);

		assertValidNavigationLayout(window);

		window->close();
		delete window;
	}
}
