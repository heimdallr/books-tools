#include <filesystem>
#include <ranges>
#include <regex>
#include <set>

#include <QBuffer>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <plog/Appenders/ConsoleAppender.h>

#include "fnd/ScopedCall.h"
#include "fnd/StrUtil.h"
#include "fnd/try.h"

#include "database/interface/IDatabase.h"
#include "database/interface/IQuery.h"
#include "database/interface/ITransaction.h"

#include "database/factory/Factory.h"
#include "lib/UniqueFile.h"
#include "lib/archive.h"
#include "lib/book.h"
#include "lib/dump/Factory.h"
#include "lib/dump/IDump.h"
#include "lib/util.h"
#include "logging/LogAppender.h"
#include "logging/init.h"
#include "platform/StrUtil.h"
#include "util/GenresLocalization.h"
#include "util/LogConsoleFormatter.h"
#include "util/executor/ThreadPool.h"
#include "util/language.h"
#include "util/progress.h"
#include "util/xml/Initializer.h"
#include "util/xml/XmlWriter.h"

#include "Constant.h"
#include "log.h"
#include "zip.h"

#include "config/version.h"

using namespace HomeCompa::FliLib;
using namespace HomeCompa;

namespace {

constexpr auto ARCHIVE_WILDCARD_OPTION_NAME = "archives";
constexpr auto COLLECTION_INFO_TEMPLATE     = "collection-info-template";
constexpr auto DUMP                         = "dump";
constexpr auto OUTPUT                       = "output";
constexpr auto FOLDER                       = "folder";
constexpr auto PATH                         = "path";
constexpr auto MAX_SERIES                   = "max-series-per-book";
constexpr auto LIBRARY                      = "library";
constexpr auto INPX_ONLY                    = "inpx-only";
constexpr auto SKIP_CONTENTS                = "skip-contents";
constexpr auto SKIP_REVIEWS                 = "skip-reviews";
constexpr auto SKIP_COMPILATIONS            = "skip-compilations";
constexpr auto SKIP_ANNOTATIONS             = "skip-annotations";
constexpr auto SKIP_MERGE                   = "skip-merge";
constexpr auto DELETED                      = "deleted";
constexpr auto DATABASE                     = "database";
constexpr auto OUTPUT_INPX                  = "output-inpx";
constexpr auto COLLECTION_INFO_DATE_FORMAT  = "collection-info-date-format";

constexpr auto APP_ID = "fliparser";

constexpr auto JSON_FORMAT =
#ifndef NDEBUG
	QJsonDocument::Indented
#else
	QJsonDocument::Compact
#endif
	;

const auto DASH = QString(" %1 ").arg(QChar { 0x2013 });

using BookItem    = std::pair<QString, QString>;
using Replacement = std::unordered_map<BookItem, BookItem, Util::PairHash<QString, QString>>;

struct Settings
{
	std::filesystem::path                  outputFolder;
	std::filesystem::path                  collectionInfoTemplateFile;
	std::filesystem::path                  inpxPath;
	QString                                collectionInfoDateFormat { "yyyy-MM-dd" };
	QString                                sourceLib;
	ptrdiff_t                              maxSeriesPerBook { std::numeric_limits<ptrdiff_t>::max() };
	bool                                   isDeleted { false };
	std::unique_ptr<DB::IDatabaseWritable> database;
};

class IAnnotationCollector // NOLINT(cppcoreguidelines-special-member-functions)
{
public:
	virtual ~IAnnotationCollector()                                                         = default;
	virtual void StartFolder()                                                              = 0;
	virtual void Add(const QString& folder, const QString& file, const QString& annotation) = 0;
};

class AnnotationCollector final : public IAnnotationCollector
{
	NON_COPY_MOVABLE(AnnotationCollector)

	class Data
	{
		NON_COPY_MOVABLE(Data)

	public:
		Data(IZipFileController& zipFiles, QString folder)
			: m_zipFiles { zipFiles }
			, m_folder { std::move(folder) }
		{
			(*m_folderGuard)->WriteAttribute(u"name", m_folder);
		}

		~Data()
		{
			m_folderGuard.reset();
			m_writer.reset();
			m_stream.reset();
			if (m_found)
				m_zipFiles.AddFile(std::move(m_folder), m_data);
		}

		void Add(const QString& file, const QString& annotation)
		{
			if (annotation.isEmpty())
				return;

			m_found = true;

			auto item = (*m_folderGuard)->Guard(u"file");
			item->WriteAttribute(u"name", file).WriteCharacters(annotation);
		}

	private:
		static std::unique_ptr<QIODevice> CreateStream(QByteArray& data)
		{
			auto stream = std::make_unique<QBuffer>(&data);
			stream->open(QIODevice::WriteOnly);
			return stream;
		}

	private:
		IZipFileController& m_zipFiles;
		QString             m_folder;

		QByteArray                                     m_data;
		std::unique_ptr<QIODevice>                     m_stream { CreateStream(m_data) };
		std::unique_ptr<Util::XmlWriter>               m_writer { std::make_unique<Util::XmlWriter>(*m_stream) };
		std::unique_ptr<Util::XmlWriter::XmlNodeGuard> m_folderGuard { std::make_unique<Util::XmlWriter::XmlNodeGuard>(m_writer->Guard(u"folder")) };

