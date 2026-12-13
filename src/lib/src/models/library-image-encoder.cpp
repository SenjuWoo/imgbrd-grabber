#include "library-image-encoder.h"
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QLibrary>
#include <QScopeGuard>
#include <QThread>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include "logger.h"
#include "vendor/onnxruntime/onnxruntime_c_api.h"
#if defined(Q_OS_WIN)
	#include <dxgi.h>
#endif

namespace
{
	constexpr int ImageSize = 224;
	constexpr int EmbeddingSize = 768;
	constexpr float Mean[] = {0.5f, 0.5f, 0.5f};
	constexpr float Deviation[] = {0.5f, 0.5f, 0.5f};

	void fail(QString *error, const QString &message)
	{
		if (error) {
			*error = message;
		}
	}

	#if defined(Q_OS_WIN)
		struct HardwareAdapter
		{
			int index = -1;
			QString name;
		};

		HardwareAdapter findHardwareDmlAdapter()
		{
			QLibrary dxgi(QStringLiteral("dxgi"));
			if (!dxgi.load()) {
				return {};
			}
			using CreateFactoryFn = HRESULT(WINAPI *)(REFIID, void **);
			const auto createFactory = reinterpret_cast<CreateFactoryFn>(dxgi.resolve("CreateDXGIFactory1"));
			if (!createFactory) {
				return {};
			}
			IDXGIFactory1 *factory = nullptr;
			if (FAILED(createFactory(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))) || !factory) {
				return {};
			}
			auto releaseFactory = qScopeGuard([&] { factory->Release(); });
			HardwareAdapter best;
			SIZE_T bestVram = 0;
			IDXGIAdapter1 *adapter = nullptr;
			for (UINT index = 0; factory->EnumAdapters1(index, &adapter) != DXGI_ERROR_NOT_FOUND; ++index) {
				auto releaseAdapter = qScopeGuard([&] {
				if (adapter) {
					adapter->Release();
					adapter = nullptr;
				}
			});
				DXGI_ADAPTER_DESC1 desc {};
				if (FAILED(adapter->GetDesc1(&desc))) {
					continue;
				}
				if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
					continue;
				}
				if (best.index < 0 || desc.DedicatedVideoMemory > bestVram) {
					best.index = int(index);
					best.name = QString::fromWCharArray(desc.Description).trimmed();
					bestVram = desc.DedicatedVideoMemory;
				}
			}
			return best;
		}
	#endif

	bool isValidDimensions(const QSize &dimensions)
	{
		return dimensions.isValid() && dimensions.width() > 0 && dimensions.height() > 0
			&& dimensions.width() <= 8192 && dimensions.height() <= 8192
			&& qint64(dimensions.width()) * dimensions.height() <= 16 * 1024 * 1024;
	}

	QImage decodeThumbnail(const QByteArray &thumbnail, QString *error)
	{
		if (thumbnail.isEmpty() || thumbnail.size() > 16 * 1024 * 1024) {
			fail(error, QStringLiteral("The cached preview is missing or too large for local AI."));
			return {};
		}
		QBuffer buffer;
		buffer.setData(thumbnail);
		buffer.open(QIODevice::ReadOnly);
		QImageReader reader(&buffer);
		const QSize dimensions = reader.size();
		if (!isValidDimensions(dimensions)) {
			fail(error, QStringLiteral("The cached preview has invalid or oversized dimensions."));
			return {};
		}
		QImage image = reader.read();
		if (image.isNull() || image.size() != dimensions) {
			fail(error, QStringLiteral("The cached preview could not be decoded: %1").arg(reader.errorString()));
			return {};
		}
		return image;
	}
}

struct LibraryImageEncoder::Impl
{
	QLibrary runtime;
	const OrtApi *api = nullptr;
	OrtEnv *environment = nullptr;
	OrtSession *session = nullptr;
	OrtMemoryInfo *memory = nullptr;
	QByteArray inputName;
	QByteArray outputName;
	bool dynamicBatch = true;
	QString provider;
	QString providerDetail;

	explicit Impl(const QString &directory)
	{
		#if defined(Q_OS_WIN)
			const QString name = QStringLiteral("onnxruntime.dll");
		#elif defined(Q_OS_MACOS)
			const QString name = QStringLiteral("libonnxruntime.dylib");
		#else
			const QString name = QStringLiteral("libonnxruntime.so");
		#endif
		runtime.setFileName(QDir(directory.isEmpty() ? QCoreApplication::applicationDirPath() : directory).absoluteFilePath(name));
		runtime.setLoadHints(QLibrary::ResolveAllSymbolsHint);
	}

