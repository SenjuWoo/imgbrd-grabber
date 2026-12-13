#include "models/site.h"
#include <QCryptographicHash>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkCookie>
#include <QNetworkDiskCache>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>
#include <algorithm>
#include <utility>
#include "functions.h"
#include "logger.h"
#include "mixed-settings.h"
#include "models/api/api.h"
#include "models/image.h"
#include "models/page.h"
#include "models/profile.h"
#include "models/source.h"
#include "models/source-engine.h"
#include "network/network-manager.h"
#include "network/persistent-cookie-jar.h"
#include "tags/tag.h"
#include "tags/tag-database.h"
#include "tags/tag-database-factory.h"
#include "auth/auth.h"
#include "auth/field-auth.h"
#include "auth/http-basic-auth.h"
#include "login/login-factory.h"
#if defined(USE_WEBENGINE)
	#include <QWebEngineProfile>
#endif

#ifdef QT_DEBUG
	// #define CACHE_POLICY QNetworkRequest::PreferCache
	#define CACHE_POLICY QNetworkRequest::PreferNetwork
#else
	#define CACHE_POLICY QNetworkRequest::PreferNetwork
#endif



Site::Site(QString url, Source *source, Profile *profile)
	: Site(url, source->getEngine(), source->getPath().readWritePath(QString(url).replace(':', '_')), profile)
{}

Site::Site(QString url, SourceEngine *engine, ReadWritePath dir, Profile *profile)
	: m_profile(profile), m_dir(std::move(dir)), m_type(engine->getName()), m_url(std::move(url)), m_sourceEngine(engine), m_settings(nullptr), m_manager(nullptr), m_cookieJar(nullptr), m_tagDatabase(nullptr), m_login(nullptr), m_loggedIn(LoginStatus::Unknown), m_autoLogin(true)
{
	// Create the access manager and get its slots
	m_manager = new NetworkManager(this);

	// Cache
	auto *diskCache = new QNetworkDiskCache(m_manager);
	diskCache->setCacheDirectory(m_profile->getPath() + "/cache/");
	diskCache->setMaximumCacheSize(50 * 1024 * 1024);
	m_manager->setCache(diskCache);

	connect(engine, &SourceEngine::changed, this, &Site::loadConfig);
	loadConfig();
}

