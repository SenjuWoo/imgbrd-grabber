#ifndef CUSTOMNETWORKACCESSMANAGER_H
#define CUSTOMNETWORKACCESSMANAGER_H

#include <functional>
#include <QNetworkAccessManager>
#include <QQueue>
#include <QString>
#include <QUrl>


class QNetworkReply;
class QNetworkRequest;
class QSslError;

class CustomNetworkAccessManager : public QNetworkAccessManager
{
	Q_OBJECT

	public:
		explicit CustomNetworkAccessManager(QObject *parent = nullptr);
		QNetworkReply *get(const QNetworkRequest &request);
		QNetworkReply *post(const QNetworkRequest &request, const QByteArray &data);
		void setIgnoreSslErrors(bool ignore);
		void sslErrorHandler(QNetworkReply *reply, const QList<QSslError> &errors);

		static QQueue<QString> NextFiles;
		/** Test hook: returns the file to answer a URL with, or an empty string to use NextFiles. */
		static std::function<QString(const QUrl &)> Responder;

	protected:
		QNetworkReply *makeErrorReply(const QNetworkRequest &request, const QString &code = QString());
		QNetworkReply *makeTestReply(const QNetworkRequest &request);

	private:
		bool m_ignoreSslErrors = false;
};

#endif // CUSTOMNETWORKACCESSMANAGER_H
