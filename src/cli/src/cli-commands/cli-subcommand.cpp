#include "cli-subcommand.h"
#include <utility>


CliSubcommand::CliSubcommand(QStringList arguments, QObject *parent)
	: CliCommand(parent), m_arguments(std::move(arguments))
{}


bool CliSubcommand::validate()
{
	// No-op
	return true;
}

void CliSubcommand::run()
{
	// No-op
}

int CliSubcommand::execute()
{
	if (!validate()) {
		return 1;
	}

	// Get and execute the command
	m_parser.process(m_arguments);
	CliCommand *cmd = getCommand(m_parser.command());
	if (cmd != nullptr) {
		int ret = cmd->execute();
		cmd->deleteLater();
		return ret;
	}

	// If we're here, no command was passed (help, success) or the one passed does not exist (failure)
	m_parser.showHelp(m_parser.positionalArguments().isEmpty() ? 0 : 1);
}
