#ifndef LIBRARY_TAB_H
#define LIBRARY_TAB_H

#include <QHash>
#include <QSharedPointer>
#include <QWidget>
#include <QSet>
#include <atomic>
#include <memory>
#include "models/library-store.h"
#include "ui/image-grid.h"

class DownloadQueue;
class Image;
class ImageLibraryActions;
class QLabel;
class QLineEdit;
class QComboBox;
class QFrame;
class QTreeWidget;
class QPushButton;
class QStackedWidget;
class Profile;
class MainWindow;
class QProgressDialog;
class QTimer;
class QDragEnterEvent;
class QDropEvent;

class LibraryTab : public QWidget
{
	Q_OBJECT

	public:
		enum SmartView { AllPictures, Unsorted, Liked, Favorites, RecentlySaved, NeedsTags, NeedsSource, MetadataErrors, Duplicates, NotRated };

		LibraryTab(Profile *profile, MainWindow *parent, DownloadQueue *downloadQueue = nullptr);
		~LibraryTab() override;
		void reload();
		void showView(qint64 collection = 0, int smartFilter = 0);
		void openPicture(const QString &key, const QStringList &keys, qint64 collection = 0);
		/** `loved` also likes every imported picture, so Discover learns from their tags. */
		void importPaths(const QStringList &paths, bool copy = false, const QString &expectedKey = {}, bool loved = false);
		bool importing() const { return m_importing; }
		ImageGridView *grid() const { return m_grid; }
		QStringList viewKeys() const { return m_viewKeys; }

	signals:
		void importFinished(int added, int duplicates, int failed);
		void moreLikeThisRequested(const QString &key, const QSharedPointer<Image> &image);

	protected:
		void dragEnterEvent(QDragEnterEvent *event) override;
		void dropEvent(QDropEvent *event) override;
		void showEvent(QShowEvent *event) override;

	private:
		void scheduleReload();
		void importNext();
		void finishImport();
		void locateFile(const QString &key);
		void findSource(const QString &key);
		void updateSelection();
		void collectionMenu(const QPoint &pos);
		void imageMenu(const QStringList &keys, const QPoint &globalPosition);
		void newCollection();
		void openImage(const QString &key);
		void gridAction(ImageGridView::Action action, const QStringList &keys);
		void download(const QStringList &keys);
		void saveToFolder(const QStringList &keys);
		void removeFromLibrary(const QStringList &keys);
		void mergeGroups(const QList<QStringList> &groups);
		QSharedPointer<Image> restoreImage(const LibraryEntry &entry);
		Profile *m_profile;
		MainWindow *m_mainWindow;
		DownloadQueue *m_downloadQueue;
		LibraryStore *m_store;
		QTreeWidget *m_sidebar;
		QPushButton *m_manage;
		QPushButton *m_selectAll;
		QPushButton *m_downloadAll;
		QStringList m_viewKeys;
		ImageGridView *m_grid;
		QLineEdit *m_search;
		QComboBox *m_filter;
		QComboBox *m_sort;
		QLabel *m_title;
		QLabel *m_count;
		QLabel *m_hint;
		QPushButton *m_viewAction;
		QLabel *m_empty;
		QStackedWidget *m_stack;
		QFrame *m_selectionBar;
		QLabel *m_selectionCount;
		QPushButton *m_findSource;
		ImageLibraryActions *m_actions;
		QHash<QString, LibraryEntry> m_entries;
		qint64 m_collection = 0;
		int m_smartFilter = 0;
		bool m_reloadPending = false;
		QTimer *m_searchTimer;
		QProgressDialog *m_progress = nullptr;
		QPushButton *m_importButton;
		std::shared_ptr<std::atomic_bool> m_cancel;
		QStringList m_importFiles, m_importErrors, m_importKeys;
		QSet<QString> m_knownKeys;
		QString m_managedDirectory, m_expectedKey;
		qint64 m_importCollection = 0;
		int m_importIndex = 0, m_added = 0, m_duplicates = 0, m_failed = 0;
		bool m_importing = false, m_copyImports = false, m_importLoved = false;
};

#endif // LIBRARY_TAB_H