	~Impl()
	{
		close();
	}

	void close()
	{
		if (api) {
			if (session) {
				api->ReleaseSession(session);
			}
			if (memory) {
				api->ReleaseMemoryInfo(memory);
			}
			if (environment) {
				api->ReleaseEnv(environment);
			}
		}
		session = nullptr;
		memory = nullptr;
		environment = nullptr;
		inputName.clear();
		outputName.clear();
		dynamicBatch = true;
		provider.clear();
		providerDetail.clear();
	}

	bool check(OrtStatus *status, QString *error) const
	{
		if (!status) {
			return true;
		}
		fail(error, QString::fromUtf8(api->GetErrorMessage(status)));
		api->ReleaseStatus(status);
		return false;
	}

	bool validateInput(QString *error)
	{
		OrtAllocator *allocator = nullptr;
		OrtTypeInfo *type = nullptr;
		char *name = nullptr;
		auto cleanup = qScopeGuard([&] {
			if (name && allocator) {
				allocator->Free(allocator, name);
			}
			if (type) {
				api->ReleaseTypeInfo(type);
			}
		});
		size_t count = 0;
		if (!check(api->SessionGetInputCount(session, &count), error)
			|| !check(api->GetAllocatorWithDefaultOptions(&allocator), error)) {
			return false;
		}
		if (count != 1) {
			fail(error, QStringLiteral("The local AI model has an unexpected input tensor count."));
			return false;
		}
		if (!check(api->SessionGetInputName(session, 0, allocator, &name), error)
			|| !check(api->SessionGetInputTypeInfo(session, 0, &type), error)) {
			return false;
		}
		const OrtTensorTypeAndShapeInfo *tensor = nullptr;
		ONNXTensorElementDataType elementType;
		size_t dimensions = 0;
		if (!check(api->CastTypeInfoToTensorInfo(type, &tensor), error) || !tensor
			|| !check(api->GetTensorElementType(tensor, &elementType), error)
			|| !check(api->GetDimensionsCount(tensor, &dimensions), error)) {
			if (!tensor) {
				fail(error, QStringLiteral("The local AI model input tensor type is invalid."));
			}
			return false;
		}
		const QByteArray input(name);
		if (input != "pixel_values" || elementType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || dimensions != 4) {
			fail(error, QStringLiteral("The local AI model has an unexpected input tensor name, type or shape."));
			return false;
		}
		std::array<int64_t, 4> shape{};
		if (!check(api->GetDimensions(tensor, shape.data(), dimensions), error)) {
			return false;
		}
		const std::array<int64_t, 4> expected {1, 3, ImageSize, ImageSize};
		for (size_t index = 0; index < dimensions; ++index) {
			if (shape[index] != -1 && shape[index] != expected[index]) {
				fail(error, QStringLiteral("The local AI model has an incompatible input tensor dimension."));
				return false;
			}
		}
		inputName = input;
		dynamicBatch = (shape[0] == -1);
		return true;
	}

	bool validateOutput(QString *error)
	{
		OrtAllocator *allocator = nullptr;
		size_t count = 0;
		if (!check(api->SessionGetOutputCount(session, &count), error)
			|| !check(api->GetAllocatorWithDefaultOptions(&allocator), error)) {
			return false;
		}
		if (count < 1) {
			fail(error, QStringLiteral("The local AI model has no output tensors."));
			return false;
		}

		// SigLIP 2 exports (last_hidden_state, pooler_output); prefer pooler_output or image_embeds of rank 2 [batch, 768].
		QByteArray chosenName;
		bool chosenDynamic = false;
		for (size_t i = 0; i < count; ++i) {
			OrtTypeInfo *type = nullptr;
			char *name = nullptr;
			auto cleanup = qScopeGuard([&] {
				if (name && allocator) {
					allocator->Free(allocator, name);
				}
				if (type) {
					api->ReleaseTypeInfo(type);
				}
			});
			if (!check(api->SessionGetOutputName(session, i, allocator, &name), error)
				|| !check(api->SessionGetOutputTypeInfo(session, i, &type), error)) {
				return false;
			}
			const OrtTensorTypeAndShapeInfo *tensor = nullptr;
			ONNXTensorElementDataType elementType;
			size_t dimensions = 0;
			if (!check(api->CastTypeInfoToTensorInfo(type, &tensor), error) || !tensor
				|| !check(api->GetTensorElementType(tensor, &elementType), error)
				|| !check(api->GetDimensionsCount(tensor, &dimensions), error)) {
				continue;
			}
			if (elementType != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || dimensions != 2) {
				continue;
			}
			std::array<int64_t, 2> shape{};
			if (!check(api->GetDimensions(tensor, shape.data(), 2), error)) {
				return false;
			}
			if (shape[1] != -1 && shape[1] != EmbeddingSize) {
				continue;
			}
			const QByteArray candidate(name);
			const bool isPreferred = (candidate == "pooler_output" || candidate == "image_embeds");
			if (isPreferred || chosenName.isEmpty()) {
				chosenName = candidate;
				chosenDynamic = (shape[0] == -1);
				if (isPreferred) {
					break;
				}
			}
		}
		if (chosenName.isEmpty()) {
			fail(error, QStringLiteral("The local AI model does not expose a compatible %1-dim float embedding output.").arg(EmbeddingSize));
			return false;
		}
		outputName = chosenName;
		dynamicBatch = dynamicBatch && chosenDynamic;
		return true;
	}

