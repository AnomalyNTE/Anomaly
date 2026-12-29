#pragma once

#include <abc/i18n.hpp>

namespace anomaly {

using abc::LanguagePreference;
using abc::Locale;
using abc::LanguagePreferenceParseResult;
using abc::UserLocaleResolution;
using abc::ParseLanguagePreference;
using abc::ResolveLocale;
using abc::ResolveUserLocale;
using abc::LocaleName;
using abc::LanguagePreferenceName;
using abc::MessageId;
using abc::MessageKey;
using abc::StableDisplayLabel;
using abc::Translator;
using abc::CatalogDiagnostic;
using abc::PluginTranslation;
using abc::PluginCatalog;
using abc::PluginCatalogLoadResult;
using abc::TranslatorLoadResult;
using abc::ParseHostCatalog;
using abc::LoadHostCatalog;
using abc::ParsePluginCatalog;
using abc::LoadPluginCatalog;

}  // namespace anomaly
