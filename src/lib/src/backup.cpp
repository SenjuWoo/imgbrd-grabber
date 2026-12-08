#include "backup.h"
#include <QDir>
#include <QFile>
#include <QDirIterator>
#include <QFileInfo>
#include <QList>
#include <QMap>
#include <QScopeGuard>
#include <QHash>
#include <QSettings>
#include <QTemporaryDir>
#include <iterator>
#include "functions.h"
#include "logger.h"
#include "models/favorite.h"
#include "models/profile.h"
#include "models/library-store.h"
#include "utils/file-utils.h"
#include "models/md5-database/md5-database-sqlite.h"
#include "utils/zip.h"
#include "reverse-search/reverse-search-engine.h"
#include "reverse-search/reverse-search-loader.h"


namespace
{
	bool backupDirectoryFiles(const QString &path, const QString &prefix, QHash<QString, QString> &files)
	{
		const QDir directory(path);
		if (!directory.exists()) {
			return true;
		}
		const QDir canonical(QFileInfo(path).canonicalFilePath());
		QDirIterator iterator(path, QDir::Files | QDir::NoSymLinks | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
		while (iterator.hasNext()) {
			const QString file = iterator.next();
			const QString relative = canonical.relativeFilePath(iterator.fileInfo().canonicalFilePath());
			if (relative == ".." || relative.startsWith("../") || QDir::isAbsolutePath(relative)) {
				return false;
			}
			files.insert(file, prefix + relative);
		}
		return true;
	}

	/**
	 * Remembers what each restored file replaced, so a restore that fails part way puts the profile back as it was
	 * instead of leaving it half old and half new.
	 */
	class RestoreJournal
	{
		public:
			bool isValid() const
			{
				return m_saved.isValid();
			}

			bool replace(const QString &source, const QString &target)
			{
				Entry entry { target, QString() };
				if (QFileInfo::exists(target)) {
					entry.saved = m_saved.filePath(QString::number(m_entries.count()));
					if (!QFile::copy(target, entry.saved)) {
						return false;
					}
				}
				m_entries.append(entry);
				return atomicCopyFile(source, target);
			}

			void rollback()
			{
				for (auto it = m_entries.crbegin(); it != m_entries.crend(); ++it) {
					const bool undone = it->saved.isEmpty() ? (!QFileInfo::exists(it->target) || QFile::remove(it->target)) : atomicCopyFile(it->saved, it->target);
					if (!undone) {
						log(QStringLiteral("Restore failed and `%1` could not be put back as it was").arg(it->target), Logger::Error);
					}
				}
				m_entries.clear();
			}

		private:
			struct Entry
			{
				QString target;
				QString saved;
			};
			QTemporaryDir m_saved;
			QList<Entry> m_entries;
	};

	bool restoreBackupDirectory(const QString &source, const QString &target, RestoreJournal &journal)
	{
		if (!QFileInfo::exists(source)) {
			return true;
		}
		if (!QDir().mkpath(target)) {
			return false;
		}
		QHash<QString, QString> files;
		if (!backupDirectoryFiles(source, QString(), files)) {
			return false;
		}
		const QDir canonicalTarget(QFileInfo(target).canonicalFilePath());
		for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
			const QString destination = QDir(target).filePath(it.value());
			if (QFileInfo(destination).isSymLink() || !ensureFileParent(destination)) {
				return false;
			}
			const QString parent = canonicalTarget.relativeFilePath(QFileInfo(QFileInfo(destination).absolutePath()).canonicalFilePath());
			if (parent == ".." || parent.startsWith("../") || QDir::isAbsolutePath(parent) || !journal.replace(it.key(), destination)) {
				return false;
			}
		}
		return true;
	}
}