void Site::loadConfig()
{
	// New settings may carry the credentials an API asked for, and the API objects are rebuilt below.
	m_authRefused.clear();
	// A login skipped for lack of credentials is tried again once the user may have entered some.
	if (m_loginSkipped) {
		m_loginSkipped = false;
		m_loggedIn = LoginStatus::Unknown;
	}
	if (m_settings != nullptr) {
		m_settings->sync();
		m_settings->deleteLater();
	}
	auto *settingsCustom = new QSettings(m_dir.writePath("settings.ini"), QSettings::IniFormat);
	auto *settingsDefaults = new QSettings(m_dir.readPath("defaults.ini"), QSettings::IniFormat);
	m_settings = new MixedSettings(QList<QSettings*> { settingsCustom, settingsDefaults });
	m_name = m_settings->value("name", m_url).toString();

	// Cookies
	if (m_cookieJar == nullptr) {
		m_cookieJar = new PersistentCookieJar(m_dir.writePath("cookies.txt"), m_manager);
		m_manager->setCookieJar(m_cookieJar);
	}

	// Get default source order
	QSettings *pSettings = m_profile->getSettings();
	QStringList defaults {
		pSettings->value("source_1").toString(),
		pSettings->value("source_2").toString(),
		pSettings->value("source_3").toString(),
		pSettings->value("source_4").toString()
	};
	defaults.removeAll("");
	if (defaults.isEmpty()) {
		defaults = QStringList { "Xml", "Json", "Regex", "Rss" };
	}

	// Get overridden source order
	QStringList sources;
	if (!m_settings->value("sources/usedefault", true).toBool()) {
		for (int i = 0; i < 4; ++i) {
			const QString def = defaults.count() > i ? defaults[i] : QString();
			sources << m_settings->value("sources/source_" + QString::number(i + 1), def).toString();
		}
		sources.removeAll("");
		if (sources.isEmpty()) {
			sources = defaults;
		}
	} else {
		sources = defaults;
	}
	for (int i = 0; i < sources.count(); i++) {
		sources[i][0] = sources[i][0].toUpper();
	}

	// Apis
	m_apis.clear();
	for (const QString &src : qAsConst(sources)) {
		Api *api = m_sourceEngine->getApi(src == "Regex" ? "Html" : src);
		if (api != nullptr && !m_apis.contains(api)) {
			m_apis.append(api);
		}
	}

	// Auth information
	m_auth = nullptr;
	const QString defType = m_settings->value("login/type", "url").toString();
	if (defType != "disabled") {
		const auto &auths = m_sourceEngine->getAuths();
		if (auths.contains(defType)) {
			m_auth = auths[defType];
		} else if (!auths.isEmpty()) {
			m_auth = auths.first();
		}
		if (m_login != nullptr) {
			m_login->deleteLater();
		}
		m_login = LoginFactory::build(this, m_auth, m_manager);
	}

	// Cookies
	m_cookies.clear();
	QVariant settingsCookiesVariant = m_settings->value("cookies");
	QList<QVariant> settingsCookies = settingsCookiesVariant.type() == QVariant::String || settingsCookiesVariant.type() == QVariant::ByteArray
		? QList<QVariant>{ settingsCookiesVariant }
		: settingsCookiesVariant.toList();
	for (const QVariant &variant : settingsCookies) {
		QByteArray byteArray = variant.type() == QVariant::ByteArray ? variant.toByteArray() : variant.toString().toUtf8();
		QList<QNetworkCookie> cookies = QNetworkCookie::parseCookies(byteArray);
		for (QNetworkCookie cookie : cookies) {
			cookie.setDomain("." + m_url);
			cookie.setPath("/");
			m_cookies.append(cookie);
		}
	}
	m_cookieJar->insertCookies(m_cookies);

	// Restore remembered anonymous API refusals when credentials and source order are unchanged.
	const QString credHash = authCredentialFingerprint();
	const QString storedHash = m_settings->value("authRefusedCredHash").toString();
	const QStringList refusedNames = m_settings->value("authRefusedApis").toStringList();
	if (!refusedNames.isEmpty() && !storedHash.isEmpty() && storedHash == credHash) {
		for (Api *api : std::as_const(m_apis)) {
			if (refusedNames.contains(api->getName())) {
				m_authRefused.insert(api);
			}
		}
	} else if (m_settings->contains("authRefusedApis") || m_settings->contains("authRefusedCredHash")) {
		m_settings->remove("authRefusedApis");
		m_settings->remove("authRefusedCredHash");
	}

	// Tag database
	delete m_tagDatabase;
	m_tagDatabase = TagDatabaseFactory::Create(m_dir);
	m_tagDatabase->loadTypes();
	m_tagDatabase->open();

	// Setup throttling
	m_manager->setIgnoreSslErrors(setting("ignoreSslErrors", false).toBool());
	m_manager->setMaxConcurrency(setting("download/simultaneous", 10).toInt());
	m_manager->setInterval(QueryType::List, setting("download/throttle_page", 1).toInt() * 1000);
	m_manager->setInterval(QueryType::Img, setting("download/throttle_image", 1).toInt() * 1000);
	m_manager->setInterval(QueryType::Thumbnail, setting("download/throttle_thumbnail", 0).toInt() * 1000);
	m_manager->setInterval(QueryType::Details, setting("download/throttle_details", 1).toInt() * 1000);
	m_manager->setInterval(QueryType::Retry, setting("download/throttle_retry", 60).toInt() * 1000);

	// Generate the User-Agent
	m_userAgent = m_settings->value("Headers/User-Agent").toString();
	if (m_userAgent.isEmpty()) {
		const QString globalUserAgent = pSettings->value("userAgent", QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:153.0) Gecko/20100101 Firefox/153.0")).toString();
		#if defined(USE_WEBENGINE)
			const bool defaultUseQtUserAgent = true;
		#else
			const bool defaultUseQtUserAgent = false;
		#endif
		// The CLI uses QCoreApplication: constructing a browser profile there aborts.
		if (pSettings->value("useQtUserAgent", defaultUseQtUserAgent).toBool() && qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr) {
			#if defined(USE_WEBENGINE)
				m_userAgent = QWebEngineProfile::defaultProfile()->httpUserAgent();
			#else
				log(QStringLiteral("Cannot use Qt User-Agent because WebEngine is not available"), Logger::Warning);
				m_userAgent = globalUserAgent;
			#endif
		} else {
			m_userAgent = globalUserAgent;
		}
	} else {
		m_userAgent.replace("%version%", QString(VERSION));

		if (m_userAgent.contains("%userAgentID%")) {
			if (!m_settings->contains("userAgentID")) {
				m_settings->setValue("userAgentID", QUuid::createUuid().toString().mid(1, 36));
				// Write it while the profile folder certainly exists, not whenever the settings are destroyed.
				m_settings->sync();
			}
			m_userAgent.replace("%userAgentID%", m_settings->value("userAgentID").toString());
		}
	}
}

