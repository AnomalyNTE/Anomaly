#pragma once
#include <abc/platform_notice.hpp>

namespace anomaly {
using abc::BuildNoticeRemoteUrl;
using abc::DownloadNoticeDocument;
using abc::LoadEmbeddedNoticeDocument;
using abc::LoadNoticeDocument;
using abc::LoadNoticeMarkdown;
using abc::NoticeAlert;
using abc::NoticeBlock;
using abc::NoticeBlockKind;
using abc::NoticeDocument;
using abc::NoticeDocumentPath;
using abc::NoticeRun;
using abc::NoticeRunStyle;
using abc::NoticeSourceConfig;
using abc::ParseNoticeMarkdown;
using abc::kFirstRunNoticeDocument;
using abc::kNoticeDocumentDirectory;
using abc::kNoticeDocumentMaximumBytes;

[[nodiscard]] NoticeSourceConfig CreateProductNoticeSource();
inline std::string BuildNoticeRemoteUrl(std::string_view document, std::string_view locale) {
    return abc::BuildNoticeRemoteUrl(CreateProductNoticeSource(), document, locale);
}
inline std::optional<NoticeDocument> DownloadNoticeDocument(
    std::string_view document, std::string_view locale, std::uint32_t version,
    std::stop_token stop = {}) {
    return abc::DownloadNoticeDocument(CreateProductNoticeSource(), document, locale, version, stop);
}
}  // namespace anomaly
