#ifndef CLI_H
#define CLI_H

#include <QMap>
#include <QString>
#include <QStringList>


class Profile;
class QCoreApplication;

int parseAndRunCliArgs(QCoreApplication *app, Profile *profile, bool defaultToGui, QMap<QString, QString> &params, QStringList &positionalArgs);

/**
 * Whether these arguments start a command of the command-style CLI ("source …", "source-registry …").
 * Only the first argument after the program (and -c / --cli) counts: "-t source" is a search for the tag.
 */
bool usesCommandParser(const QStringList &arguments);

#endif // CLI_H
