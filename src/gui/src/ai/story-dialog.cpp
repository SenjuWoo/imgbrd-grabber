#include "ai/story-dialog.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QVBoxLayout>
#include "ai/picture-story.h"
#include "ai/story-models.h"
#include "models/image.h"
#include "models/library-store.h"
#include "models/profile.h"
#include "models/story-store.h"
#include "ui/toast.h"


namespace
{
	/** The local file behind a Library picture, for imports that have no public URL to send. */
	QString localPathFor(Profile *profile, const QString &key, qint64 collection = 0)
	{
		for (const QString &path : profile->library()->entry(key, collection).localPaths) {
			if (QFileInfo::exists(path)) {
				return path;
			}
		}
		return {};
	}
}


namespace
{
	StorySubject subjectFor(Profile *profile, const QSharedPointer<Image> &image)
	{
		if (image.isNull()) {
			return {};
		}
		StorySubject subject = StorySubject::fromImage(*image);
		// A picture linked to a Library import, or saved from another source, shares that picture's story.
		const QString library = profile->library()->keyForImage(*image);
		if (!library.isEmpty()) {
			subject.key = library;
		}
		return subject;
	}

	QString legacyKeyFor(Profile *profile, const LibraryEntry &entry)
	{
		// Before 7.23 the dialog kept stories under the source's own key, not the Library picture's.
		Image image(profile);
		if (entry.image.value("website").toString().isEmpty() || !image.read(entry.image, profile->getSites())) {
			return {};
		}
		return StorySubject::fromImage(image).key;
	}
}

StoryDialog::StoryDialog(Profile *profile, const QSharedPointer<Image> &image, QWidget *parent)
	: StoryDialog(profile, subjectFor(profile, image), image.isNull() ? QString() : StorySubject::fromImage(*image).key, parent)
{}

StoryDialog::StoryDialog(Profile *profile, const LibraryEntry &entry, QWidget *parent)
	: StoryDialog(profile, StorySubject::fromEntry(entry, profile), legacyKeyFor(profile, entry), parent)
{}