		bool m_found { false };
	};

public:
	static std::unique_ptr<IAnnotationCollector> Create(const std::filesystem::path& outputFolder)
	{
		return std::make_unique<AnnotationCollector>(outputFolder);
	}

	explicit AnnotationCollector(const std::filesystem::path& outputFolder)
		: m_outputFolder { outputFolder }
	{
	}

	~AnnotationCollector() override
	{
		PLOGI << "archive annotations";
		m_data.reset();

		const auto zipFileName = Platform::PathToString(m_outputFolder / Inpx::ANNOTATIONS);
		QFile::remove(zipFileName);
		Zip zip(zipFileName, ZipDetails::Format::SevenZip);
		zip.SetProperty(ZipDetails::PropertyId::SolidArchive, false);
		zip.SetProperty(Zip::PropertyId::CompressionMethod, QVariant::fromValue(Zip::CompressionMethod::Ppmd));
		zip.SetProperty(Zip::PropertyId::CompressionLevel, QVariant::fromValue(Zip::CompressionLevel::Normal));
		zip.Write(*m_zipFiles);
	}

private: // IAnnotationCollector
	void StartFolder() override
	{
		m_data.reset();
	}

	void Add(const QString& folder, const QString& file, const QString& annotation) override
	{
		if (annotation.isEmpty())
			return;

		if (!m_data)
			m_data = std::make_unique<Data>(*m_zipFiles, folder);

		m_data->Add(file, annotation);
	}

private:
	const std::filesystem::path&        m_outputFolder;
	std::shared_ptr<IZipFileController> m_zipFiles { Zip::CreateZipFileController() };
	std::unique_ptr<Data>               m_data;
};

void FixFolderSuffix(QString& folder)
{
	if (folder.endsWith(".7z", Qt::CaseInsensitive))
		return;

	const QFileInfo fileInfo(folder);
	folder = fileInfo.completeBaseName() + ".7z";
}

Book* GetBookCustom(QString folder, const QString& fileName, InpDataProvider& inpDataProvider, DB::IDatabase& db)
{
	FixFolderSuffix(folder);
	const auto query = db.CreateQuery(R"(select c.Author, c.Genre, c.Title, c.Series, f.SymbolCount, c.Updated, c.Lang, c.Keywords, c.PublishYear, f.Annotation
from FileCustom c
join File f on f.FileId = c.FileId and f.Name = ?
join Folder d on d.FolderId = f.FolderId and d.Name = ?)");
	query->Execute(fileName, folder);
	if (query->Eof())
		return nullptr;

	QFileInfo fileInfo(fileName);

	auto series = [&] {
		return query->IsNull(3) ? std::vector<Series> {}
		                        : query->Get<QString>(3).split('|', Qt::SkipEmptyParts) | std::views::transform([](const QString& item) {
									  return item.split('#', Qt::KeepEmptyParts);
								  }) | std::views::as_rvalue
		                              | std::views::transform([](QStringList&& item) {
											assert(item.size() == 2);
											return Series { .title = std::move(item.front()), .serNo = std::move(item.back()) };
										})
		                              | std::ranges::to<std::vector>();
	}();
	if (series.empty())
		series.emplace_back();

	return inpDataProvider.AddBook(
		std::make_unique<Book>(Book {
			.author     = query->Get<const char*>(0),
			.genre      = query->Get<const char*>(1),
			.title      = query->Get<const char*>(2),
			.series     = std::move(series),
			.file       = fileInfo.completeBaseName(),
			.size       = query->Get<const char*>(4),
			.libId      = fileInfo.completeBaseName(),
			.deleted    = true,
			.ext        = fileInfo.suffix(),
			.date       = query->Get<const char*>(5),
			.lang       = query->Get<const char*>(6),
			.keywords   = query->Get<const char*>(7),
			.year       = query->Get<const char*>(8),
			.annotation = query->Get<const char*>(9),
		})
	);
}

void WriteToDatabase(DB::IDatabaseWritable& db, QString folder, Book& book)
{
	FixFolderSuffix(folder);
	const auto tr = db.CreateTransaction();
	book.folder   = std::move(folder);
	WriteParsedBookToDatabase(*tr, book);
	tr->Commit();
}

void CreateInpx(const Settings& settings, const Archives& archives, InpDataProvider& inpDataProvider)
{
	const auto seriesUniquePredicate = [](const auto& item) {
		return item.title;
	};
	const auto seriesOrdNumPredicate = [](const auto& item) {
		return item.level;
	};

	auto      zipFileController = Zip::CreateZipFileController();
	QDateTime maxTime;

	size_t totalCounter = 0;

	for (const auto& [zipFileInfo, sourceLib] : archives | std::views::reverse | std::views::transform([](const auto& item) {
													return std::make_pair(QFileInfo(item.filePath), item.sourceLib);
												}))
	{
		QByteArray file;
		Zip        zip(zipFileInfo.filePath());
		const auto bookFiles = zip.GetFileNameList();
		const auto folder    = zipFileInfo.fileName();

		PLOGV << folder << ", files count: " << bookFiles.size();
		size_t counter = 0;

		for (auto bookFile : bookFiles)
		{
			auto* book = inpDataProvider.GetBook({ folder, bookFile });
			if (book)
			{
				inpDataProvider.AddBook(book);
			}
			else
			{
				if (bookFile.endsWith(".zip") && ((book = inpDataProvider.GetBook({ folder, bookFile.first(bookFile.length() - 4) }))))
				{
					book->file = bookFile.first(bookFile.length() - 4);
					book->ext  = "zip";
					inpDataProvider.AddBook(book);
				}
				else
				{
					if (settings.database)
						book = GetBookCustom(folder, bookFile, inpDataProvider, *settings.database);

					if (!book)
					{
						PLOGW << zipFileInfo.filePath() << "/" << bookFile << " need to parse ";
						const auto [parsedBook, ok] = ParseBook(bookFile, inpDataProvider, folder, zip, zipFileInfo.birthTime(), settings.isDeleted);
						if (!((book = parsedBook)))
						{
							assert(false && "bad logic");
							PLOGW << zipFileInfo.filePath() << "/" << bookFile << " something went wrong";
							continue;
						}

						if (ok && settings.database)
							WriteToDatabase(*settings.database, folder, *book);
					}
				}
			}

			maxTime         = std::max(maxTime, zip.GetFileTime(bookFile));
			book->insNo     = zip.GetFileIndex(bookFile);
			book->sourceLib = sourceLib;
			book->folder    = folder;

			for (const auto& [from, to] : Inpx::PATH_FIX)
				bookFile.replace(from, to);

			const QFileInfo bookFileInfo(bookFile);

			book->ext = bookFileInfo.suffix();
			if (const auto dir = bookFileInfo.dir(); dir.dirName() == '.')
				book->file = bookFileInfo.completeBaseName();
			else
				book->file = dir.filePath(bookFileInfo.completeBaseName());

			const auto dashIt = [](QString& title) {
				std::ranges::transform(title, title.begin(), [](const QChar ch) {
					return ch >= QChar { 0x2010 } && ch <= QChar { 0x2015 } ? QChar { '-' } : ch == QChar { 0x0451 } ? QChar { 0x0435 } : ch;
				});
				title.replace(" - ", DASH);
				title.replace(" -- ", DASH);
			};

			dashIt(book->author);

			auto& series = book->series; //-V826
			std::ranges::for_each(series, dashIt, &Series::title);

			std::ranges::sort(series, std::greater {}, seriesUniquePredicate);
			if (const auto [begin, end] = std::ranges::unique(series, {}, seriesUniquePredicate); begin != end)
				series.erase(begin, end);
			if (series.size() > 1 && series.back().title.isEmpty())
				series.pop_back();
			std::ranges::sort(series, {}, seriesOrdNumPredicate);

			if (settings.maxSeriesPerBook > 0)
			{
				book->series.erase(std::next(book->series.begin(), std::min(settings.maxSeriesPerBook, std::ssize(book->series))), book->series.end());
			}
			else
			{
				book->series.clear();
				book->series.emplace_back();
			}

			inpDataProvider.AddLibToBook(book);

			file << *book;
			++counter;
		}

		if (static_cast<qsizetype>(counter) == bookFiles.size())
			PLOGV << folder << ", books added: " << counter;
		else
			PLOGW << folder << ", not all books added: " << counter << " out of " << bookFiles.size();

		if (!file.isEmpty())
			zipFileController->AddFile(zipFileInfo.completeBaseName() + ".inp", file, QDateTime::currentDateTime());

		totalCounter += counter;
	}

	PLOGV << "books added total: " << totalCounter;

	const auto collectionInfo = [&]() -> QString {
		if (!QFile::exists(settings.collectionInfoTemplateFile))
			return {};

		QFile file(settings.collectionInfoTemplateFile);
		if (!file.open(QIODevice::ReadOnly))
			return {};

		auto str = QString::fromUtf8(file.readAll());
		if (str.contains("%1"))
			str = str.arg(maxTime.toString(settings.collectionInfoDateFormat));
		if (str.contains("%2"))
			str = str.arg(maxTime.toString("yyyyMMdd"));
		if (str.contains("%3"))
			str = str.arg(totalCounter);

		return str;
	}();

	zipFileController->AddFile(Inpx::STRUCTURE_INFO, Inpx::INP_FIELDS_DESCRIPTION, QDateTime::currentDateTime());
	zipFileController->AddFile(Inpx::VERSION_INFO, maxTime.toString("yyyyMMdd").toUtf8(), QDateTime::currentDateTime());
	if (!collectionInfo.isEmpty())
		zipFileController->AddFile(Inpx::COLLECTION_INFO, collectionInfo.toUtf8(), QDateTime::currentDateTime());

	{
		Zip inpx(Platform::PathToString(settings.inpxPath), ZipDetails::Format::Zip);
		inpx.Write(*zipFileController);
	}
}

QByteArray CreateReviewAdditional(const InpDataProvider& inpDataProvider)
{
	QJsonArray jsonArray;
	for (const auto& book : inpDataProvider.Books() | std::views::filter([&](const Book* item) {
								return item->rate > std::numeric_limits<double>::epsilon();
							}))
	{
		jsonArray.append(
			QJsonObject {
				{ Inpx::FOLDER,                 book->folder },
				{   Inpx::FILE, book->file + '.' + book->ext },
				{    Inpx::SUM,                   book->rate },
				{  Inpx::COUNT,              book->rateCount },
		}
		);
	}

	if (jsonArray.isEmpty())
		return {};

	return QJsonDocument(jsonArray).toJson(JSON_FORMAT);
}

std::vector<std::tuple<QString, QByteArray>> CreateReviewData(const std::filesystem::path& outputFolder, const InpDataProvider& inpDataProvider, const Replacement& replacement)
{
	Util::ThreadPool threadPool;

	const auto reviewsFolder = outputFolder / Inpx::REVIEWS_FOLDER;
	QDir(reviewsFolder).mkpath(".");

	std::mutex                                   archivesGuard;
	std::vector<std::tuple<QString, QByteArray>> archives;

	threadPool.enqueue([&](auto, const auto&) {
		auto             archiveName = Platform::PathToString(reviewsFolder / Inpx::REVIEWS_ADDITIONAL_ARCHIVE_NAME);
		const ScopedCall logGuard(
			[&] {
				PLOGI << archiveName << " started";
			},
			[=] {
				PLOGI << archiveName << " finished";
			}
		);

		auto additional = CreateReviewAdditional(inpDataProvider);
		if (additional.isEmpty())
			return;

		QByteArray zipBytes;
		{
			QBuffer          buffer(&zipBytes);
			const ScopedCall bufferGuard(
				[&] {
					buffer.open(QIODevice::WriteOnly);
				},
				[&] {
					buffer.close();
				}
			);
			Zip  zip(buffer, Zip::Format::Zip);
			auto zipFiles = Zip::CreateZipFileController();
			zipFiles->AddFile(Inpx::REVIEWS_ADDITIONAL_BOOKS_FILE_NAME, additional);
			zip.Write(*zipFiles);
		}

		std::lock_guard lock(archivesGuard);
		archives.emplace_back(std::move(archiveName), std::move(zipBytes));
	});

	using Data = std::vector<std::tuple<QString, QString, QString, QString, QString>>;

	const auto write = [&](const int year, const int month, Data data) {
		auto archiveName = Platform::PathToString(reviewsFolder / std::format("{:04}{:02}", year, month)) + ".7z";

		threadPool.enqueue([&archivesGuard, &archives, archiveName = std::move(archiveName), data = std::move(data)](auto, const auto&) mutable {
			size_t           counter = 0;
			const ScopedCall logGuard(
				[&] {
					PLOGI << archiveName << " started, books: " << data.size();
				},
				[archiveName, &counter] {
					PLOGI << archiveName << " finished, records: " << counter;
				}
			);

			std::map<std::pair<QString, QString>, std::map<std::pair<QString, QString>, QString>> sorted;
			for (auto&& [folder, file, name, time, text] : data)
				sorted[std::make_pair(std::move(folder), std::move(file))].try_emplace(std::make_pair(std::move(time), std::move(name)), std::move(text));

			auto zipFiles = Zip::CreateZipFileController();
			std::ranges::for_each(sorted, [&](auto& value) {
				QJsonArray array;
				for (auto& [id, text] : value.second)
				{
					text.prepend(' ');
					text.append(' ');
					array.append(
						QJsonObject {
							{ Inpx::NAME,         id.second.simplified() },
							{ Inpx::TIME,                       id.first },
							{ Inpx::TEXT, ReplaceTags(text).simplified() },
					}
					);
					++counter;
				}
				zipFiles->AddFile(QString("%1#%2").arg(value.first.first, value.first.second), QJsonDocument(array).toJson(JSON_FORMAT));
			});

			QByteArray zipBytes;
			{
				QBuffer          buffer(&zipBytes);
				const ScopedCall bufferGuard(
					[&] {
						buffer.open(QIODevice::WriteOnly);
					},
					[&] {
						buffer.close();
					}
				);
				Zip zip(buffer, Zip::Format::SevenZip);
				zip.SetProperty(ZipDetails::PropertyId::SolidArchive, false);
				zip.SetProperty(Zip::PropertyId::CompressionMethod, QVariant::fromValue(Zip::CompressionMethod::Ppmd));
				zip.Write(*zipFiles);
			}

			std::lock_guard lock(archivesGuard);
			archives.emplace_back(std::move(archiveName), std::move(zipBytes));
		});
	};

	PLOGI << "get review months";
	std::set<std::pair<int, int>> months;
	inpDataProvider.Enumerate([&](const QString&, const IDump& dump) {
		std::ranges::move(dump.GetReviewMonths(), std::inserter(months, months.end()));
		return false;
	});

	const auto inpxedBooks = inpDataProvider.Books() | std::ranges::to<std::unordered_set<const Book*>>();

	Util::Progress progress(static_cast<int64_t>(months.size()), "select reviews");
	for (const auto& [year, month] : months)
	{
		PLOGI << std::format("select reviews for {:04}-{:02}", year, month);
		Data data;

		inpDataProvider.Enumerate([&](const QString& sourceLib, const IDump& dump) {
			dump.Review(year, month, [&](const QString& libId, QString name, QString time, QString text) {
				auto*                       book = inpDataProvider.GetBook(sourceLib, libId);
				std::unordered_set<QString> uniqueBooks;
				while (book)
				{
					if (!uniqueBooks.emplace(book->GetUid()).second)
						throw std::runtime_error(std::format("cyclic replacement: {}/{}", book->folder, book->GetFileName()));

					if (const auto rIt = replacement.find({ book->folder, book->GetFileName() }); rIt != replacement.end())
					{
						if (const auto& [replacementFolder, replacementFile] = rIt->second; !((book = inpDataProvider.GetBook({ replacementFolder, replacementFile }))))
						{
							auto replacementLibId = replacementFile;
							if (const auto pos = replacementLibId.lastIndexOf('.'); pos > 0)
								replacementLibId = replacementLibId.first(pos);
							book = inpDataProvider.GetBook(sourceLib, replacementLibId);
						}
						continue;
					}

					break;
				}

				if (book && inpxedBooks.contains(book))
					data.emplace_back(book->folder, book->GetFileName(), std::move(name), std::move(time), std::move(text));
			});

			return false;
		});

		if (!data.empty())
			write(year, month, std::move(data));

		progress.Increment(1, std::format("{:04}-{:02}", year, month));
	}

	threadPool.wait();

	return archives;
}

void CreateBookList(const std::filesystem::path& outputFolder, const InpDataProvider& inpDataProvider)
{
	PLOGI << "write contents";

	const auto getSortedString = [](const QString& src) {
		return src.isEmpty() ? QString(QChar { 0xffff }) : src.toLower().simplified();
	};
	const auto getSortedNum = [](const QString& src) {
		if (src.isEmpty())
			return std::numeric_limits<int>::max();

		bool       ok    = false;
		const auto value = src.toInt(&ok);
		return ok ? value : std::numeric_limits<int>::max();
	};

	std::unordered_map<QString, std::vector<std::pair<const Book*, std::tuple<QString, QString, int, QString>>>> langs;
	for (const auto* book : inpDataProvider.Books())
	{
		assert(book);
		const auto& series = book->series.front();
		langs[book->lang].emplace_back(book, std::make_tuple(getSortedString(book->author), getSortedString(series.title), getSortedNum(series.serNo), getSortedString(book->title)));
	}

	auto zipFiles = Zip::CreateZipFileController();
	std::ranges::for_each(langs, [&](auto& value) {
		QByteArray data;
		std::ranges::sort(value.second, {}, [](const auto& item) {
			return item.second;
		});

		for (const Book* book : value.second | std::views::keys)
		{
			const auto& series = book->series.front();
			data.append(QString("%1\t%2\t%3\t%4\t%5\x0d\x0a")
			                .arg(
								book->author,
								book->title,
								book->series.empty() || series.title.isEmpty() ? QString() : QString("[%1%2]").arg(series.title, series.serNo.isEmpty() ? QString {} : QString(" #%1").arg(series.serNo)),
								book->folder,
								book->GetFileName()
							)
			                .toUtf8());
		}

		zipFiles->AddFile(value.first + ".txt", data);
	});

	PLOGI << "archive contents";
	const auto contentsFile = outputFolder / Inpx::CONTENTS;
	remove(contentsFile);

	Zip zip(Platform::PathToString(contentsFile), Zip::Format::SevenZip);
	zip.SetProperty(ZipDetails::PropertyId::SolidArchive, false);
	zip.SetProperty(Zip::PropertyId::CompressionMethod, QVariant::fromValue(Zip::CompressionMethod::Ppmd));
	zip.Write(*zipFiles);
}

void ProcessAnnotation(const Settings& settings, const Archives& archives, const InpDataProvider& inpDataProvider, IAnnotationCollector& annotationCollector)
{
	if (!settings.database)
		return;

	PLOGI << "collect annotation";

	const auto added = inpDataProvider.Books() | std::views::transform([](Book* item) {
						   return std::make_pair(QString("%1#%2").arg(item->folder, item->GetFileName()), item);
					   })
	                 | std::ranges::to<std::unordered_map>();

	const auto     query = settings.database->CreateQuery("select f.Name, f.Annotation from File f join Folder d on d.FolderId = f.FolderId and d.Name = ?");
	Util::Progress progress(static_cast<int64_t>(archives.size()), "select annotation data");

	for (const auto& archive : archives | std::views::reverse)
	{
		annotationCollector.StartFolder();
		const QFileInfo fileInfo(archive.filePath);
		const auto      folder = fileInfo.fileName();

		query->Bind(0, fileInfo.completeBaseName() + ".7z");
		for (const auto& rec : *query)
		{
			const auto file = rec.Get<QString>(0);
			const auto it   = added.find(QString("%1#%2").arg(folder, file));
			if (it == added.end())
				continue;

			auto& book = *it->second;
			if (const auto* annotation = rec.Get<const char*>(1))
				if (QString str(annotation); !str.isEmpty())
					book.annotation = std::move(str);

			if (!book.annotation.isEmpty())
				annotationCollector.Add(folder, file, book.annotation);
		}
		query->Reset();

		progress.Increment(1, folder.toStdString());
	}
}

void ProcessCompilations(const Settings& settings, const Archives& archives, const InpDataProvider& inpDataProvider)
{
	if (!settings.database)
		return;

	PLOGI << "collect compilation info";

	const auto sectionToBook = inpDataProvider.Books() | std::views::transform([](Book* book) {
								   return std::make_pair(book->id, book);
							   })
	                         | std::ranges::to<std::unordered_multimap>();
	if (sectionToBook.empty())
		return;

	QJsonArray jsonArray;

	const auto added = inpDataProvider.Books() | std::views::transform([](const Book* item) {
						   return std::make_pair(QString("%1#%2").arg(item->folder, item->GetFileName()), item);
					   })
	                 | std::ranges::to<std::unordered_map>();

	{
		const auto query = settings.database->CreateQuery(R"(
select f.Name, s.SectionId, s.ParentSectionId, s.Hash
from File f
join Folder d on d.FolderId = f.FolderId and d.Name = ?
join Section s on s.FileId = f.FileId and s.Hash is not f.Hash and s.WordCount > 100
order by f.Name
)");

		Util::Progress progress(static_cast<int64_t>(archives.size()), "select compilation data");

		for (const auto& archive : archives | std::views::reverse)
		{
			const QFileInfo fileInfo(archive.filePath);
			const auto      folder = fileInfo.fileName();

			QString currentFile;
			bool    skip = false;

			std::unordered_map<long long, std::vector<long long>> sectionChildren;
			std::vector<std::pair<long long, QString>>            sections;
			std::unordered_set<long long>                         sectionsUnique;

			const auto removeChildren = [&](const long long parent, const auto& r) -> void {
				sectionsUnique.erase(parent);
				if (const auto it = sectionChildren.find(parent); it != sectionChildren.end())
					for (const auto child : it->second)
						r(child, r);
			};

			const auto updateCompilations = [&] {
				QJsonArray                  parts;
				std::unordered_set<QString> found;

				for (const auto& [id, section] : sections)
				{
					auto [it, end] = sectionToBook.equal_range(section);
					if (it == end)
						continue;

					const auto foundCount = parts.count();
					for (; it != end; ++it)
					{
						auto fileName = it->second->GetFileName();
						if (it->second->folder == folder && fileName == currentFile)
							continue;

						parts.append(
							QJsonObject {
								{   Inpx::PART, static_cast<qlonglong>(parts.size()) },
								{ Inpx::FOLDER,                   it->second->folder },
								{   Inpx::FILE,            it->second->GetFileName() },
						}
						);
						found.emplace(section);
					}
					if (foundCount < parts.count())
						removeChildren(id, removeChildren);
				}

				if (!parts.isEmpty())
				{
					jsonArray.append(
						QJsonObject {
							{      Inpx::FOLDER,                 folder },
							{        Inpx::FILE,            currentFile },
							{ Inpx::COMPILATION,       std::move(parts) },
							{     Inpx::COVERED, sectionsUnique.empty() },
					}
					);
				}

				sections.clear();
				sectionChildren.clear();
				sectionsUnique.clear();
			};

			query->Bind(0, fileInfo.completeBaseName() + ".7z");
			for (const auto& rec : *query)
			{
				if (const auto* file = rec.Get<const char*>(0); currentFile != file)
				{
					updateCompilations();
					currentFile = file;
					skip        = !added.contains(QString("%1#%2").arg(folder, currentFile));
				}

				if (skip)
					continue;

				const auto id = rec.Get<long long>(1);
				sectionsUnique.emplace(id);
				sectionChildren[rec.Get<long long>(2)].emplace_back(id);
				sections.emplace_back(id, rec.Get<const char*>(3));
			}
			updateCompilations();
			query->Reset();

			progress.Increment(1, folder.toStdString());
		}
	}

	if (jsonArray.isEmpty())
	{
		PLOGI << "no compilation info";
		return;
	}

	PLOGI << "archive compilation info";
	const auto resultPath = settings.outputFolder / Inpx::COMPILATIONS;
	remove(resultPath);

	const auto data     = QJsonDocument(jsonArray).toJson(JSON_FORMAT);
	auto       zipFiles = Zip::CreateZipFileController();
	zipFiles->AddFile(Inpx::COMPILATIONS_JSON, data);

	Zip zip(Platform::PathToString(resultPath), Zip::Format::SevenZip);
	zip.SetProperty(Zip::PropertyId::CompressionMethod, QVariant::fromValue(Zip::CompressionMethod::Ppmd));
	zip.Write(*zipFiles);
}

void CreateReview(const std::filesystem::path& outputFolder, const InpDataProvider& inpDataProvider, const Replacement& replacement)
{
	PLOGI << "write reviews";

	for (const auto& [fileName, data] : CreateReviewData(outputFolder, inpDataProvider, replacement))
		Write(fileName, data);
}

Replacement ReadHash(const Settings& settings, InpDataProvider& inpDataProvider, Archives& archives)
{
	if (!settings.database)
	{
		for (auto& archive : archives)
			archive.sourceLib = settings.sourceLib;
		inpDataProvider.SetSourceLib(settings.sourceLib);
		return {};
	}

	Replacement replacement;

	const auto query = settings.database->CreateQuery(R"(
select s.Name, f.Name, f.Hash, f.SymbolCount, dd.Name, ff.Name
from File f
join Folder d on d.FolderId = f.FolderId
join SourceLibrary s on s.SourceLibraryId = d.SourceLibraryId
left join File ff on ff.FileId = f.OriginId
left join Folder dd on dd.FolderId = ff.FolderId
where d.Name = ?
)");

	Util::Progress progress(static_cast<int64_t>(archives.size()), "select replacements");

	for (auto&& archive : archives)
	{
		const QFileInfo fileInfo(archive.filePath);
		const auto      archiveFileName   = fileInfo.fileName();
		const auto      dbArchiveFileName = fileInfo.completeBaseName() + ".7z";
		query->Execute(dbArchiveFileName);
		const ScopedCall queryResetGuard([&] {
			query->Reset();
		});
		if (query->Eof())
		{
			archive.sourceLib = settings.sourceLib;
			inpDataProvider.SetSourceLib(archive.sourceLib);
			continue;
		}

		archive.sourceLib = query->Get<const char*>(0);
		inpDataProvider.SetSourceLib(archive.sourceLib);

		for (; !query->Eof(); query->Next())
		{
			auto fileName = query->Get<QString>(1);
			if (!query->IsNull(4))
			{
				assert(!query->IsNull(5));
				replacement.try_emplace(BookItem { archiveFileName, fileName }, BookItem { query->Get<QString>(4), query->Get<QString>(5) });
			}

			inpDataProvider.SetFile({ archiveFileName, std::move(fileName) }, query->Get<const char*>(2), query->Get<long long>(3));
		}

		progress.Increment(1, archiveFileName.toStdString());
	}

	return replacement;
}

void MergeBookData(const InpDataProvider& inpDataProvider, const Replacement& replacement)
{
	struct BookIndexItem
	{
		BookItem                    uid;
		std::vector<BookIndexItem*> children;
	};

	std::unordered_map<BookItem, BookIndexItem, Util::PairHash<QString, QString>> index;
	for (const auto& [fileUid, originUid] : replacement)
	{
		auto& origin = index.try_emplace(originUid, BookIndexItem { originUid }).first->second;
		auto& file   = index.try_emplace(fileUid, BookIndexItem { fileUid }).first->second;
		origin.children.emplace_back(&file);
	}

	const auto enumerate = [&](Book& origin, const BookIndexItem& parent, const auto& r) -> void {
		for (const auto* item : parent.children)
		{
			if (const auto* file = inpDataProvider.GetBook({ item->uid.first, item->uid.second }))
			{
				if (&origin == file)
					continue;

				origin.rate      += file->rate;
				origin.rateCount += file->rateCount;

				if (!file->series.empty() && !file->series.front().title.isEmpty())
					std::ranges::copy(file->series, std::back_inserter(origin.series));

				origin.deleted = origin.deleted && file->deleted;
				if (origin.annotation.isEmpty())
					origin.annotation = file->annotation;
			}
			r(origin, *item, r);
		}
	};

	for (const auto& indexItem : index | std::views::filter([&](const auto& item) {
									 return !replacement.contains(item.first);
								 }) | std::views::values)
	{
		if (auto* origin = inpDataProvider.GetBook({ indexItem.uid.first, indexItem.uid.second }))
		{
			enumerate(*origin, indexItem, enumerate);
		}
	}
}

} // namespace