	bool createSessionWithOptions(const QByteArray &bytes, bool tryDirectMl, QString *error)
	{
		OrtSessionOptions *options = nullptr;
		auto cleanup = qScopeGuard([&] {
			if (options) {
				api->ReleaseSessionOptions(options);
			}
		});
		if (!check(api->CreateSessionOptions(&options), error)
			|| !check(api->SetSessionExecutionMode(options, ORT_SEQUENTIAL), error)) {
			return false;
		}

		if (tryDirectMl) {
			#if defined(Q_OS_WIN)
				const QString pref = qEnvironmentVariable("GRABBER_AI_DEVICE").trimmed().toLower();
				HardwareAdapter adapter;
				if (pref == QLatin1String("dml")) {
					adapter = findHardwareDmlAdapter();
					if (adapter.index < 0) {
						adapter = {0, QStringLiteral("Default DirectML device")};
					}
				} else if (pref.isEmpty() || pref == QLatin1String("auto")) {
					adapter = findHardwareDmlAdapter();
				}
				if (adapter.index >= 0) {
					using AppendDmlFn = OrtStatus * (ORT_API_CALL *)(OrtSessionOptions *, int);
					const auto appendDml = reinterpret_cast<AppendDmlFn>(runtime.resolve("OrtSessionOptionsAppendExecutionProvider_DML"));
					if (appendDml != nullptr) {
						QString dmlError;
						if (check(api->DisableMemPattern(options), &dmlError)
							&& check(appendDml(options, adapter.index), &dmlError)
							&& check(api->CreateSessionFromArray(environment, bytes.constData(), size_t(bytes.size()), options, &session), &dmlError)) {
							provider = QStringLiteral("DirectML");
							providerDetail = adapter.name.isEmpty() ? QStringLiteral("DirectML GPU") : QStringLiteral("DirectML (%1)").arg(adapter.name);
							return true;
						}
						if (session) {
							api->ReleaseSession(session);
							session = nullptr;
						}
						log(QStringLiteral("DirectML GPU initialization fell back to CPU: %1").arg(dmlError), Logger::Warning);
						api->ReleaseSessionOptions(options);
						options = nullptr;
						if (!check(api->CreateSessionOptions(&options), error)
							|| !check(api->SetSessionExecutionMode(options, ORT_SEQUENTIAL), error)) {
							return false;
						}
					}
				}
			#endif
		}

		if (!check(api->SetIntraOpNumThreads(options, std::clamp(QThread::idealThreadCount(), 1, 8)), error)
			|| !check(api->SetInterOpNumThreads(options, 1), error)
			|| !check(api->CreateSessionFromArray(environment, bytes.constData(), size_t(bytes.size()), options, &session), error)) {
			return false;
		}
		provider = QStringLiteral("CPU");
		providerDetail = QStringLiteral("CPU (%1 threads)").arg(std::clamp(QThread::idealThreadCount(), 1, 8));
		return true;
	}