StoryDialog::StoryDialog(Profile *profile, StorySubject subject, const QString &legacyKey, QWidget *parent)
	: QDialog(parent), m_profile(profile), m_subject(std::move(subject)), m_story(new PictureStory(profile, this))
{
	setWindowTitle(tr("Story behind the picture"));
	resize(560, 480);
	m_key = m_subject.key;

	m_text = new QPlainTextEdit(this);
	m_text->setReadOnly(true);
	m_text->setPlaceholderText(tr("The story appears here."));

	m_status = new QLabel(this);
	m_status->setWordWrap(true);
	// Provider error messages land here: shown as text, never rendered as HTML.
	m_status->setTextFormat(Qt::PlainText);

	// Provider settings; hidden once a key is saved, reachable from the button below.
	m_settings = new QWidget(this);
	auto *form = new QFormLayout(m_settings);
	form->setContentsMargins(0, 0, 0, 0);
	m_baseUrl = new QLineEdit(PictureStory::baseUrl(profile), m_settings);
	m_baseUrl->setPlaceholderText(QStringLiteral("https://openrouter.ai/api/v1"));
	m_apiKey = new QLineEdit(PictureStory::apiKey(profile), m_settings);
	m_apiKey->setEchoMode(QLineEdit::Password);
	m_apiKey->setPlaceholderText(QStringLiteral("sk-or-…"));

	auto *modelRow = new QWidget(m_settings);
	auto *modelLayout = new QHBoxLayout(modelRow);
	modelLayout->setContentsMargins(0, 0, 0, 0);
	m_model = new QLineEdit(PictureStory::model(profile), modelRow);
	m_model->setPlaceholderText(QStringLiteral("openrouter/auto"));
	auto *find = new QPushButton(tr("Find vision models…"), modelRow);
	modelLayout->addWidget(m_model, 1);
	modelLayout->addWidget(find);

	m_auto = new QCheckBox(m_settings);
	m_auto->setChecked(PictureStory::autoModel(profile));
	m_quality = new QCheckBox(tr("Quality: read the scene first, then write from it"), m_settings);
	m_quality->setChecked(PictureStory::quality(profile));
	m_writerModel = new QLineEdit(PictureStory::writerModel(profile), m_settings);
	m_writerModel->setPlaceholderText(tr("same model as the picture"));

	form->addRow(tr("Base URL"), m_baseUrl);
	form->addRow(tr("API key"), m_apiKey);
	form->addRow(tr("Model"), modelRow);
	form->addRow(QString(), m_auto);
	form->addRow(QString(), m_quality);
	form->addRow(tr("Writing model"), m_writerModel);

	// An automatic choice makes the model field moot; a typed model is a decision and turns it off. The label
	// always says which of the two is active, and which model automatic mode settled on.
	const auto syncModelField = [this]() {
		const bool automatic = m_auto->isChecked();
		m_model->setEnabled(!automatic);
		m_writerModel->setEnabled(m_quality->isChecked());
		if (!automatic) {
			m_auto->setText(tr("Manual model"));
			return;
		}
		const QString cached = PictureStory::cachedAutoModel(m_profile);
		m_auto->setText(cached.isEmpty()
			? tr("Automatic: best free vision model (looked up on the first story)")
			: tr("Automatic: best free vision model (currently %1)").arg(cached));
	};
	syncModelField();
	connect(m_auto, &QCheckBox::toggled, this, syncModelField);
	connect(m_quality, &QCheckBox::toggled, this, syncModelField);
	connect(m_model, &QLineEdit::textEdited, this, [this](const QString &text) {
		if (!text.trimmed().isEmpty() && m_auto->isChecked()) {
			m_auto->setChecked(false);
		}
	});
	connect(find, &QPushButton::clicked, this, &StoryDialog::pickVisionModel);

	auto *buttons = new QDialogButtonBox(this);
	m_generate = buttons->addButton(tr("Write a story"), QDialogButtonBox::ActionRole);
	// Only offered after the picture could not be used: writing from tags is a choice, never a silent fallback.
	m_tagsOnly = buttons->addButton(tr("Write from tags only"), QDialogButtonBox::ActionRole);
	m_tagsOnly->setVisible(false);
	auto *copy = buttons->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
	auto *settings = buttons->addButton(tr("AI settings"), QDialogButtonBox::ActionRole);
	buttons->addButton(QDialogButtonBox::Close);

	auto *layout = new QVBoxLayout(this);
	layout->addWidget(m_text, 1);
	layout->addWidget(m_status);
	layout->addWidget(m_settings);
	layout->addWidget(buttons);

	connect(m_generate, &QPushButton::clicked, this, [this]() { generate(); });
	connect(m_tagsOnly, &QPushButton::clicked, this, [this]() { generate(true); });
	connect(copy, &QPushButton::clicked, this, [this]() {
		QApplication::clipboard()->setText(m_text->toPlainText());
	});
	connect(settings, &QPushButton::clicked, this, [this]() { showSettings(m_settings->isHidden()); });
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(m_story, &PictureStory::ready, this, [this](const QString &key, const QString &text) {
		setStory(text, m_story->modelUsed());
		if (m_story->usedPicture()) {
			const QString writer = m_story->modelUsed();
			const QString vision = m_story->visionModel();
			m_status->setText(PictureStory::quality(m_profile) && !vision.isEmpty() && vision != writer
				? tr("Scene read by %1, story written by %2.").arg(vision, writer)
				: tr("Written from the picture and its tags by %1.").arg(writer));
		} else {
			m_status->setText(tr("Written from tags only by %1, because no picture was sent.").arg(m_story->modelUsed()));
		}
		m_generate->setEnabled(true);
		m_tagsOnly->setVisible(false);
		Q_UNUSED(key)
	});
	connect(m_story, &PictureStory::failed, this, [this](const QString &key, const QString &error) {
		m_status->setText(error);
		m_generate->setEnabled(true);
		// Offer the three ways forward the failure allows, and only those.
		const PictureStory::Error kind = m_story->errorKind();
		const bool pictureProblem = kind == PictureStory::Error::ImageRejected || kind == PictureStory::Error::NoPicture;
		m_tagsOnly->setVisible(pictureProblem && !m_subject.isEmpty());
		if (kind == PictureStory::Error::InvalidModel || kind == PictureStory::Error::ImageRejected) {
			showSettings(true);
		}
		Q_UNUSED(key)
	});

	// A story already written is shown as is; otherwise write it if the provider is set up.
	const StoryStore stories(profile->getPath());
	QString existing = stories.story(m_key);
	if (existing.isEmpty() && !legacyKey.isEmpty() && legacyKey != m_key) {
		existing = stories.story(legacyKey);
	}
	if (!existing.isEmpty()) {
		m_text->setPlainText(existing);
		m_status->setText(tr("Saved story."));
	} else if (PictureStory::configured(profile)) {
		generate();
	} else {
		m_status->setText(PictureStory::settingsProblem(profile));
	}
	showSettings(!PictureStory::configured(profile));
}