int main(int argc, char* argv[])
{
	const QCoreApplication app(argc, argv);

	Util::XMLPlatformInitializer xmlPlatformInitializer;

	const auto availableLibraries = Dump::GetAvailableLibraries();

	Settings settings {};

	QCommandLineParser parser;
	parser.setApplicationDescription(QString("%1 creates inpx for flibusta collections").arg(APP_ID));
	parser.addHelpOption();
	parser.addVersionOption();
	parser.addPositionalArgument(ARCHIVE_WILDCARD_OPTION_NAME, "Input archives with hashes (required)");
	parser.addOptions(
		{
			{ { QString { OUTPUT[0] }, OUTPUT }, "Output folder (required)", FOLDER },
			{ { QString { DATABASE[0] }, DATABASE }, "Books statistics database", PATH },
			{ DUMP, "Dump database wildcards", "Semicolon separated wildcard list" },
			{ { "i", COLLECTION_INFO_TEMPLATE }, "Collection info template", PATH },
			{ LIBRARY, "Source library", QString("(%1) [%2]").arg(availableLibraries.join(" | "), availableLibraries.front()) },
			{ MAX_SERIES, "Maximum series per book", QString("[%1]").arg(settings.maxSeriesPerBook) },
			{ DELETED, "Mark books missing from the dump as deleted" },
			{ SKIP_CONTENTS, "Skip contents" },
			{ SKIP_REVIEWS, "Skip size readers reviews" },
			{ SKIP_COMPILATIONS, "Skip compilations info" },
			{ SKIP_ANNOTATIONS, "Skip annotations" },
			{ SKIP_MERGE, "Skip merge duplicated data" },
			{ INPX_ONLY, "Skip all except inpx" },
			{ OUTPUT_INPX, "Output inpx file", PATH },
			{ COLLECTION_INFO_DATE_FORMAT, "Date format for collection.info", QString("[%1]").arg(settings.collectionInfoDateFormat) },
	}
	);
	const auto defaultLogPath = QString("%1/%2.%3.log").arg(QStandardPaths::writableLocation(QStandardPaths::TempLocation), COMPANY_ID, APP_ID);
	const auto logOption      = Log::LoggingInitializer::AddLogFileOption(parser, defaultLogPath);
	parser.process(app);

	const Log::LoggingInitializer logging(parser.value(logOption));
	const auto       consoleAppender(parser.value(logOption) != Log::LoggingInitializer::CONSOLE ? std::make_unique<plog::ConsoleAppender<Util::LogConsoleFormatter>>() : std::unique_ptr<plog::IAppender> {});
	Log::LogAppender logConsoleAppender(consoleAppender.get());

	Util::GenreFixerInitializer genreFixerInitializer;
	try
	{
		Util::Progress progress(APP_ID);

		if (parser.positionalArguments().isEmpty() || !parser.isSet(OUTPUT))
			parser.showHelp(1);

		settings.outputFolder               = parser.value(OUTPUT).toStdWString();
		settings.collectionInfoTemplateFile = parser.value(COLLECTION_INFO_TEMPLATE).toStdWString();

		if (parser.isSet(DATABASE))
			settings.database = DB::Factory::Create<DB::IDatabaseWritable>(DB::IFactory::Impl::Sqlite, std::format("path={}", parser.value(DATABASE)));

		settings.sourceLib = parser.value(LIBRARY).toLower();
		if (settings.sourceLib.isEmpty())
			settings.sourceLib = availableLibraries.front().toLower();
		if (!availableLibraries.contains(settings.sourceLib, Qt::CaseInsensitive))
			throw std::invalid_argument(std::format("{} must be {}", LIBRARY, availableLibraries.join(" | ")));

		if (parser.isSet(MAX_SERIES))
			settings.maxSeriesPerBook = parser.value(MAX_SERIES).toLongLong();

		settings.isDeleted = parser.isSet(DELETED);

		auto archives = GetArchives(parser.positionalArguments());
		Total(archives);

		if (parser.isSet(OUTPUT_INPX))
		{
			settings.inpxPath = Platform::StringToPath(parser.value(OUTPUT_INPX));
		}
		else
		{
			const auto outputDir = QFileInfo(archives.front().filePath).dir().dirName();
			settings.inpxPath    = Platform::StringToPath((outputDir.isEmpty() ? QString("inpx") : outputDir) + ".inpx");
		}
		if (!settings.inpxPath.has_parent_path())
			settings.inpxPath = settings.outputFolder / settings.inpxPath;
		if (exists(settings.inpxPath))
			remove(settings.inpxPath);

		if (parser.isSet(COLLECTION_INFO_DATE_FORMAT))
			settings.collectionInfoDateFormat = parser.value(COLLECTION_INFO_DATE_FORMAT);

		const auto inpDataProvider = std::make_shared<InpDataProvider>(parser.value(DUMP));
		auto       replacement     = ReadHash(settings, *inpDataProvider, archives);

		parser.isSet(SKIP_MERGE) ? replacement.clear() : MergeBookData(*inpDataProvider, replacement);

		CreateInpx(settings, archives, *inpDataProvider);

		if (parser.isSet(INPX_ONLY))
			return 0;

		if (!parser.isSet(SKIP_CONTENTS))
			CreateBookList(settings.outputFolder, *inpDataProvider);

		if (!parser.isSet(SKIP_REVIEWS))
			CreateReview(settings.outputFolder, *inpDataProvider, replacement);

		if (!parser.isSet(SKIP_COMPILATIONS))
			ProcessCompilations(settings, archives, *inpDataProvider);

		if (!parser.isSet(SKIP_ANNOTATIONS))
		{
			auto annotationCollector = AnnotationCollector::Create(settings.outputFolder);
			ProcessAnnotation(settings, archives, *inpDataProvider, *annotationCollector);
		}

		return 0;
	}
	catch (const std::exception& ex)
	{
		PLOGE << ex.what();
	}
	catch (...)
	{
		PLOGE << "Unknown error";
	}

	return 1;
}