	QList<QVector<float>> runBatchRaw(const float *data, int batchSize, QString *error)
	{
		OrtValue *input = nullptr;
		OrtValue *output = nullptr;
		OrtTensorTypeAndShapeInfo *tensor = nullptr;
		auto cleanup = qScopeGuard([&] {
			if (tensor) {
				api->ReleaseTensorTypeAndShapeInfo(tensor);
			}
			if (output) {
				api->ReleaseValue(output);
			}
			if (input) {
				api->ReleaseValue(input);
			}
		});
		const int64_t inputShape[] = {batchSize, 3, ImageSize, ImageSize};
		const char *inputNames[] = {inputName.constData()};
		const char *outputNames[] = {outputName.constData()};
		const size_t elementCount = size_t(batchSize) * 3 * ImageSize * ImageSize;
		if (!check(api->CreateTensorWithDataAsOrtValue(memory, const_cast<float *>(data), elementCount * sizeof(float), inputShape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input), error)
			|| !check(api->Run(session, nullptr, inputNames, &input, 1, outputNames, 1, &output), error)
			|| !check(api->GetTensorTypeAndShape(output, &tensor), error)) {
			return {};
		}
		size_t rank = 0;
		size_t elements = 0;
		ONNXTensorElementDataType type;
		if (!check(api->GetDimensionsCount(tensor, &rank), error)
			|| !check(api->GetTensorElementType(tensor, &type), error)
			|| !check(api->GetTensorShapeElementCount(tensor, &elements), error)) {
			return {};
		}
		std::array<int64_t, 2> outputShape{};
		if (rank != 2 || type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || elements != size_t(batchSize) * EmbeddingSize) {
			fail(error, QStringLiteral("The local AI runtime returned an invalid embedding tensor."));
			return {};
		}
		if (!check(api->GetDimensions(tensor, outputShape.data(), outputShape.size()), error)) {
			return {};
		}
		void *raw = nullptr;
		if (outputShape[0] != batchSize || outputShape[1] != EmbeddingSize || !check(api->GetTensorMutableData(output, &raw), error) || !raw) {
			fail(error, QStringLiteral("The local AI runtime returned an invalid embedding shape."));
			return {};
		}
		const auto floats = static_cast<const float *>(raw);
		QList<QVector<float>> batchResult;
		batchResult.reserve(batchSize);
		for (int item = 0; item < batchSize; ++item) {
			const float *row = floats + size_t(item) * EmbeddingSize;
			double squaredNorm = 0.0;
			bool finite = true;
			for (int i = 0; i < EmbeddingSize; ++i) {
				if (!std::isfinite(row[i])) {
					finite = false;
					break;
				}
				squaredNorm += double(row[i]) * row[i];
			}
			if (!finite || !std::isfinite(squaredNorm) || squaredNorm <= 1e-20) {
				fail(error, QStringLiteral("The local AI runtime returned a non-finite or empty embedding."));
				batchResult.append(QVector<float>{});
				continue;
			}
			const double norm = std::sqrt(squaredNorm);
			QVector<float> vector(EmbeddingSize);
			for (int i = 0; i < EmbeddingSize; ++i) {
				vector[i] = float(row[i] / norm);
			}
			batchResult.append(std::move(vector));
		}
		return batchResult;
	}
};

int LibraryImageEncoder::embeddingSize()
{
	return EmbeddingSize;
}

QString LibraryImageEncoder::modelId()
{
	return QStringLiteral("siglip2-base-patch16-224-uint8-v1");
}

QString LibraryImageEncoder::modelUrl()
{
	return QStringLiteral("https://huggingface.co/onnx-community/siglip2-base-patch16-224-ONNX/resolve/dedd1e35000301332db9d8d769b3c0f9d5af72ad/onnx/vision_model_uint8.onnx");
}

QString LibraryImageEncoder::modelSha256()
{
	return QStringLiteral("5f2b401c1a4fc095702a5d45348e17ad46c4f87064085365b43c6e8eaa5c0070");
}

qint64 LibraryImageEncoder::modelSize()
{
	return 94553333;
}

QString LibraryImageEncoder::modelPath(const QString &profileDirectory)
{
	return QDir(profileDirectory).absoluteFilePath(QStringLiteral("models/siglip2-base-patch16-224-uint8.onnx"));
}

LibraryImageEncoder::LibraryImageEncoder(const QString &runtimeDirectory)
	: m_impl(std::make_unique<Impl>(runtimeDirectory))
{}

LibraryImageEncoder::~LibraryImageEncoder() = default;

bool LibraryImageEncoder::open(const QString &path, QString *error)
{
	return openVerified(path, modelSize(), modelSha256(), error);
}