Site::~Site()
{
	// Write pending changes now: the deferred deletion would otherwise write settings.ini later,
	// possibly after its folder is gone, which recreates the folder (tests leaked one per run).
	m_settings->sync();
	m_settings->deleteLater();
	delete m_tagDatabase;
}


/**
 * Try to log into the website.
 *
 * @param force Whether to force login or not
 */
void Site::login(bool force)
{
	if (!force && m_loggedIn == LoginStatus::Pending) {
		return;
	}

	if (!force && m_loggedIn != LoginStatus::Unknown) {
		emit loggedIn(this, LoginResult::Already);
		return;
	}

	if (!canTestLogin()) {
		emit loggedIn(this, LoginResult::Impossible);
		return;
	}

	// Without any credentials the login request can only fail, and it used to be sent at every start.
	// An explicit login (force, e.g. "Test" in the source settings) still goes through.
	if (!force && !hasLoginCredentials()) {
		log(QStringLiteral("[%1] No login credentials, not logging in").arg(m_url), Logger::Debug);
		m_loggedIn = LoginStatus::LoggedOut;
		m_loginSkipped = true;
		emit loggedIn(this, LoginResult::Impossible);
		return;
	}

	log(QStringLiteral("[%1] Logging in...").arg(m_url), Logger::Info);
	m_authRefused.clear();

	// Clear cookies if we want to force a re-login
	if (force) {
		m_cookieJar->clear();
		m_cookieJar->insertCookies(m_cookies);
	}

	m_loggedIn = LoginStatus::Pending;

	connect(m_login, &Login::loggedIn, this, &Site::loginFinished);
	m_login->login();
}

bool Site::canTestLogin() const
{
	return m_auth != nullptr && m_login != nullptr && m_login->isTestable();
}

/**
 * Whether the user (or the site defaults) gave any value for the login fields.
 * Only field logins (url, get, post, HTTP basic) are judged: OAuth logins also work from tokens
 * stored by an earlier login, which are not setting fields. An auth type without user fields is
 * assumed to need none, and cookies the user pasted count too: a cookie-checked login succeeds
 * with them alone.
 */
bool Site::hasLoginCredentials() const
{
	if (m_auth == nullptr) {
		return false;
	}
	if (dynamic_cast<FieldAuth*>(m_auth) == nullptr && dynamic_cast<HttpBasicAuth*>(m_auth) == nullptr) {
		return true;
	}
	if (!m_cookies.isEmpty()) {
		return true;
	}
	const QList<AuthSettingField> fields = m_auth->settingFields();
	if (fields.isEmpty()) {
		return true;
	}
	for (const AuthSettingField &field : fields) {
		if (!m_settings->value("auth/" + field.id, field.def).toString().isEmpty()) {
			return true;
		}
	}
	return false;
}

