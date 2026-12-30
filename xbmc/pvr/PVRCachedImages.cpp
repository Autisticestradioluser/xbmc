/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRCachedImages.h"

#include "ServiceBroker.h"
#include "TextureCache.h"
#include "TextureDatabase.h"
#include "URL.h"
#include "imagefiles/ImageFileURL.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <string_view>
#include <unordered_set>

using namespace PVR;

namespace
{

std::string BuildUrlFilter(const PVRImagePattern& pattern)
{
  const std::string encodedPattern =
      StringUtils::Format("{}@{}", pattern.owner, CURL::Encode(pattern.path));

  std::string escapedPattern;
  for (const auto& pos : encodedPattern)
  {
    if (pos == '%' || pos == '^')
      escapedPattern += '^';

    escapedPattern += pos;
  }

  return StringUtils::Format("url LIKE 'image://{}%' ESCAPE '^'", escapedPattern);
}

std::vector<PVRImageEntry> QueryImages(CTextureDatabase& database, const CDatabase::Filter& filter)
{
  std::vector<PVRImageEntry> entries;

  CVariant items;
  if (!database.GetTextures(items, filter))
  {
    CLog::LogFC(LOGERROR, LOGPVR, "Failed to get items from texture database");
    return entries;
  }

  entries.reserve(items.size());
  for (unsigned int i = 0; i < items.size(); ++i)
  {
    // Unwrap the image:// URL returned from texture db.
    const IMAGE_FILES::CImageFileURL imageUrl(items[i]["url"].asString());
    entries.push_back({static_cast<int>(items[i]["textureid"].asInteger()), imageUrl.GetTargetFile(),
                       imageUrl.GetSpecialType()});
  }

  return entries;
}

} // namespace

CPVRCachedImages::CPVRCachedImages() = default;

CPVRCachedImages::~CPVRCachedImages() = default;

bool CPVRCachedImages::EnsureDatabaseOpen()
{
  if (!m_database)
  {
    auto database = std::make_unique<CTextureDatabase>();
    if (!database->Open())
    {
      CLog::LogFC(LOGERROR, LOGPVR, "Failed to open texture database");
      return false;
    }
    m_database = std::move(database);
  }
  return true;
}

std::vector<PVRImageEntry> CPVRCachedImages::GetImages(
    const std::vector<PVRImagePattern>& urlPatterns)
{
  if (urlPatterns.empty())
  {
    CLog::LogFC(LOGERROR, LOGPVR, "No URL patterns given");
    return {};
  }

  if (!EnsureDatabaseOpen())
    return {};

  CDatabase::Filter filter;
  for (const auto& pattern : urlPatterns)
    filter.AppendWhere(BuildUrlFilter(pattern), false); // logical OR

  return QueryImages(*m_database, filter);
}

std::vector<PVRImageEntry> CPVRCachedImages::GetImagesByOwnerPrefix(std::string_view ownerPrefix)
{
  if (ownerPrefix.empty())
    return {};

  if (!EnsureDatabaseOpen())
    return {};

  std::string escapedPrefix;
  for (const char chr : ownerPrefix)
  {
    if (chr == '%' || chr == '_' || chr == '^')
      escapedPrefix += '^';

    escapedPrefix += chr;
  }

  CDatabase::Filter filter;
  filter.AppendWhere(StringUtils::Format("url LIKE 'image://{}%' ESCAPE '^'", escapedPrefix),
                     false);

  return QueryImages(*m_database, filter);
}

int CPVRCachedImages::ClearImages(const std::vector<PVRImageEntry>& entries,
                                  bool clearTextureForPath /* = false */)
{
  int iCleanedImages = 0;

  for (const auto& entry : entries)
  {
    CLog::LogFC(LOGDEBUG, LOGPVR, "Removing stale cached image: '{}'", entry.url);
    CServiceBroker::GetTextureCache()->ClearCachedImage(entry.textureId);

    if (clearTextureForPath)
      m_database->ClearTextureForPath(entry.url, "thumb");

    iCleanedImages++;
  }

  return iCleanedImages;
}

int CPVRCachedImages::CleanupImages(const std::vector<PVRImagePattern>& urlPatterns,
                                    const std::vector<std::string>& urlsToCheck,
                                    bool clearTextureForPath /* = false */)
{
  std::vector<PVRImageEntry> entries = GetImages(urlPatterns);
  if (entries.empty())
    return 0;

  const std::unordered_set<std::string_view> urls(urlsToCheck.begin(), urlsToCheck.end());

  std::vector<PVRImageEntry> staleEntries;
  for (auto& entry : entries)
  {
    if (!urls.contains(entry.url))
      staleEntries.push_back(std::move(entry));
  }

  return ClearImages(staleEntries, clearTextureForPath);
}

int CPVRCachedImages::Cleanup(const std::vector<PVRImagePattern>& urlPatterns,
                              const std::vector<std::string>& urlsToCheck,
                              bool clearTextureForPath /* = false */)
{
  CPVRCachedImages cachedImages;
  return cachedImages.CleanupImages(urlPatterns, urlsToCheck, clearTextureForPath);
}
