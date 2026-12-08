#include "thumbnail-loader.h"
#include <QBuffer>
#include <algorithm>
#include <cmath>
#include <QImageReader>
#include <QNetworkRequest>
#include <QTimer>
#include "logger.h"
#include "models/image.h"
#include "models/site.h"
#include "network/network-follow.h"
#include "network/network-reply.h"


namespace
{
	constexpr qint64 MaxPreviewBytes = 16 * 1024 * 1024;
	// Long comic strips have thumbnails like 270 x 8366; the pixel budget still bounds memory.
	constexpr int MaxPreviewDimension = 30000;
	constexpr qint64 MaxPreviewPixels = 16 * 1024 * 1024;
}

ThumbnailLoader::ThumbnailLoader(QSharedPointer<Image> image, const QSize &bounds, bool smartSize, QObject *parent)
	: QObject(parent), m_image(std::move(image)), m_bounds(bounds), m_smartSize(smartSize)
{
	reset();
}

ThumbnailLoader::~ThumbnailLoader()
{
	if (m_reply != nullptr) {
		disconnect(m_reply, nullptr, this, nullptr);
		m_reply->abort();
		m_reply->deleteLater();
		m_reply = nullptr;
	}
}

const QSharedPointer<Image> &ThumbnailLoader::image() const { return m_image; }
QString ThumbnailLoader::error() const { return m_error; }
bool ThumbnailLoader::isLoading() const { return m_reply != nullptr; }

void ThumbnailLoader::reset()
{
	m_url = m_smartSize ? m_image->mediaForSize(m_bounds, true).url : m_image->url(Image::Size::Thumbnail);
	m_fallbackUrls.clear();
	for (const auto size : { Image::Size::Thumbnail, Image::Size::Sample }) {
		const QUrl url = m_image->url(size);
		if (url.isValid() && !url.isEmpty() && url != m_url && !m_fallbackUrls.contains(url)) {
			m_fallbackUrls.append(url);
		}
	}
	m_redirectsSeen.clear();
	m_redirectHops = 0;
	m_retries = 0;
}

void ThumbnailLoader::retry()
{
	m_aborted = false;
	reset();
	load();
}

void ThumbnailLoader::abort()
{
	m_aborted = true;
	if (m_reply != nullptr && m_reply->isRunning()) {
		m_reply->abort();
	}
}

void ThumbnailLoader::load()
{
	if (m_aborted) {
		return;
	}
	if (!m_image->previewImage().isNull()) {
		finish();
		return;
	}
	Site *site = m_image->parentSite();
	if (!site || !m_url.isValid() || m_url.isEmpty()) {
		fail(tr("No thumbnail URL is available."));
		return;
	}
	if (m_reply != nullptr) {
		disconnect(m_reply, nullptr, this, nullptr);
		m_reply->deleteLater();
	}
	m_reply = site->get(site->fixUrl(m_url.toString()), Site::QueryType::Thumbnail, m_image->parentUrl(), "preview");
	connect(m_reply, &NetworkReply::finished, this, &ThumbnailLoader::replyFinished);
	connect(m_reply, &NetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
		if (received > MaxPreviewBytes || total > MaxPreviewBytes) {
			fail(tr("Thumbnail exceeds the 16 MiB preview limit."));
		}
	});
	connect(m_reply, &NetworkReply::readyRead, this, [this]() {
		if (m_reply && m_reply->bytesAvailable() > MaxPreviewBytes) {
			fail(tr("Thumbnail exceeds the 16 MiB preview limit."));
		}
	});
}

void ThumbnailLoader::fail(const QString &reason)
{
	m_error = reason;
	if (m_reply) {
		disconnect(m_reply, nullptr, this, nullptr);
		m_reply->abort();
		m_reply->deleteLater();
		m_reply = nullptr;
	}
	if (!m_aborted && m_image->parentSite() && !m_fallbackUrls.isEmpty()) {
		m_url = m_fallbackUrls.takeFirst();
		m_redirectsSeen.clear();
		m_redirectHops = 0;
		m_retries = 0;
		load();
		return;
	}
	if (!m_aborted) {
		log(QStringLiteral("Thumbnail failed for %1: %2").arg(m_image->pageUrl().toString(), reason), Logger::Warning);
	}
	finish();
}

