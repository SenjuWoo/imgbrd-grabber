#ifndef STORY_DIALOG_H
#define STORY_DIALOG_H

#include <QDialog>
#include <QSharedPointer>
#include "ai/picture-story.h"


class Image;
class Profile;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QWidget;
struct LibraryEntry;

/**
 * Shows the AI-written story behind one picture, and writes it when there is none yet.
 * The provider settings live in the dialog the first time so no extra settings page is needed.
 */
class StoryDialog : public QDialog
{
	Q_OBJECT

	public:
		/** A picture from a website: its story is kept under its Library picture when it is saved there. */
		StoryDialog(Profile *profile, const QSharedPointer<Image> &image, QWidget *parent = nullptr);
		/** A Library picture, including imports that have no source yet. */
		StoryDialog(Profile *profile, const LibraryEntry &entry, QWidget *parent = nullptr);
		~StoryDialog() override;

		/** Writes a story for every favorited Library picture that has none, one at a time. */
		static void writeForFavorites(Profile *profile, QWidget *parent);

	private:
		StoryDialog(Profile *profile, StorySubject subject, const QString &legacyKey, QWidget *parent);
		void generate(bool tagsOnly = false);
		void showSettings(bool visible);
		void saveSettings();
		void setStory(const QString &text, const QString &model);
		void pickVisionModel();

		Profile *m_profile;
		StorySubject m_subject;
		QString m_key;
		PictureStory *m_story;
		QPlainTextEdit *m_text;
		QLabel *m_status;
		QWidget *m_settings;
		QLineEdit *m_baseUrl;
		QLineEdit *m_apiKey;
		QLineEdit *m_model;
		QLineEdit *m_writerModel;
		QCheckBox *m_quality;
		QCheckBox *m_auto;
		QPushButton *m_generate;
		QPushButton *m_tagsOnly;
};

#endif // STORY_DIALOG_H