bool copySettingsWithoutStoryKey(const QString &source, const QString &destination)
{
	// Unreadable source: there is no way to prove the copy is free of the key.
	const QSettings original(source, QSettings::IniFormat);
	if (original.status() != QSettings::NoError) {
		return false;
	}
	if (!QFile::copy(source, destination)) {
		return false;
	}
	{
		QSettings copy(destination, QSettings::IniFormat);
		copy.remove("Story/apiKey");
		copy.sync();
		if (copy.status() != QSettings::NoError) {
			QFile::remove(destination);
			return false;
		}
	}
	// Read it back: a clean sync still has to leave a file that does not contain the key.
	const QSettings verify(destination, QSettings::IniFormat);
	if (verify.status() != QSettings::NoError || verify.contains("Story/apiKey")) {
		QFile::remove(destination);
		return false;
	}
	return true;
}

bool saveBackup(Profile *profile, const QString &filePath)
{
	QHash<QString, QString> files;

	// Save any pending changes
	profile->sync();

	// Common files
	static const QStringList backupFiles { "settings.ini", "favorites.json", "viewitlater.txt", "ignore.txt", "wordsc.txt", "blacklist.txt", "monitors.json", "restore.igl", "tabs.json", "history.json", "md5s.txt", "md5s.sqlite", "filenamehistory.txt", "discover.json", "discover-seen.txt", "stories.json" };
	for (const QString &file : backupFiles) {
		files.insert(profile->getPath() + "/" + file, file);
	}

	// Favorite thumbnails
	for (const Favorite &fav : profile->getFavorites()) {
		const QString relPath = "thumbs/" + fav.getName(true) + ".png";
		const QString favPath = savePath(relPath);
		files.insert(favPath, relPath);
	}

	// Web services icons
	ReverseSearchLoader loader(profile->getSettings());
	for (const auto &rse : loader.getAllReverseSearchEngines()) {
		const QString file = "webservices/" + QString::number(rse.id()) + ".ico";
		files.insert(profile->getPath() + "/" + file, file);
	}

	// Filter non-existing files
	QHash<QString, QString> zipFiles;
	for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
		if (QFile::exists(it.key())) {
			zipFiles.insert(it.key(), it.value());
		}
	}

	// A key kept in settings.ini by an older build must never leave in a backup, even when AI Stories was
	// never opened to migrate it. Failing to sanitize aborts the backup instead of packaging the original.
	const QString settingsSource = profile->getPath() + "/settings.ini";
	QTemporaryDir scrubbed;
	if (zipFiles.contains(settingsSource)) {
		const QSettings live(settingsSource, QSettings::IniFormat);
		if (live.status() != QSettings::NoError) {
			log("Backup: settings.ini cannot be read; backup aborted", Logger::Error);
			return false;
		}
		if (live.contains("Story/apiKey")) {
			if (!scrubbed.isValid()) {
				log("Backup: could not create a temporary folder to remove the AI key", Logger::Error);
				return false;
			}
			const QString copyPath = scrubbed.filePath("settings.ini");
			if (!copySettingsWithoutStoryKey(settingsSource, copyPath)) {
				log("Backup: could not copy settings.ini without the AI key; backup aborted", Logger::Error);
				return false;
			}
			zipFiles.remove(settingsSource);
			zipFiles.insert(copyPath, "settings.ini");
		}
	}
	// Never pack the key file itself, whatever the list above holds.
	for (auto it = zipFiles.begin(); it != zipFiles.end();) {
		it = it.value().endsWith(QLatin1String("story-key.dat")) ? zipFiles.erase(it) : std::next(it);
	}

	// A Library that cannot be opened is left out (its media files are still plain files and are kept), so
	// settings, favorites and history can still be backed up: "the Library is damaged, restore a backup"
	// must never also mean "and no backup can be made".
	QTemporaryDir librarySnapshot;
	auto *library = profile->library();
	if (!backupDirectoryFiles(profile->getPath() + "/library-media", "library-media/", zipFiles)) {
		log("Could not list the Library media for backup", Logger::Error);
		return false;
	}
	if (!library->isReady()) {
		log("Backup: the Library could not be opened (" + library->lastError() + "); it is left out of this backup", Logger::Warning);
	} else if (!librarySnapshot.isValid() || !library->backupTo(librarySnapshot.filePath("library.sqlite"))) {
		log("Could not snapshot the Library for backup", Logger::Error);
		return false;
	} else {
		zipFiles.insert(librarySnapshot.filePath("library.sqlite"), "library.sqlite");
	}

	// Close SQLite connections while copying files
	auto *md5Database = qobject_cast<Md5DatabaseSqlite*>(profile->md5Database());
	if (md5Database != nullptr) {
		md5Database->close();
	}
	auto reopenMd5 = qScopeGuard([md5Database]() {
		if (md5Database != nullptr) {
			md5Database->load();
		}
	});

	// Create the backup ZIP
	const bool ok = createZip(filePath, zipFiles);
	if (!ok) {
		log("Failed to create backup ZIP file", Logger::Error);
	}

	return ok;
}