bool LibraryImageEncoder::openVerified(const QString &path, qint64 expectedSize, const QString &expectedSha256, QString *error)
{
	if (error) {
		error->clear();
	}
	m_impl->close();
	if (!QFileInfo(m_impl->runtime.fileName()).isFile()) {
		fail(error, QStringLiteral("The local AI runtime is missing from the application folder."));
		return false;
	}
	QFile model(path);
	if (!model.open(QIODevice::ReadOnly)) {
		fail(error, QStringLiteral("The local AI model could not be opened: %1").arg(model.errorString()));
		return false;
	}
	if (model.size() != expectedSize) {
		fail(error, QStringLiteral("The local AI model has an incorrect file size. Download it again."));
		return false;
	}
	// Read a bounded snapshot; the session consumes verified bytes rather than a replaceable path.
	const QByteArray bytes = model.read(expectedSize + 1);
	if (bytes.size() != expectedSize) {
		fail(error, QStringLiteral("The local AI model changed size or could not be read completely."));
		return false;
	}
	if (QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()) != expectedSha256) {
		fail(error, QStringLiteral("The local AI model checksum does not match. Download it again."));
		return false;
	}
	if (!m_impl->runtime.load()) {
		fail(error, QStringLiteral("The local AI runtime could not be loaded: %1").arg(m_impl->runtime.errorString()));
		return false;
	}
	using GetApiBase = const OrtApiBase * (ORT_API_CALL *)();
	const auto getApiBase = reinterpret_cast<GetApiBase>(m_impl->runtime.resolve("OrtGetApiBase"));
	const OrtApiBase *base = getApiBase ? getApiBase() : nullptr;
	if (base != nullptr) {
		m_impl->api = base->GetApi(24);
		if (m_impl->api == nullptr) {
			m_impl->api = base->GetApi(17);
		}
	}
	if (!m_impl->api) {
		fail(error, QStringLiteral("The local AI runtime does not support ONNX Runtime API 17+."));
		return false;
	}
	const auto api = m_impl->api;
	auto failedOpen = qScopeGuard([&] { m_impl->close(); });
	if (!m_impl->check(api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "GrabberLocalAI", &m_impl->environment), error)
		|| !m_impl->check(api->DisableTelemetryEvents(m_impl->environment), error)
		|| !m_impl->createSessionWithOptions(bytes, true, error)
		|| !m_impl->validateInput(error) || !m_impl->validateOutput(error)
		|| !m_impl->check(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &m_impl->memory), error)) {
		return false;
	}
	failedOpen.dismiss();
	log(QStringLiteral("Local AI encoder initialized (%1)").arg(m_impl->providerDetail), Logger::Info);
	return true;
}

QString LibraryImageEncoder::executionProvider() const
{
	return m_impl->provider;
}

QString LibraryImageEncoder::executionProviderDetail() const
{
	return m_impl->providerDetail;
}