/**
 * Called when the login try is finished.
 */
void Site::loginFinished(Login::Result result)
{
	const bool ok = result == Login::Result::Success;
	m_loggedIn = ok ? LoginStatus::LoggedIn : LoginStatus::LoggedOut;
	if (ok && m_settings != nullptr) {
		m_authRefused.clear();
		if (m_settings->contains("authRefusedApis") || m_settings->contains("authRefusedCredHash")) {
			m_settings->remove("authRefusedApis");
			m_settings->remove("authRefusedCredHash");
			m_settings->sync();
		}
	}

	log(QStringLiteral("[%1] Login finished: %2.").arg(m_url, ok ? "success" : "failure"));
	emit loggedIn(this, ok ? LoginResult::Success : LoginResult::Error);
}


QNetworkRequest Site::makeRequest(QUrl url, const QUrl &pageUrl, const QString &ref, Image *img, const QMap<QString, QString> &cHeaders, bool autoLogin)
{
	if (m_autoLogin && autoLogin && m_loggedIn == LoginStatus::Unknown) {
		login();
	}

	// Force HTTPS if set so in the settings (no mixed content allowed)
	if (m_settings->value("ssl", false).toBool() && url.scheme() == "http" && url.toString().contains(m_url)) {
		url.setScheme("https");
	}

	QNetworkRequest request(url);
	const QString def = ref == "preview" ? "page" : (ref == "image" ? "details" : "");
	QString referer = m_settings->value("referer" + (!ref.isEmpty() ? "_" + ref : QString()), def).toString();
	if (referer.isEmpty() && !ref.isEmpty()) {
		referer = m_settings->value("referer", "none").toString();
	}
	if (referer != "none" && (referer != "page" || !pageUrl.isEmpty())) {
		QString refHeader;
		if (referer == "host") {
			refHeader = url.scheme() + "://" + url.host();
		} else if (referer == "image") {
			refHeader = fixUrl(url).toString();
		} else if (referer == "page" && !pageUrl.isEmpty()) {
			refHeader = fixUrl(pageUrl).toString();
		} else if (referer == "details" && img != nullptr) {
			refHeader = fixUrl(img->pageUrl()).toString();
		}
		request.setRawHeader("Referer", refHeader.toLatin1());
	}

	if (m_login != nullptr) {
		m_login->complementRequest(&request);
	}

	setRequestHeaders(request);

	// Additional headers
	for (auto it = cHeaders.constBegin(); it != cHeaders.constEnd(); ++it) {
		const QString &name = it.key();
		const QString &value = it.value();

		QByteArray val = value.startsWith("md5:")
			? QCryptographicHash::hash(value.toLatin1(), QCryptographicHash::Md5).toHex()
			: value.toLatin1();
		request.setRawHeader(name.toLatin1(), val);
	}

	request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, CACHE_POLICY);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
	return request;
}

void Site::setRequestHeaders(QNetworkRequest &request) const
{
	// Custom headers
	QMap<QString, QString> headers = settingsHeaders();
	for (auto it = headers.constBegin(); it != headers.constEnd(); ++it) {
		request.setRawHeader(it.key().toLatin1(), it.value().toLatin1());
	}

	// User-Agent header tokens and default value
	request.setRawHeader("User-Agent", userAgent().toLatin1());
}

QMap<QString, QString> Site::settingsHeaders() const
{
	QMap<QString, QString> headers;

	QMap<QString, QVariant> legacyHeaders = m_settings->value("headers").toMap();
	for (auto it = legacyHeaders.constBegin(); it != legacyHeaders.constEnd(); ++it) {
		headers.insert(it.key(), it.value().toString());
	}

	m_settings->beginGroup("Headers");
	for (const QString &key : m_settings->childKeys()) {
		headers.insert(key, m_settings->value(key).toString());
	}
	m_settings->endGroup();

	return headers;
}