bool loadBackup(Profile *profile, const QString &filePath)
{
	// Create a temporary directory to store the extracted backup
	QTemporaryDir tmpDir;
	if (!tmpDir.isValid()) {
		log("Failed to create temporary directory to extract backup file", Logger::Error);
		return false;
	}

	// Unzip file
	if (!unzipFile(filePath, tmpDir.path())) {
		log("Failed to extract backup ZIP file", Logger::Error);
		return false;
	}

	const QString libraryFile = tmpDir.filePath("library.sqlite");
	if (QFileInfo::exists(libraryFile)) {
		LibraryStore incoming(libraryFile);
		if (!incoming.isReady()) {
			log("Could not validate the incoming Library: " + incoming.lastError(), Logger::Error);
			return false;
		}
	}

	// Save any pending settings changes
	profile->getSettings()->sync();

	// Close SQLite connections while copying files
	auto *md5Database = qobject_cast<Md5DatabaseSqlite*>(profile->md5Database());
	if (md5Database != nullptr) {
		md5Database->close();
	}
	auto reopenMd5 = qScopeGuard([md5Database]() {
		if (md5Database != nullptr) {
			md5Database->load();
		}
	});

	// Declared after the MD5 guard so files are put back before the MD5 database reopens.
	RestoreJournal journal;
	if (!journal.isValid()) {
		log("Failed to create temporary directory to keep the files a restore replaces", Logger::Error);
		return false;
	}
	auto undo = qScopeGuard([&journal]() {
		journal.rollback();
	});

	// Common files
	static const QStringList backupFiles { "settings.ini", "favorites.json", "viewitlater.txt", "ignore.txt", "wordsc.txt", "blacklist.txt", "monitors.json", "history.json", "md5s.txt", "md5s.sqlite", "filenamehistory.txt", "discover.json", "discover-seen.txt", "stories.json" };
	for (const QString &file : backupFiles) {
		const QString source = tmpDir.filePath(file);
		const QString target = profile->getPath() + "/" + file;

		if (QFile::exists(source)) {
			if (QFileInfo(target).isSymLink() || !journal.replace(source, target)) {
				log("Could not restore " + file, Logger::Error);
				return false;
			}
		}
	}

	// Directories (not static: the targets belong to this profile, not to the first one restored into)
	const QMap<QString, QString> backupDirs {
		{"thumbs/", savePath("thumbs")},
		{"webservices/", profile->getPath() + "/webservices/"},
	};
	for (auto it = backupDirs.constBegin(); it != backupDirs.constEnd(); ++it) {
		const QString source = tmpDir.filePath(it.key());
		const QString &target = it.value();

		if (!restoreBackupDirectory(source, target, journal)) {
			log("Could not restore " + it.key(), Logger::Error);
			return false;
		}
	}

	if (!restoreBackupDirectory(tmpDir.filePath("library-media"), profile->getPath() + "/library-media", journal)
		|| (QFileInfo::exists(libraryFile) && !profile->library()->restoreFrom(libraryFile))) {
		log("Could not restore the Library and its managed media", Logger::Error);
		return false;
	}
	undo.dismiss();

	if (md5Database != nullptr) {
		md5Database->load();
	}
	reopenMd5.dismiss();
	// Reload the profile
	profile->reload();

	// TODO(Bionus): restore.igl, tabs.json

	return true;
}