StoryDialog::~StoryDialog()
{
	m_story->abort();
}

void StoryDialog::showSettings(bool visible)
{
	m_settings->setVisible(visible);
}

void StoryDialog::saveSettings()
{
	PictureStory::configure(m_profile, m_baseUrl->text(), m_apiKey->text(), m_model->text());
	PictureStory::setAutoModel(m_profile, m_auto->isChecked());
	PictureStory::setQuality(m_profile, m_quality->isChecked());
	PictureStory::setWriterModel(m_profile, m_writerModel->text());
	m_profile->getSettings()->sync();
}

void StoryDialog::setStory(const QString &text, const QString &model)
{
	m_text->setPlainText(text);
	StoryStore(m_profile->getPath()).setStory(m_key, text, model);
}

void StoryDialog::pickVisionModel()
{
	// The provider's own list decides here too; nothing paid is ever chosen without the user seeing it.
	saveSettings();
	// A lookup these settings cannot make fails before the wait starts, and nothing would ever close the spinner.
	const QString problem = PictureStory::settingsProblem(m_profile);
	if (!problem.isEmpty()) {
		m_status->setText(problem);
		return;
	}
	auto *catalog = new StoryModelCatalog(m_profile, this);
	// Both are released once the wait is over, after the catalogue can no longer reach the progress dialog.
	auto *progress = new QProgressDialog(tr("Reading the model list…"), tr("Cancel"), 0, 0, this);
	progress->setWindowModality(Qt::WindowModal);
	progress->setMinimumDuration(0);
	connect(catalog, &StoryModelCatalog::failed, this, [this, progress](const QString &error) {
		progress->close();
		m_status->setText(error);
	});
	connect(catalog, &StoryModelCatalog::ready, this, [this, progress](const QList<StoryModel> &models) {
		progress->close();
		QStringList labels;
		QStringList ids;
		for (const StoryModel &model : models) {
			if (!model.images) {
				continue;
			}
			const QString price = model.free ? tr("free") : tr("paid");
			labels.append(QStringLiteral("%1 — %2, %3").arg(model.id, price, tr("reads images")));
			ids.append(model.id);
		}
		if (ids.isEmpty()) {
			m_status->setText(tr("This provider lists no model that reads images; type the model id yourself."));
			return;
		}
		bool accepted = false;
		const QString chosen = QInputDialog::getItem(this, tr("Vision models"), tr("Model:"), labels, 0, false, &accepted);
		if (!accepted) {
			return;
		}
		const int index = labels.indexOf(chosen);
		if (index >= 0) {
			m_model->setText(ids.at(index));
			m_auto->setChecked(false);
		}
	});
	catalog->fetch();
	progress->exec();
	// Cancel ends the lookup too: a list that arrives later must not open a picker the user already dismissed.
	disconnect(catalog, nullptr, this, nullptr);
	catalog->deleteLater();
	progress->deleteLater();
}

void StoryDialog::generate(bool tagsOnly)
{
	if (m_subject.isEmpty()) {
		return;
	}
	saveSettings();
	if (!PictureStory::configured(m_profile)) {
		showSettings(true);
		m_status->setText(PictureStory::settingsProblem(m_profile));
		return;
	}
	showSettings(false);
	m_generate->setEnabled(false);
	m_tagsOnly->setVisible(false);
	m_status->setText(tagsOnly ? tr("Writing from tags…") : tr("Writing…"));
	m_story->generate(m_subject, localPathFor(m_profile, m_key), tagsOnly);
}