NetworkReply *Site::get(const QUrl &url, Site::QueryType type, const QUrl &pageUrl, const QString &ref, Image *img, const QMap<QString, QString> &headers)
{
	const QNetworkRequest request = this->makeRequest(url, pageUrl, ref, img, headers);
	return m_manager->get(request, static_cast<int>(type));
}

NetworkReply *Site::post(const QUrl &url, QByteArray data, Site::QueryType type, const QUrl &pageUrl, const QString &ref, Image *img, const QMap<QString, QString> &headers)
{
	const QNetworkRequest request = this->makeRequest(url, pageUrl, ref, img, headers);
	return m_manager->post(request, std::move(data), static_cast<int>(type));
}


QVariant Site::setting(const QString &key, const QVariant &def) const { return m_settings->value(key, def); }
void Site::setSetting(const QString &key, const QVariant &value, const QVariant &def) const { m_settings->setValue(key, value, def); }
void Site::syncSettings() const { m_settings->sync(); }
MixedSettings *Site::settings() const { return m_settings; }
TagDatabase *Site::tagDatabase() const { return m_tagDatabase; }

QString Site::baseUrl() const
{
	const bool ssl = m_settings->value("ssl", false).toBool();
	const QString protocol = (ssl ? QStringLiteral("https") : QStringLiteral("http"));
	return protocol + "://" + m_url;
}

const QString &Site::name() const { return m_name; }
const QString &Site::url() const { return m_url; }
const QString &Site::type() const { return m_type; }
const QString &Site::userAgent() const { return m_userAgent; }

SourceEngine *Site::getSourceEngine() const { return m_sourceEngine; }
const QList<Api *> &Site::getApis() const { return m_apis; }
QList<Api *> Site::getLoggedInApis() const
{
	QList<Api*> ret, refused;
	const bool loggedIn = isLoggedIn(true);
	for (Api *api : m_apis) {
		if (!api->needAuth() || loggedIn) {
			(m_authRefused.contains(api) ? refused : ret).append(api);
		}
	}

	return ret.isEmpty() ? refused : ret;
}
QString Site::authCredentialFingerprint() const
{
	if (m_settings == nullptr) {
		return {};
	}
	QCryptographicHash hash(QCryptographicHash::Sha256);
	auto addField = [&hash](const QString &k, const QString &v) {
		hash.addData(k.toUtf8());
		hash.addData("\0", 1);
		hash.addData(v.toUtf8());
		hash.addData("\n", 1);
	};
	addField("login/type", m_settings->value("login/type", "url").toString());
	addField("sources/usedefault", m_settings->value("sources/usedefault", true).toString());
	for (int i = 1; i <= 4; ++i) {
		const QString key = QStringLiteral("sources/source_%1").arg(i);
		addField(key, m_settings->value(key).toString());
	}
	QSet<QString> authKeys {"pseudo", "password", "apiKey", "userId", "cookie", "accessToken"};
	if (m_auth != nullptr) {
		for (const AuthSettingField &field : m_auth->settingFields()) {
			authKeys.insert(field.id);
		}
	}
	QStringList sortedAuth = authKeys.values();
	std::sort(sortedAuth.begin(), sortedAuth.end());
	for (const QString &id : sortedAuth) {
		addField("auth/" + id, m_settings->value("auth/" + id).toString());
	}
	QStringList rawCookies;
	for (const QNetworkCookie &cookie : m_cookies) {
		rawCookies.append(QString::fromUtf8(cookie.toRawForm()));
	}
	std::sort(rawCookies.begin(), rawCookies.end());
	for (const QString &c : rawCookies) {
		addField("cookie", c);
	}
	return QString::fromLatin1(hash.result().toHex());
}

