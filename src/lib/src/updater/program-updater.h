#ifndef PROGRAM_UPDATER_H
#define PROGRAM_UPDATER_H

#include <QByteArray>
#include <QString>
#include "updater/updater.h"


class NetworkReply;
class QUrl;

class ProgramUpdater : public Updater
{
	Q_OBJECT

	public:
		ProgramUpdater();
		explicit ProgramUpdater(QString baseUrl);
		QUrl latestUrl() const;
		/**
		 * Whether this build follows the rolling "nightly" release (compared by commit) instead of tagged
		 * releases (compared by version). Set from the build; tests override it.
		 */
		void setNightly(bool nightly, const QString &commit = QString());

	public slots:
		void checkForUpdates() const override;
		void downloadUpdate();

	private slots:
		void checkForUpdatesDone();
		void downloadDone();

	signals:
		void finished(const QString &newVersion, bool available, const QString &changelog);
		void failed(const QString &message);
		void downloadProgress(qint64 bytesReceived, qint64 bytesTotal);
		void downloadFinished(const QString &path);

	private:
		void request(const QString &path) const;
		QString m_baseUrl;
		bool m_nightly = false;
		QString m_commit;
		NetworkReply *m_downloadReply;
		QByteArray m_source;
		QString m_newVersion;
		QString m_updateFilename;
		qint64 m_updateSize = 0;
};

#endif // PROGRAM_UPDATER_H