QVector<float> LibraryImageEncoder::preprocess(const QImage &input, QString *error)
{
	if (error) {
		error->clear();
	}
	if (input.isNull() || !isValidDimensions(input.size())) {
		fail(error, QStringLiteral("The preview is invalid or has oversized dimensions."));
		return {};
	}
	// Straight RGB888 retains RGB channels for transparent pixels (matching PIL convert('RGB')) prior to scaling.
	QImage image = input.convertToFormat(QImage::Format_RGB888);
	if (image.isNull()) {
		fail(error, QStringLiteral("The cached preview could not be converted to RGB."));
		return {};
	}
	if (image.width() != ImageSize || image.height() != ImageSize) {
		image = image.scaled(ImageSize, ImageSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		if (image.format() != QImage::Format_RGB888) {
			image = image.convertToFormat(QImage::Format_RGB888);
		}
	}
	if (image.isNull() || image.width() != ImageSize || image.height() != ImageSize) {
		fail(error, QStringLiteral("The cached preview could not be resized for local AI."));
		return {};
	}
	constexpr int planeSize = ImageSize * ImageSize;
	QVector<float> values(planeSize * 3);
	float *rPlane = values.data();
	float *gPlane = rPlane + planeSize;
	float *bPlane = gPlane + planeSize;
	for (int row = 0; row < ImageSize; ++row) {
		const uchar *src = image.constScanLine(row);
		const int rowOffset = row * ImageSize;
		for (int col = 0; col < ImageSize; ++col) {
			const int px = col * 3;
			rPlane[rowOffset + col] = (float(src[px] * (1.0 / 255.0)) - Mean[0]) / Deviation[0];
			gPlane[rowOffset + col] = (float(src[px + 1] * (1.0 / 255.0)) - Mean[1]) / Deviation[1];
			bPlane[rowOffset + col] = (float(src[px + 2] * (1.0 / 255.0)) - Mean[2]) / Deviation[2];
		}
	}
	return values;
}

QVector<float> LibraryImageEncoder::preprocess(const QByteArray &thumbnail, QString *error)
{
	const QImage image = decodeThumbnail(thumbnail, error);
	return image.isNull() ? QVector<float>{} : preprocess(image, error);
}

QVector<float> LibraryImageEncoder::encode(const QImage &image, QString *error)
{
	const auto batch = encodeBatch({image}, error);
	return batch.isEmpty() ? QVector<float>{} : batch.first();
}

QVector<float> LibraryImageEncoder::encode(const QByteArray &thumbnail, QString *error)
{
	if (error) {
		error->clear();
	}
	if (!m_impl->session) {
		fail(error, QStringLiteral("The local AI model is not open."));
		return {};
	}
	const QImage image = decodeThumbnail(thumbnail, error);
	if (image.isNull()) {
		return {};
	}
	return encode(image, error);
}

QList<QVector<float>> LibraryImageEncoder::encodeBatch(const QList<QImage> &images, QString *error)
{
	if (error) {
		error->clear();
	}
	QList<QVector<float>> results(images.size());
	if (!m_impl->session) {
		fail(error, QStringLiteral("The local AI model is not open."));
		return results;
	}
	if (images.isEmpty()) {
		return results;
	}

	constexpr int sampleSize = 3 * ImageSize * ImageSize;
	QList<int> validIndices;
	QVector<float> packed;
	validIndices.reserve(images.size());
	packed.reserve(images.size() * sampleSize);

	QString firstError;
	for (int i = 0; i < images.size(); ++i) {
		QString itemError;
		const auto pixels = preprocess(images[i], &itemError);
		if (pixels.size() == sampleSize) {
			validIndices.append(i);
			packed.append(pixels);
		} else if (firstError.isEmpty() && !itemError.isEmpty()) {
			firstError = itemError;
		}
	}
	if (validIndices.isEmpty()) {
		fail(error, firstError);
		return results;
	}

	const int count = int(validIndices.size());
	if (!m_impl->dynamicBatch && count > 1) {
		for (int i = 0; i < count; ++i) {
			QString itemError;
			const auto single = m_impl->runBatchRaw(packed.constData() + qsizetype(i) * sampleSize, 1, &itemError);
			if (!single.isEmpty() && !single.first().isEmpty()) {
				results[validIndices[i]] = single.first();
			} else if (firstError.isEmpty()) {
				firstError = itemError;
			}
		}
		if (!firstError.isEmpty()) {
			fail(error, firstError);
		}
		return results;
	}

	QString batchError;
	const auto batchVectors = m_impl->runBatchRaw(packed.constData(), count, &batchError);
	if (batchVectors.size() == count) {
		for (int i = 0; i < count; ++i) {
			results[validIndices[i]] = batchVectors[i];
		}
	} else if (count > 1) {
		// Fallback to single-image inference if a batch run failed on an execution provider.
		for (int i = 0; i < count; ++i) {
			QString itemError;
			const auto single = m_impl->runBatchRaw(packed.constData() + qsizetype(i) * sampleSize, 1, &itemError);
			if (!single.isEmpty() && !single.first().isEmpty()) {
				results[validIndices[i]] = single.first();
			} else if (firstError.isEmpty()) {
				firstError = itemError;
			}
		}
		batchError = firstError;
	}
	if (!batchError.isEmpty()) {
		fail(error, batchError);
	}
	return results;
}

QList<QVector<float>> LibraryImageEncoder::encodeBatch(const QList<QByteArray> &thumbnails, QString *error)
{
	if (error) {
		error->clear();
	}
	if (!m_impl->session) {
		fail(error, QStringLiteral("The local AI model is not open."));
		return QList<QVector<float>>(thumbnails.size());
	}
	QList<QImage> decoded;
	decoded.reserve(thumbnails.size());
	QString firstError;
	for (const QByteArray &bytes : thumbnails) {
		QString itemError;
		decoded.append(decodeThumbnail(bytes, &itemError));
		if (firstError.isEmpty() && !itemError.isEmpty()) {
			firstError = itemError;
		}
	}
	QString batchError;
	auto result = encodeBatch(decoded, &batchError);
	if (!firstError.isEmpty() && batchError.isEmpty()) {
		fail(error, firstError);
	} else if (!batchError.isEmpty()) {
		fail(error, batchError);
	}
	return result;
}