void Site::markAuthRefused(Api *api)
{
	if (api != nullptr && !m_authRefused.contains(api)) {
		m_authRefused.insert(api);
		if (m_settings != nullptr) {
			QStringList names;
			for (Api *refused : std::as_const(m_authRefused)) {
				if (refused != nullptr) {
					names.append(refused->getName());
				}
			}
			std::sort(names.begin(), names.end());
			m_settings->setValue("authRefusedApis", names, QStringList());
			m_settings->setValue("authRefusedCredHash", authCredentialFingerprint(), QString());
			m_settings->sync();
		}
		log(QStringLiteral("[%1] %2 needs an account or API key; later pages skip it. Add the credentials in the source's settings to use it.").arg(m_url, api->getName()), Logger::Warning);
	}
}
Api *Site::firstValidApi() const
{
	const bool loggedIn = isLoggedIn(true);
	for (Api *api : m_apis) {
		if (!api->needAuth() || loggedIn) {
			return api;
		}
	}
	return nullptr;
}
bool Site::isAuthRefusal(int statusCode, const QString &message)
{
	static const QRegularExpression authRefusal(QStringLiteral("missing authentication|authentication (is )?required|requires authentication"), QRegularExpression::CaseInsensitiveOption);
	return statusCode == 401 || (!message.isEmpty() && authRefusal.match(message).hasMatch());
}
Api *Site::detailsApi() const
{
	// Same order and the same refusals as searches: an API that turned away anonymous requests would
	// turn away the post page too, and a download that needs it (the guessed file address was wrong) fails.
	for (Api *api : getLoggedInApis()) {
		if (api->canLoadDetails()) {
			return api;
		}
	}
	for (Api *api : m_apis) {
		if (api->canLoadDetails()) {
			return api;
		}
	}
	return nullptr;
}
Api *Site::fullDetailsApi() const
{
	for (Api *api : m_apis) {
		if (api->canLoadFullDetails()) {
			return api;
		}
	}
	return nullptr;
}
Api *Site::tagsApi() const
{
	for (Api *api : m_apis) {
		if (api->canLoadTags()) {
			return api;
		}
	}
	return nullptr;
}
ApiEndpoint *Site::apiEndpoint(const QString &name) const
{
	for (Api *api : m_apis) {
		ApiEndpoint *endpoint = api->endpoints().value(name);
		if (endpoint != nullptr) {
			return endpoint;
		}
	}
	return nullptr;
}

bool Site::autoLogin() const { return m_autoLogin; }
void Site::setAutoLogin(bool autoLogin) { m_autoLogin = autoLogin; }

QString Site::fixLoginUrl(QString url) const
{
	if (m_auth == nullptr || m_login == nullptr) {
		return url;
	}

	return m_login->complementUrl(std::move(url));
}

QUrl Site::fixUrl(const QString &url, const QUrl &old) const
{
	if (url.isEmpty()) {
		return QUrl();
	}

	const bool ssl = m_settings->value("ssl", false).toBool();
	const QString protocol = (ssl ? QStringLiteral("https") : QStringLiteral("http"));

	if (url.startsWith("//")) {
		return QUrl(protocol + ":" + url);
	}
	if (url.startsWith("/")) {
		const QString baseUrl = m_url.mid(m_url.indexOf('/'));
		const QString right = url.startsWith(baseUrl) ? url.mid(baseUrl.length()) : url;
		return QUrl(protocol + "://" + m_url + right);
	}

	if (!url.startsWith("http")) {
		if (old.isValid()) {
			return old.resolved(QUrl(url));
		}
		return QUrl(protocol + "://" + m_url + "/" + url);
	}

	if (url.startsWith("http://") && ssl && url.contains(m_url)) {
		return QUrl(protocol + "://" + url.mid(7));
	}

	return QUrl(url);
}

const QList<QNetworkCookie> &Site::cookies() const
{
	return m_cookies;
}

PersistentCookieJar *Site::cookieJar() const
{
	return m_cookieJar;
}

bool Site::isLoggedIn(bool unknown, bool pending) const
{
	if (unknown) {
		return m_loggedIn != LoginStatus::LoggedOut;
	}

	if (pending && m_loggedIn == LoginStatus::Pending) {
		return true;
	}

	return m_loggedIn == LoginStatus::LoggedIn;
}
