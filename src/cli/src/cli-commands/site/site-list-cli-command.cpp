#include "site-list-cli-command.h"
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <utility>
#include "models/api/api.h"
#include "models/profile.h"
#include "models/site.h"


SiteListCliCommand::SiteListCliCommand(QStringList arguments, Profile *profile, QObject *parent)
	: CliAction(std::move(arguments), parent), m_profile(profile)
{
	m_parser.addHelpOptionOnly();
	m_parser.setApplicationDescription("List sources");
	m_parser.setPrefix({ "source", "list" });
	m_parser.addOption(QCommandLineOption({ "j", "json" }, "Print every source as a JSON array (url, name, type, apis, selected, login)."));
}

QJsonArray SiteListCliCommand::describe(Profile *profile)
{
	const QStringList selected = profile->getSettings()->value("sites").toStringList();
	QJsonArray result;
	const QMap<QString, Site*> &sites = profile->getSites();
	for (auto it = sites.constBegin(); it != sites.constEnd(); ++it) {
		const Site *site = it.value();
		QJsonArray apis;
		for (const Api *api : site->getApis()) {
			apis.append(api->getName());
		}
		result.append(QJsonObject {
			{ "url", site->url() },
			{ "name", site->name() },
			{ "type", site->type() },
			{ "apis", apis },
			{ "selected", selected.contains(site->url()) },
			{ "login", site->hasLoginCredentials() },
		});
	}
	return result;
}


bool SiteListCliCommand::validate()
{
	// Nothing to validate
	return true;
}

void SiteListCliCommand::run()
{
	if (m_parser.isSet("json")) {
		// An empty array is a valid answer for a profile without sources: scripts never parse a warning.
		QTextStream(stdout) << QJsonDocument(describe(m_profile)).toJson(QJsonDocument::Compact) << Qt::endl;
		emit finished(0);
		return;
	}

	// Log a warning and early return if no sites are found
	const QMap<QString, Site*> &sites = m_profile->getSites();
	if (sites.isEmpty()) {
		qWarning() << "No sites found";
		emit finished(0);
		return;
	}

	// Print all sites' urls
	QTextStream stdOut(stdout);
	for (auto it = sites.constBegin(); it != sites.constEnd(); ++it) {
		stdOut << it.value()->url() << Qt::endl;
	}

	emit finished(0);
}
