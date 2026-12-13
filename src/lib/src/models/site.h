#ifndef SITE_H
#define SITE_H

#include <QDateTime>
#include <QList>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVariant>
#include "login/login.h"
#include "utils/read-write-path.h"


class Api;
class ApiEndpoint;
class Auth;
class Image;
class MixedSettings;
class NetworkManager;
class NetworkReply;
class Page;
class PersistentCookieJar;
class Profile;
class QNetworkCookie;
class QNetworkRequest;
class Source;
class SourceEngine;
class Tag;
class TagDatabase;

class Site : public QObject
{
	Q_OBJECT

	public:
		enum QueryType
		{
			UnknownType = -1,
			List = 0,
			Img = 1,
			Thumbnail = 2,
			Details = 3,
			Retry = 4
		};

		enum LoginResult
		{
			Success = 0,
			Error = 1,
			Impossible = 2,
			Already = 3
		};
		enum LoginStatus
		{
			Unknown = 0,
			Pending = 1,
			LoggedOut = 2,
			LoggedIn = 3,
		};

		Site(QString url, Source *source, Profile *profile);
		Site(QString url, SourceEngine *engine, ReadWritePath dir, Profile *profile);
		~Site() override;

		void loadConfig();
		const QString &type() const;
		const QString &name() const;
		QString baseUrl() const;
		const QString &url() const;
		const QString &userAgent() const;
		const QList<QNetworkCookie> &cookies() const;
		PersistentCookieJar *cookieJar() const;
		QVariant setting(const QString &key, const QVariant &def = QVariant()) const;
		void setSetting(const QString &key, const QVariant &value, const QVariant &def) const;
		void syncSettings() const;
		MixedSettings *settings() const;
		QMap<QString, QString> settingsHeaders() const;
		TagDatabase *tagDatabase() const;
		QNetworkRequest makeRequest(QUrl url, const QUrl &pageUrl = {}, const QString &ref = "", Image *img = nullptr, const QMap<QString, QString>& headers = {}, bool autoLogin = true);
		NetworkReply *get(const QUrl &url, Site::QueryType type, const QUrl &pageUrl = {}, const QString &ref = "", Image *img = nullptr, const QMap<QString, QString>& headers = {});
		NetworkReply *post(const QUrl &url, QByteArray data, Site::QueryType type, const QUrl &pageUrl = {}, const QString &ref = "", Image *img = nullptr, const QMap<QString, QString>& headers = {});
		QUrl fixUrl(const QUrl &url) const { return fixUrl(url.toString()); }
		QUrl fixUrl(const QString &url, const QUrl &old = QUrl()) const;
		void setRequestHeaders(QNetworkRequest &request) const;
		Profile *getProfile() { return m_profile; }
		/**
		 * Tells listeners this site answered 429/503 and every request of the site waits until the limit ends.
		 * The gate only ever moves later, so a burst of limited requests shares one wait instead of each
		 * retrying (or giving up) on its own schedule.
		 */
		void notifyRateLimited(int seconds)
		{
			const qint64 until = QDateTime::currentMSecsSinceEpoch() + qint64(qMax(0, seconds)) * 1000;
			if (until > m_rateLimitUntil) {
				m_rateLimitUntil = until;
				emit rateLimited(this, seconds);
			}
		}
		/** Milliseconds until the site's shared rate-limit wait ends; 0 when requests may go out at once. */
		qint64 rateLimitRemaining() const { return qMax<qint64>(0, m_rateLimitUntil - QDateTime::currentMSecsSinceEpoch()); }

		// Api
		const QList<Api*> &getApis() const;
		/**
		 * The APIs worth asking, in order. One that refused an anonymous request (HTTP 401, "Missing
		 * authentication") is left out until the settings or the login change, unless nothing else is left:
		 * asking it again for every page only spends a request and a rate-limit slot on a certain refusal.
		 */
		QList<Api*> getLoggedInApis() const;
		void markAuthRefused(Api *api);
		/** Whether an answer means "anonymous requests are not allowed here" (HTTP 401 or the site's wording). */
		static bool isAuthRefusal(int statusCode, const QString &message);

		SourceEngine *getSourceEngine() const;
		Api *firstValidApi() const;
		Api *detailsApi() const;
		Api *fullDetailsApi() const;
		Api *tagsApi() const;
		ApiEndpoint *apiEndpoint(const QString &name) const;

		// Login
		void setAutoLogin(bool autoLogin);
		bool autoLogin() const;
		bool isLoggedIn(bool unknown = false, bool pending = false) const;
		bool canTestLogin() const;
		bool hasLoginCredentials() const;
		QString fixLoginUrl(QString url) const;

	public slots:
		void login(bool force = false);
		void loginFinished(Login::Result result);

	signals:
		void loggedIn(Site *site, Site::LoginResult result);
		void finishedLoadingTags(const QList<Tag> &tags);
		void removed();
		void rateLimited(Site *site, int seconds);

	private:
		QString authCredentialFingerprint() const;
		Profile *m_profile;
		ReadWritePath m_dir;
		QString m_type;
		QString m_name;
		QString m_url;
		QString m_userAgent;
		// Epoch milliseconds until the site may be asked again after a 429/503/509; shared by every request.
		qint64 m_rateLimitUntil = 0;
		SourceEngine *m_sourceEngine;
		QList<QNetworkCookie> m_cookies;
		MixedSettings *m_settings;
		NetworkManager *m_manager;
		PersistentCookieJar *m_cookieJar;
		QList<Api*> m_apis;
		QSet<Api*> m_authRefused;
		TagDatabase *m_tagDatabase;

		// Login
		Login *m_login;
		Auth *m_auth;
		LoginStatus m_loggedIn = LoginStatus::Unknown;
		bool m_autoLogin;
		bool m_loginSkipped = false;
};

Q_DECLARE_METATYPE(Site::LoginResult)

#endif // SITE_H
