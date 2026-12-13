#include "models/visual-encoder.h"
#include <QMutex>
#include <QPair>
#include <QQueue>
#include "models/library-image-encoder.h"


namespace
{
	class Worker : public QObject
	{
		public:
			using DeliverFn = std::function<void (const QList<QString> &, const QList<QVector<float>> &, const QString &)>;

			Worker(QString modelPath, QString runtimeDirectory, std::shared_ptr<std::atomic_bool> stopping, QObject *owner, DeliverFn deliver)
				: m_modelPath(std::move(modelPath)), m_runtimeDirectory(std::move(runtimeDirectory)), m_stopping(std::move(stopping)), m_owner(owner), m_deliver(std::move(deliver))
			{}

			void enqueue(const QString &key, const QImage &image)
			{
				QMutexLocker lock(&m_mutex);
				m_queue.enqueue({key, image});
				if (!m_scheduled) {
					m_scheduled = true;
					QMetaObject::invokeMethod(this, [this]() { processQueue(); }, Qt::QueuedConnection);
				}
			}

		private:
			static constexpr int MaxBatch = 8;

			bool ensureOpen(QString *error)
			{
				if (!m_encoder) {
					m_encoder = std::make_unique<LibraryImageEncoder>(m_runtimeDirectory);
					m_opened = m_encoder->open(m_modelPath, &m_openError);
				}
				if (!m_opened) {
					*error = m_openError;
					return false;
				}
				return true;
			}

			void processQueue()
			{
				while (!m_stopping->load()) {
					QList<QString> keys;
					QList<QImage> images;
					{
						QMutexLocker lock(&m_mutex);
						if (m_queue.isEmpty()) {
							m_scheduled = false;
							return;
						}
						while (!m_queue.isEmpty() && keys.size() < MaxBatch) {
							const auto item = m_queue.dequeue();
							keys.append(item.first);
							images.append(item.second);
						}
					}

					QString openErr;
					const bool ready = ensureOpen(&openErr);
					QList<QVector<float>> vectors;
					QString batchErr;
					if (ready) {
						vectors = m_encoder->encodeBatch(images, &batchErr);
					}

					if (m_stopping->load()) {
						return;
					}

					const QString errorMsg = !ready ? openErr : batchErr;
					const auto deliver = m_deliver;
					QMetaObject::invokeMethod(m_owner, [deliver, keys, vectors, errorMsg, stopping = m_stopping]() {
					if (!stopping->load()) {
						deliver(keys, vectors, errorMsg);
					}
				}, Qt::QueuedConnection);
				}
			}

			QString m_modelPath;
			QString m_runtimeDirectory;
			std::shared_ptr<std::atomic_bool> m_stopping;
			QObject *m_owner;
			DeliverFn m_deliver;
			std::unique_ptr<LibraryImageEncoder> m_encoder;
			bool m_opened = false;
			QString m_openError;
			QMutex m_mutex;
			QQueue<QPair<QString, QImage>> m_queue;
			bool m_scheduled = false;
	};
}

VisualEncoder::VisualEncoder(const QString &modelPath, const QString &runtimeDirectory, QObject *parent)
	: QObject(parent), m_stopping(std::make_shared<std::atomic_bool>(false))
{
	qRegisterMetaType<QVector<float>>();
	m_worker = new Worker(modelPath, runtimeDirectory, m_stopping, this, [this](const QList<QString> &keys, const QList<QVector<float>> &vectors, const QString &errorMsg) {
		deliverBatch(keys, vectors, errorMsg);
	});
	m_worker->moveToThread(&m_thread);
	connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
	m_thread.setObjectName("VisualEncoder");
	m_thread.start(QThread::LowPriority);
}

VisualEncoder::~VisualEncoder()
{
	m_stopping->store(true);
	m_thread.quit();
	m_thread.wait();
}

int VisualEncoder::pending() const
{
	return m_pending;
}

void VisualEncoder::request(const QString &key, const QImage &image)
{
	++m_pending;
	// Resize only on the worker if needed, avoiding GUI-thread PNG encode/decode overhead.
	const QImage scaled = image.isNull() ? image
		: (image.width() > 384 || image.height() > 384 ? image.scaled(384, 384, Qt::KeepAspectRatio, Qt::SmoothTransformation) : image.copy());
	static_cast<Worker *>(m_worker)->enqueue(key, scaled);
}

void VisualEncoder::deliverBatch(const QList<QString> &keys, const QList<QVector<float>> &vectors, const QString &errorMsg)
{
	for (int i = 0; i < keys.size(); ++i) {
		--m_pending;
		const QVector<float> vec = i < vectors.size() ? vectors[i] : QVector<float>{};
		if (vec.isEmpty()) {
			emit failed(keys[i], errorMsg.isEmpty() ? QStringLiteral("Visual encoding failed.") : errorMsg);
		} else {
			emit encoded(keys[i], vec);
		}
	}
}