void ThumbnailLoader::replyFinished()
{
	if (m_aborted || !m_reply) {
		return;
	}
	if (m_reply->error() == NetworkReply::NetworkError::OperationCanceledError) {
		// Cancelled elsewhere, not by abort() here: try a fallback or report it, never stay pending.
		fail(tr("Thumbnail timed out."));
		return;
	}

	const QUrl target = m_reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
	if (!target.isEmpty()) {
		const QUrl redirection = m_reply->url().resolved(target);
		QString reason;
		if (NetworkFollow::takeRedirect(m_reply->url(), redirection, &m_redirectsSeen, &m_redirectHops, &reason) == NetworkFollow::Action::Stop) {
			fail(tr("Thumbnail redirect stopped: %1").arg(reason));
			return;
		}
		m_url = redirection;
		load();
		return;
	}
	if (m_reply->error() != NetworkReply::NetworkError::NoError) {
		// Quiet retries for momentary failures (1 s, then 4 s), which otherwise left an error tile until reloaded by hand.
		if (m_retries < 2 && NetworkFollow::isTransient(m_reply->error(), m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt())) {
			disconnect(m_reply, nullptr, this, nullptr);
			m_reply->deleteLater();
			m_reply = nullptr;
			QTimer::singleShot(m_retries++ == 0 ? 1000 : 4000, this, &ThumbnailLoader::load);
			return;
		}
		fail(tr("Thumbnail could not load: %1").arg(m_reply->errorString()));
		return;
	}
	if (m_reply->bytesAvailable() > MaxPreviewBytes) {
		fail(tr("Thumbnail exceeds the 16 MiB preview limit."));
		return;
	}
	QByteArray data = m_reply->readAll();
	if (data.size() > MaxPreviewBytes) {
		fail(tr("Thumbnail exceeds the 16 MiB preview limit."));
		return;
	}
	QBuffer buffer(&data);
	buffer.open(QIODevice::ReadOnly);
	QImageReader reader(&buffer);
	reader.setAutoTransform(true);
	const auto excessive = [](const QSize &size) {
		return size.width() > MaxPreviewDimension || size.height() > MaxPreviewDimension || static_cast<qint64>(size.width()) * size.height() > MaxPreviewPixels;
	};
	// Some formats only know their size once decoded; Qt's allocation limit still bounds those.
	const QSize size = reader.size();
	if (size.isValid() && excessive(size)) {
		fail(tr("Thumbnail has invalid or excessive image dimensions."));
		return;
	}
	// A preview only has to cover its tile at up to twice the screen's pixel density. A sample-sized fallback
	// (850 px and up) is decoded at that size instead of in full, and the feed does not keep megabytes per tile.
	if (size.isValid() && m_bounds.isValid() && size.width() > 0 && size.height() > 0) {
		// The reader reports the size before EXIF rotation, so cover the tile in either orientation.
		const double bw = 2.0 * m_bounds.width(), bh = 2.0 * m_bounds.height();
		const double cover = std::max({ bw / size.width(), bh / size.height(), bh / size.width(), bw / size.height() });
		if (cover < 1.0 && reader.supportsOption(QImageIOHandler::ScaledSize)) {
			reader.setScaledSize(QSize(std::max(1, int(std::ceil(size.width() * cover))), std::max(1, int(std::ceil(size.height() * cover)))));
		}
	}
	const QImage pixels = reader.read();
	if (pixels.isNull() || excessive(pixels.size())) {
		fail(tr("Thumbnail could not be decoded: %1").arg(reader.errorString()));
		return;
	}
	m_error.clear();
	m_image->setPreviewImage(QPixmap::fromImage(pixels));
	finish();
}

void ThumbnailLoader::finish()
{
	if (m_reply != nullptr) {
		disconnect(m_reply, nullptr, this, nullptr);
		m_reply->deleteLater();
		m_reply = nullptr;
	}
	if (!m_aborted) {
		emit finished();
	}
}
