#ifndef SITE_LIST_CLI_COMMAND_H
#define SITE_LIST_CLI_COMMAND_H

#include <QJsonArray>
#include <QObject>
#include "../cli-action.h"


class Profile;

class SiteListCliCommand : public CliAction
{
	Q_OBJECT

	public:
		explicit SiteListCliCommand(QStringList arguments, Profile *profile, QObject *parent = nullptr);

		bool validate() override;
		void run() override;

		/**
		 * Every source as JSON, for scripts and AI agents: url, name, engine, APIs, whether it is selected
		 * and whether a login is set up. Never a username, password, key or cookie.
		 */
		static QJsonArray describe(Profile *profile);

	private:
		Profile *m_profile;
};

#endif // SITE_LIST_CLI_COMMAND_H