namespace
{
	/** Writes stories one picture at a time so a slow provider cannot flood the queue. */
	class StoryBatch : public QObject
	{
		public:
			StoryBatch(Profile *profile, QWidget *parent)
				: QObject(parent), m_profile(profile), m_parent(parent), m_store(profile->getPath()), m_writer(new PictureStory(profile, this))
			{
				// Favorites can be set on the whole Library and inside a collection: take both, once each.
				StoryStore store(profile->getPath());
				QSet<QString> collected;
				const auto add = [this, &store, &collected](qint64 collection) {
					for (const auto &entry : m_profile->library()->ratedEntries(collection)) {
						if (!entry.favorite || entry.image.isEmpty() || store.contains(entry.key) || collected.contains(entry.key)) {
							continue;
						}
						const QString legacy = legacyKeyFor(m_profile, entry);
						if (!legacy.isEmpty() && store.contains(legacy)) {
							continue; // Written by the dialog before stories were kept under the Library picture.
						}
						// Imports without a source are included: their local file is sent instead of a URL.
						collected.insert(entry.key);
						m_paths.append(localPathFor(m_profile, entry.key, collection));
						m_subjects.append(StorySubject::fromEntry(entry, m_profile));
					}
				};
				add(0);
				for (const auto &collection : m_profile->library()->collections()) {
					add(collection.id);
				}
			}

			~StoryBatch() override
			{
				// The progress dialog belongs to the parent window, which outlives many batches.
				if (m_progress != nullptr) {
					m_progress->deleteLater();
				}
			}

			void run()
			{
				if (m_subjects.isEmpty()) {
					Toast::show(m_parent, StoryDialog::tr("Every favorite already has a story."), 3000);
					deleteLater();
					return;
				}
				m_progress = new QProgressDialog(StoryDialog::tr("Writing stories for favorites…"), StoryDialog::tr("Stop"), 0, int(m_subjects.size()), m_parent);
				m_progress->setWindowModality(Qt::WindowModal);
				m_progress->setMinimumDuration(0);
				connect(m_progress, &QProgressDialog::canceled, this, [this]() {
					m_writer->abort();
					m_stopped = true;
					m_progress->close();
					deleteLater();
				});
				connect(m_writer, &PictureStory::ready, this, [this](const QString &, const QString &text) {
					m_store.setStory(m_subjects.value(m_index).key, text, m_writer->modelUsed());
					++m_index;
					next();
				});
				connect(m_writer, &PictureStory::failed, this, [this](const QString &, const QString &error) {
					if (m_progress != nullptr) {
						m_progress->close();
					}
					QMessageBox box(QMessageBox::Warning, StoryDialog::tr("Story"), StoryDialog::tr("Stopped after %n story(ies): %1", "", m_index).arg(error), QMessageBox::Ok, m_parent);
					// The reason comes from the provider: shown as text, never rendered as HTML.
					box.setTextFormat(Qt::PlainText);
					box.exec();
					deleteLater();
				});
				next();
			}

		private:
			void next()
			{
				if (m_stopped) {
					return;
				}
				if (m_index >= m_subjects.size()) {
					if (m_progress != nullptr) {
						m_progress->close();
					}
					Toast::show(m_parent, StoryDialog::tr("Wrote %n story(ies) for favorites.", "", int(m_subjects.size())), 3500);
					deleteLater();
					return;
				}
				if (m_progress != nullptr) {
					m_progress->setValue(m_index);
				}
				// A modal progress dialog processes events inside setValue(): Stop may have been pressed just now.
				if (m_stopped) {
					return;
				}
				// m_index only moves in ready(), so the story is saved under the picture it was written for.
				m_writer->generate(m_subjects.at(m_index), m_paths.value(m_index));
			}

			Profile *m_profile;
			QWidget *m_parent;
			StoryStore m_store;
			PictureStory *m_writer;
			QPointer<QProgressDialog> m_progress;
			QStringList m_paths;
			QList<StorySubject> m_subjects;
			int m_index = 0;
			bool m_stopped = false;
	};
}

void StoryDialog::writeForFavorites(Profile *profile, QWidget *parent)
{
	if (!PictureStory::configured(profile)) {
		QMessageBox::information(parent, tr("Story"), PictureStory::settingsProblem(profile));
		return;
	}
	auto *batch = new StoryBatch(profile, parent);
	batch->run();
}
