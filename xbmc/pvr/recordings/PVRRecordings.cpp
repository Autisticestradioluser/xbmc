/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRRecordings.h"

#include "ServiceBroker.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_channels.h" // PVR_CHANNEL_INVALID_UID
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_epg.h" // EPG_TAG_INVALID_UID
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_providers.h" // PVR_PROVIDER_INVALID_UID
#include "pvr/PVRCachedImages.h"
#include "pvr/PVRConstants.h" // PVR_CLIENT_INVALID_UID
#include "pvr/PVRManager.h"
#include "pvr/addons/PVRClient.h"
#include "pvr/addons/PVRClients.h"
#include "pvr/epg/Epg.h"
#include "pvr/epg/EpgInfoTag.h"
#include "pvr/recordings/PVRRecording.h"
#include "pvr/recordings/PVRRecordingsPath.h"
#include "pvr/timers/PVRTimerInfoTag.h"
#include "pvr/timers/PVRTimers.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace PVR
{
namespace
{
constexpr uint32_t INVALID_RECORD_INDEX = std::numeric_limits<uint32_t>::max();
constexpr char GENRE_SEPARATOR = '\x1f';

uint64_t HashBytes(std::string_view text)
{
  uint64_t hash = 1469598103934665603ULL;
  for (const char c : text)
  {
    hash ^= static_cast<unsigned char>(c);
    hash *= 1099511628211ULL;
  }
  return hash;
}

struct StringHash
{
  using is_transparent = void;

  size_t operator()(std::string_view text) const { return static_cast<size_t>(HashBytes(text)); }
  size_t operator()(const std::string& text) const { return static_cast<size_t>(HashBytes(text)); }
};

struct StringEqual
{
  using is_transparent = void;

  bool operator()(std::string_view lhs, std::string_view rhs) const { return lhs == rhs; }
};

uint64_t MakeClientUidHash(int clientId, std::string_view clientRecordingId)
{
  return HashBytes(clientRecordingId) ^
         (static_cast<uint64_t>(static_cast<uint32_t>(clientId)) * 0x9E3779B97F4A7C15ULL);
}

// Append-only string storage with stable addresses; strings are NUL-terminated so their
// string_view data can be passed as C strings.
class StringArena
{
public:
  std::string_view Add(std::string_view text)
  {
    if (text.empty())
      return {};

    const size_t needed = text.size() + 1;
    if (needed > m_remaining)
      Allocate(needed);

    char* dst = m_current;
    std::memcpy(dst, text.data(), text.size());
    dst[text.size()] = '\0';
    m_current += needed;
    m_remaining -= needed;
    return {dst, text.size()};
  }

  std::string_view Intern(std::string_view text)
  {
    if (text.empty())
      return {};

    const auto it = m_interned.find(text);
    if (it != m_interned.end())
      return *it;

    const std::string_view added = Add(text);
    m_interned.insert(added);
    return added;
  }

private:
  void Allocate(size_t needed)
  {
    const size_t size = std::max<size_t>(needed, 65536);
    m_blocks.emplace_back(std::make_unique<char[]>(size));
    m_current = m_blocks.back().get();
    m_remaining = size;
  }

  std::vector<std::unique_ptr<char[]>> m_blocks;
  char* m_current{nullptr};
  size_t m_remaining{0};
  std::unordered_set<std::string_view, StringHash, StringEqual> m_interned;
};

struct CPVRRecordingRecord
{
  int clientId{PVR_CLIENT_INVALID_UID};
  unsigned int internalId{0};
  int clientProviderUid{PVR_PROVIDER_INVALID_UID};
  int channelUid{PVR_CHANNEL_INVALID_UID};
  int priority{-1};
  int lifetime{-1};
  int year{0};
  int season{PVR_RECORDING_INVALID_SERIES_EPISODE};
  int episode{PVR_RECORDING_INVALID_SERIES_EPISODE};
  int episodePart{PVR_RECORDING_INVALID_SERIES_EPISODE};
  int playCount{0};
  int duration{0};
  int genreType{0};
  int genreSubType{0};
  unsigned int epgEventId{EPG_TAG_INVALID_UID};
  unsigned int flags{0};
  unsigned int parentalRating{0};
  bool deleted{false};
  bool radio{false};
  bool dirty{false};
  int64_t recordingTimeUtc{0};
  int64_t sizeInBytes{0};
  double resumeTime{0.0};
  double resumeTotal{0.0};
  CDateTime firstAired;
  std::string_view clientRecordingId;
  std::string_view title;
  std::string_view titleExtraInfo;
  std::string_view episodeName;
  std::string_view directory;
  std::string_view plot;
  std::string_view plotOutline;
  std::string_view genreText;
  std::string_view channelName;
  std::string_view iconPath;
  std::string_view thumbnailPath;
  std::string_view fanartPath;
  std::string_view providerName;
  std::string_view parentalRatingCode;
  std::string_view parentalRatingIconPath;
  std::string_view parentalRatingSource;
};

} // unnamed namespace

struct CPVRRecordingStore
{
  std::vector<CPVRRecordingRecord> records;
  std::vector<uint32_t> freeSlots;
  StringArena arena;
  std::unordered_multimap<uint64_t, uint32_t> byClientUid;
  std::unordered_map<uint64_t, std::vector<uint32_t>> byClientRecordingId;
  std::unordered_map<uint64_t, std::vector<uint32_t>> byClientChannel;
  std::unordered_map<unsigned int, uint32_t> byInternalId;

  static uint64_t MakeClientChannelKey(int clientId, int channelUid)
  {
    return (static_cast<uint64_t>(static_cast<uint32_t>(clientId)) << 32) |
           static_cast<uint32_t>(channelUid);
  }

  template<typename Map>
  static void RemoveBucketEntry(Map& map, uint64_t key, uint32_t index)
  {
    const auto it = map.find(key);
    if (it == map.end())
      return;
    auto& bucket = it->second;
    const auto pos = std::find(bucket.begin(), bucket.end(), index);
    if (pos != bucket.end())
    {
      *pos = bucket.back();
      bucket.pop_back();
    }
    if (bucket.empty())
      map.erase(it);
  }

  void RemoveIndexEntries(uint32_t index,
                          int clientId,
                          std::string_view clientRecordingId,
                          int channelUid)
  {
    const uint64_t clientUidKey = MakeClientUidHash(clientId, clientRecordingId);
    const auto range = byClientUid.equal_range(clientUidKey);
    for (auto it = range.first; it != range.second; ++it)
    {
      if (it->second == index)
      {
        byClientUid.erase(it);
        break;
      }
    }
    RemoveBucketEntry(byClientRecordingId, HashBytes(clientRecordingId), index);
    RemoveBucketEntry(byClientChannel, MakeClientChannelKey(clientId, channelUid), index);
  }

  void AddIndexEntries(uint32_t index,
                       int clientId,
                       std::string_view clientRecordingId,
                       int channelUid)
  {
    byClientUid.emplace(MakeClientUidHash(clientId, clientRecordingId), index);
    byClientRecordingId[HashBytes(clientRecordingId)].push_back(index);
    byClientChannel[MakeClientChannelKey(clientId, channelUid)].push_back(index);
  }

  uint32_t FindByClientUid(int clientId, std::string_view recordingId) const
  {
    const uint64_t key = MakeClientUidHash(clientId, recordingId);
    const auto range = byClientUid.equal_range(key);
    for (auto it = range.first; it != range.second; ++it)
    {
      const CPVRRecordingRecord& rec = records[it->second];
      if (rec.internalId != 0 && rec.clientId == clientId &&
          rec.clientRecordingId == recordingId)
        return it->second;
    }
    return INVALID_RECORD_INDEX;
  }
};

namespace
{
const char* CStr(std::string_view text)
{
  return text.empty() ? nullptr : text.data();
}

int64_t TimeToUtcSeconds(const CDateTime& time)
{
  time_t seconds = 0;
  time.GetAsTime(seconds);
  return static_cast<int64_t>(seconds);
}

CDateTime UtcSecondsToDateTime(int64_t seconds)
{
  // CDateTime stores the UTC wall-clock time directly when constructed from an epoch value.
  return CDateTime(static_cast<time_t>(seconds));
}

void SetRecordString(StringArena& arena,
                     std::string_view& field,
                     std::string_view value,
                     bool intern = false)
{
  if (field == value)
    return;
  field = intern ? arena.Intern(value) : arena.Add(value);
}

std::string JoinGenres(const std::vector<std::string>& genres)
{
  if (genres.empty())
    return {};
  return StringUtils::Join(genres, std::string(1, GENRE_SEPARATOR));
}

void FillRecordFromRecording(CPVRRecordingRecord& rec,
                             CPVRRecordingStore& store,
                             const CPVRRecording& tag)
{
  StringArena& arena = store.arena;

  rec.clientId = tag.ClientID();
  rec.internalId = tag.RecordingID();
  rec.clientProviderUid = tag.ClientProviderUid();
  rec.channelUid = tag.ChannelUid();
  rec.priority = tag.Priority();
  rec.lifetime = tag.LifeTime();
  rec.year = tag.GetYear();
  rec.season = tag.m_iSeason;
  rec.episode = tag.m_iEpisode;
  rec.episodePart = tag.EpisodePart();
  rec.playCount = tag.GetLocalPlayCount();
  const CBookmark resume = tag.GetLocalResumePoint();
  rec.resumeTime = resume.timeInSeconds;
  rec.resumeTotal = resume.totalTimeInSeconds;
  rec.duration = tag.GetDuration();
  rec.genreType = tag.GenreType();
  rec.genreSubType = tag.GenreSubType();
  rec.epgEventId = tag.BroadcastUid();
  rec.flags = tag.Flags();
  rec.parentalRating = tag.GetParentalRating();
  rec.deleted = tag.IsDeleted();
  rec.radio = tag.IsRadio();
  rec.recordingTimeUtc = TimeToUtcSeconds(tag.RecordingTimeAsUTC());
  rec.sizeInBytes = tag.GetSizeInBytes();
  rec.firstAired = tag.FirstAired();

  SetRecordString(arena, rec.clientRecordingId, tag.ClientRecordingID());
  SetRecordString(arena, rec.title, tag.m_strTitle);
  SetRecordString(arena, rec.titleExtraInfo, tag.TitleExtraInfo());
  SetRecordString(arena, rec.episodeName, tag.EpisodeName());
  SetRecordString(arena, rec.directory, tag.Directory(), true);
  SetRecordString(arena, rec.plot, tag.m_strPlot);
  SetRecordString(arena, rec.plotOutline, tag.m_strPlotOutline);
  SetRecordString(arena, rec.genreText, JoinGenres(tag.Genre()), true);
  SetRecordString(arena, rec.channelName, tag.ChannelName(), true);
  SetRecordString(arena, rec.iconPath, tag.ClientIconPath(), true);
  SetRecordString(arena, rec.thumbnailPath, tag.ClientThumbnailPath(), true);
  SetRecordString(arena, rec.fanartPath, tag.ClientFanartPath(), true);
  SetRecordString(arena, rec.providerName, tag.ProviderName(), true);
  SetRecordString(arena, rec.parentalRatingCode, tag.GetParentalRatingCode());
  SetRecordString(arena, rec.parentalRatingIconPath, tag.ClientParentalRatingIconPath());
  SetRecordString(arena, rec.parentalRatingSource, tag.GetParentalRatingSource());
}

void UpdateRecordFromIncoming(CPVRRecordingRecord& rec,
                              CPVRRecordingStore& store,
                              const CPVRRecording& tag,
                              const CPVRClient& client)
{
  StringArena& arena = store.arena;

  rec.clientId = tag.ClientID();
  rec.clientProviderUid = tag.ClientProviderUid();
  rec.channelUid = tag.ChannelUid();
  rec.priority = tag.Priority();
  rec.lifetime = tag.LifeTime();
  rec.year = tag.GetYear();
  rec.season = tag.m_iSeason;
  rec.episode = tag.m_iEpisode;
  rec.episodePart = tag.EpisodePart();
  rec.duration = tag.GetDuration();
  rec.epgEventId = tag.BroadcastUid();
  rec.flags = tag.Flags();
  rec.parentalRating = tag.GetParentalRating();
  rec.deleted = tag.IsDeleted();
  rec.radio = tag.IsRadio();
  rec.recordingTimeUtc = TimeToUtcSeconds(tag.RecordingTimeAsUTC());
  rec.sizeInBytes = tag.GetSizeInBytes();
  rec.firstAired = tag.FirstAired();

  if (client.GetClientCapabilities().SupportsRecordingsPlayCount())
    rec.playCount = tag.GetLocalPlayCount();

  if (client.GetClientCapabilities().SupportsRecordingsLastPlayedPosition())
  {
    const CBookmark resume = tag.GetLocalResumePoint();
    rec.resumeTime = resume.timeInSeconds;
    rec.resumeTotal = resume.totalTimeInSeconds;
  }

  SetRecordString(arena, rec.clientRecordingId, tag.ClientRecordingID());
  SetRecordString(arena, rec.title, tag.m_strTitle);
  SetRecordString(arena, rec.titleExtraInfo, tag.TitleExtraInfo());
  SetRecordString(arena, rec.episodeName, tag.EpisodeName());
  SetRecordString(arena, rec.directory, tag.Directory(), true);
  SetRecordString(arena, rec.plot, tag.m_strPlot);
  SetRecordString(arena, rec.plotOutline, tag.m_strPlotOutline);

  if (rec.genreType == EPG_GENRE_USE_STRING || rec.genreSubType == EPG_GENRE_USE_STRING)
  {
    SetRecordString(arena, rec.genreText, JoinGenres(tag.Genre()), true);
  }
  else if (tag.GenreType() == EPG_EVENT_CONTENTMASK_UNDEFINED)
  {
    SetRecordString(arena, rec.genreText, std::string_view(), true);
  }
  else
  {
    SetRecordString(arena, rec.genreText,
                    JoinGenres(StringUtils::Split(
                        CPVREpg::ConvertGenreIdToString(tag.GenreType(), tag.GenreSubType()),
                        CServiceBroker::GetSettingsComponent()
                            ->GetAdvancedSettings()
                            ->m_videoItemSeparator)),
                    true);
  }

  SetRecordString(arena, rec.channelName, tag.ChannelName(), true);
  SetRecordString(arena, rec.iconPath, tag.ClientIconPath(), true);
  SetRecordString(arena, rec.thumbnailPath, tag.ClientThumbnailPath(), true);
  SetRecordString(arena, rec.fanartPath, tag.ClientFanartPath(), true);
  SetRecordString(arena, rec.providerName, tag.ProviderName(), true);
  SetRecordString(arena, rec.parentalRatingCode, tag.GetParentalRatingCode());
  SetRecordString(arena, rec.parentalRatingIconPath, tag.ClientParentalRatingIconPath());
  SetRecordString(arena, rec.parentalRatingSource, tag.GetParentalRatingSource());

  // Old method of identifying TV show title and subtitle using directory and plot outline
  // (deprecated). Mirrors CPVRRecording::Update.
  if (!rec.plotOutline.empty())
  {
    const std::string strShow = StringUtils::Format(
        "{} - ", CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20364));
    if (StringUtils::StartsWithNoCase(rec.plotOutline, strShow))
    {
      CLog::Log(LOGWARNING, "PVR addon provides episode name in strPlotOutline which is deprecated");
      std::string strEpisode(rec.plotOutline);
      std::string strTitle(rec.directory);

      size_t pos = strTitle.rfind('/');
      strTitle.erase(0, pos + 1);
      strEpisode.erase(0, strShow.size());
      SetRecordString(arena, rec.title, strTitle);
      pos = strEpisode.find('-');
      strEpisode.erase(0, pos + 2);
      SetRecordString(arena, rec.episodeName, strEpisode);
    }
  }
}

std::string BuildRecordPath(const CPVRRecordingRecord& rec)
{
  return CPVRRecordingsPath(rec.deleted, rec.radio, rec.directory, rec.title, rec.season,
                            rec.episode, rec.year, rec.episodeName, rec.channelName,
                            UtcSecondsToDateTime(rec.recordingTimeUtc), rec.clientRecordingId)
      .AsString();
}

bool MatchProvider(const CPVRRecordingRecord& rec,
                   bool isRadio,
                   int clientId,
                   int providerId)
{
  return rec.internalId != 0 && rec.radio == isRadio && rec.clientId == clientId &&
         (providerId == PVR_PROVIDER_INVALID_UID || rec.clientProviderUid == providerId);
}

bool RecordingMatchesTimer(const CPVRRecordingRecord& rec, const CPVRTimerInfoTag& timer)
{
  if (timer.ClientID() != rec.clientId || timer.ClientChannelUID() != rec.channelUid)
    return false;

  // first, match epg event uids, if available
  if (timer.UniqueBroadcastID() == rec.epgEventId &&
      timer.UniqueBroadcastID() != EPG_TAG_INVALID_UID)
    return true;

  // alternatively, match start and end times
  const int64_t timerStart = TimeToUtcSeconds(timer.StartAsUTC()) -
                             static_cast<int64_t>(timer.MarginStart()) * 60;
  const int64_t timerEnd =
      TimeToUtcSeconds(timer.EndAsUTC()) + static_cast<int64_t>(timer.MarginEnd()) * 60;
  return timerStart <= rec.recordingTimeUtc &&
         timerEnd >= rec.recordingTimeUtc + rec.duration;
}

std::string_view TrimmedDirectory(std::string_view directory)
{
  while (!directory.empty() && directory.front() == '/')
    directory.remove_prefix(1);
  while (!directory.empty() && directory.back() == '/')
    directory.remove_suffix(1);
  return directory;
}
} // unnamed namespace
} // namespace PVR

using namespace PVR;

CPVRRecordings::CPVRRecordings() : m_store(std::make_shared<CPVRRecordingStore>())
{
}

CPVRRecordings::~CPVRRecordings()
{
  if (m_database && m_database->IsOpen())
    m_database->Close();
}

bool CPVRRecordings::UpdateFromClients(const std::vector<std::shared_ptr<CPVRClient>>& clients)
{
  std::unique_lock lock(m_critSection);

  if (m_bIsUpdating)
    return false;

  m_bIsUpdating = true;

  for (CPVRRecordingRecord& rec : m_store->records)
  {
    if (rec.internalId != 0)
      rec.dirty = true;
  }

  std::vector<int> failedClients;
  CServiceBroker::GetPVRManager().Clients()->GetRecordings(clients, this, false, failedClients);
  CServiceBroker::GetPVRManager().Clients()->GetRecordings(clients, this, true, failedClients);

  ClearVideoDatabaseMetadata();

  // remove recordings that were deleted at the backend
  for (uint32_t i = 0; i < m_store->records.size(); ++i)
  {
    CPVRRecordingRecord& rec = m_store->records[i];
    if (rec.internalId == 0 || !rec.dirty ||
        std::ranges::find(failedClients, rec.clientId) != failedClients.cend())
      continue;

    m_store->byInternalId.erase(rec.internalId);
    m_liveRecordings.erase(rec.internalId);
    m_store->RemoveIndexEntries(i, rec.clientId, rec.clientRecordingId, rec.channelUid);

    if (rec.radio)
      --m_iRadioRecordings;
    else
      --m_iTVRecordings;

    rec = CPVRRecordingRecord{};
    m_store->freeSlots.push_back(i);
  }

  ApplyVideoDatabaseMetadata();

  for (auto it = m_liveRecordings.begin(); it != m_liveRecordings.end();)
  {
    if (it->second.expired())
      it = m_liveRecordings.erase(it);
    else
      ++it;
  }

  m_bIsUpdating = false;
  CServiceBroker::GetPVRManager().PublishEvent(PVREvent::RecordingsInvalidated);
  return true;
}

bool CPVRRecordings::Update(const std::vector<std::shared_ptr<CPVRClient>>& clients)
{
  return UpdateFromClients(clients);
}

void CPVRRecordings::Unload()
{
  std::unique_lock lock(m_critSection);
  m_bDeletedTVRecordings = false;
  m_bDeletedRadioRecordings = false;
  m_iTVRecordings = 0;
  m_iRadioRecordings = 0;
  m_pendingMetadata.clear();
  m_liveRecordings.clear();
  m_store = std::make_shared<CPVRRecordingStore>();
}

void CPVRRecordings::UpdateInProgressSize()
{
  std::unique_lock lock(m_critSection);

  if (m_bIsUpdating)
    return;

  const auto now = std::chrono::steady_clock::now();
  if (m_lastInProgressSizeUpdate.time_since_epoch().count() != 0 &&
      now - m_lastInProgressSizeUpdate < std::chrono::seconds(10))
    return;

  m_bIsUpdating = true;

  std::vector<uint32_t> candidates;
  const std::vector<std::shared_ptr<CPVRTimerInfoTag>> recordingTimers =
      CServiceBroker::GetPVRManager().Timers()->GetActiveRecordings();
  if (!recordingTimers.empty())
  {
    for (uint32_t i = 0; i < m_store->records.size(); ++i)
    {
      const CPVRRecordingRecord& rec = m_store->records[i];
      if (rec.internalId == 0)
        continue;
      for (const auto& timer : recordingTimers)
      {
        if (RecordingMatchesTimer(rec, *timer))
        {
          candidates.push_back(i);
          break;
        }
      }
    }
  }

  if (candidates.empty())
  {
    m_bIsUpdating = false;
    return;
  }

  m_lastInProgressSizeUpdate = now;

  bool bHaveUpdatedInProgessRecording = false;
  for (const uint32_t index : candidates)
  {
    const std::shared_ptr<CPVRRecording> recording = Materialize(index);
    if (recording && recording->UpdateRecordingSize())
      bHaveUpdatedInProgessRecording = true;
  }

  m_bIsUpdating = false;

  if (bHaveUpdatedInProgessRecording)
    CServiceBroker::GetPVRManager().PublishEvent(PVREvent::RecordingsInvalidated);
}

int CPVRRecordings::GetNumTVRecordings() const
{
  std::unique_lock lock(m_critSection);
  return m_iTVRecordings;
}

bool CPVRRecordings::HasDeletedTVRecordings() const
{
  std::unique_lock lock(m_critSection);
  return m_bDeletedTVRecordings;
}

int CPVRRecordings::GetNumRadioRecordings() const
{
  std::unique_lock lock(m_critSection);
  return m_iRadioRecordings;
}

bool CPVRRecordings::HasDeletedRadioRecordings() const
{
  std::unique_lock lock(m_critSection);
  return m_bDeletedRadioRecordings;
}

std::vector<std::shared_ptr<CPVRRecording>> CPVRRecordings::GetAll() const
{
  std::vector<std::shared_ptr<CPVRRecording>> recordings;

  const std::shared_ptr<const Listing> listing = GetListing();
  recordings.reserve(listing->Size());
  for (size_t i = 0; i < listing->Size(); ++i)
  {
    std::shared_ptr<CPVRRecording> recording = listing->Materialize(i);
    if (recording)
      recordings.emplace_back(std::move(recording));
  }

  return recordings;
}

std::shared_ptr<const CPVRRecordings::Listing> CPVRRecordings::GetListing() const
{
  std::unique_lock lock(m_critSection);

  auto listing = std::make_shared<Listing>();
  listing->m_store = m_store;
  listing->m_owner = const_cast<CPVRRecordings*>(this)->weak_from_this();

  const size_t count = m_store->records.size();
  listing->m_indices.reserve(count);
  listing->m_internalIds.reserve(count);
  for (size_t i = 0; i < count; ++i)
  {
    const CPVRRecordingRecord& rec = m_store->records[i];
    if (rec.internalId != 0)
    {
      listing->m_indices.push_back(static_cast<uint32_t>(i));
      listing->m_internalIds.push_back(rec.internalId);
    }
  }

  return listing;
}

std::shared_ptr<CPVRRecording> CPVRRecordings::GetById(unsigned int iId) const
{
  std::unique_lock lock(m_critSection);
  const auto it = m_store->byInternalId.find(iId);
  if (it == m_store->byInternalId.end())
    return {};
  return Materialize(it->second);
}

std::shared_ptr<CPVRRecording> CPVRRecordings::GetByPath(const std::string& path) const
{
  std::unique_lock lock(m_critSection);

  const CPVRRecordingsPath recPath(path);
  if (!recPath.IsValid())
    return {};

  const bool bDeleted = recPath.IsDeleted();
  const bool bRadio = recPath.IsRadio();
  const std::string decodedDirectoryPath = recPath.GetUnescapedDirectoryPath();

  const auto matches = [&](const CPVRRecordingRecord& rec)
  {
    if (bDeleted != rec.deleted || bRadio != rec.radio)
      return false;

    const std::string_view directory = TrimmedDirectory(rec.directory);
    if (!directory.empty() && !StringUtils::StartsWithNoCase(decodedDirectoryPath, directory))
      return false;

    return URIUtils::PathEquals(path, BuildRecordPath(rec));
  };

  static constexpr std::string_view pathSuffix = ".pvr";
  const std::string_view pathView(path);
  if (pathView.size() > pathSuffix.size() && pathView.ends_with(pathSuffix))
  {
    const size_t idSeparator = pathView.rfind(", ");
    if (idSeparator != std::string_view::npos &&
        idSeparator + 2 < pathView.size() - pathSuffix.size())
    {
      const std::string_view recordingId =
          pathView.substr(idSeparator + 2, pathView.size() - pathSuffix.size() - idSeparator - 2);
      const auto it = m_store->byClientRecordingId.find(HashBytes(recordingId));
      if (it != m_store->byClientRecordingId.cend())
      {
        for (const uint32_t index : it->second)
        {
          if (index >= m_store->records.size())
            continue;
          const CPVRRecordingRecord& rec = m_store->records[index];
          if (rec.internalId != 0 && matches(rec))
            return Materialize(index);
        }
      }
    }
  }

  for (uint32_t i = 0; i < m_store->records.size(); ++i)
  {
    const CPVRRecordingRecord& rec = m_store->records[i];
    if (rec.internalId == 0 || !matches(rec))
      continue;

    return Materialize(i);
  }

  return {};
}

std::shared_ptr<CPVRRecording> CPVRRecordings::GetById(int iClientId,
                                                       const std::string& strRecordingId) const
{
  std::unique_lock lock(m_critSection);
  const uint32_t index = m_store->FindByClientUid(iClientId, strRecordingId);
  if (index == INVALID_RECORD_INDEX)
    return {};
  return Materialize(index);
}

bool CPVRRecordings::HasRecordingForProvider(bool isRadio, int clientId, int providerId) const
{
  std::unique_lock lock(m_critSection);
  return std::ranges::any_of(m_store->records,
                             [isRadio, clientId, providerId](const CPVRRecordingRecord& rec)
                             { return MatchProvider(rec, isRadio, clientId, providerId); });
}

unsigned int CPVRRecordings::GetRecordingCountByProvider(bool isRadio,
                                                         int clientId,
                                                         int providerId) const
{
  std::unique_lock lock(m_critSection);
  const auto recs =
      std::ranges::count_if(m_store->records,
                            [isRadio, clientId, providerId](const CPVRRecordingRecord& rec)
                            { return MatchProvider(rec, isRadio, clientId, providerId); });
  return static_cast<unsigned int>(recs);
}

void CPVRRecordings::UpdateFromClient(const std::shared_ptr<CPVRRecording>& tag,
                                      const CPVRClient& client)
{
  std::unique_lock lock(m_critSection);

  if (tag->IsDeleted())
  {
    if (tag->IsRadio())
      m_bDeletedRadioRecordings = true;
    else
      m_bDeletedTVRecordings = true;
  }

  const uint32_t index = m_store->FindByClientUid(tag->ClientID(), tag->ClientRecordingID());
  if (index != INVALID_RECORD_INDEX)
  {
    CPVRRecordingRecord& rec = m_store->records[index];
    const int oldClientId = rec.clientId;
    const int oldChannelUid = rec.channelUid;
    const std::string_view oldClientRecordingId = rec.clientRecordingId;
    UpdateRecordFromIncoming(rec, *m_store, *tag, client);
    rec.dirty = false;

    const auto it = m_liveRecordings.find(rec.internalId);
    if (it != m_liveRecordings.end())
    {
      if (const std::shared_ptr<CPVRRecording> live = it->second.lock())
      {
        live->Update(*tag, client);
        live->SetDirty(false);
        FillRecordFromRecording(rec, *m_store, *live);
      }
      else
      {
        m_liveRecordings.erase(it);
      }
    }

    if (rec.clientId != oldClientId || rec.channelUid != oldChannelUid ||
        rec.clientRecordingId != oldClientRecordingId)
    {
      m_store->RemoveIndexEntries(index, oldClientId, oldClientRecordingId, oldChannelUid);
      m_store->AddIndexEntries(index, rec.clientId, rec.clientRecordingId, rec.channelUid);
    }
  }
  else
  {
    uint32_t newIndex = 0;
    if (!m_store->freeSlots.empty())
    {
      newIndex = m_store->freeSlots.back();
      m_store->freeSlots.pop_back();
      m_store->records[newIndex] = CPVRRecordingRecord{};
    }
    else
    {
      newIndex = static_cast<uint32_t>(m_store->records.size());
      m_store->records.emplace_back();
    }

    ++m_iLastId;
    tag->SetRecordingID(m_iLastId);

    CPVRRecordingRecord& rec = m_store->records[newIndex];
    FillRecordFromRecording(rec, *m_store, *tag);
    rec.internalId = m_iLastId;
    rec.dirty = false;

    m_store->byInternalId.emplace(rec.internalId, newIndex);
    m_store->AddIndexEntries(newIndex, rec.clientId, rec.clientRecordingId, rec.channelUid);
    m_pendingMetadata.push_back(newIndex);

    if (rec.radio)
      ++m_iRadioRecordings;
    else
      ++m_iTVRecordings;
  }
}

std::shared_ptr<CPVRRecording> CPVRRecordings::GetRecordingForEpgTag(
    const std::shared_ptr<const CPVREpgInfoTag>& epgTag) const
{
  if (!epgTag)
    return {};

  std::unique_lock lock(m_critSection);

  const int clientId = epgTag->ClientID();
  const int channelUid = epgTag->UniqueChannelID();
  const unsigned int epgEvent = epgTag->UniqueBroadcastID();
  const int64_t epgStart = TimeToUtcSeconds(epgTag->StartAsUTC());
  const int64_t epgEnd = TimeToUtcSeconds(epgTag->EndAsUTC());

  const auto it =
      m_store->byClientChannel.find(CPVRRecordingStore::MakeClientChannelKey(clientId, channelUid));
  if (it != m_store->byClientChannel.cend())
  {
    for (const uint32_t i : it->second)
    {
      if (i >= m_store->records.size())
        continue;
      const CPVRRecordingRecord& rec = m_store->records[i];
      if (rec.internalId == 0 || rec.deleted)
        continue;

      if (rec.clientId != clientId || rec.channelUid != channelUid)
        continue;

      if (rec.epgEventId != EPG_TAG_INVALID_UID)
      {
        if (rec.epgEventId == epgEvent)
          return Materialize(i);
      }
      else
      {
        if (rec.recordingTimeUtc <= epgStart && rec.recordingTimeUtc + rec.duration >= epgEnd)
          return Materialize(i);
      }
    }
  }

  return {};
}

bool CPVRRecordings::SetRecordingsPlayCount(const std::shared_ptr<CPVRRecording>& recording,
                                            int count)
{
  return ChangeRecordingsPlayCount(recording, count);
}

bool CPVRRecordings::IncrementRecordingsPlayCount(const std::shared_ptr<CPVRRecording>& recording)
{
  return ChangeRecordingsPlayCount(recording, INCREMENT_PLAY_COUNT);
}

bool CPVRRecordings::ChangeRecordingsPlayCount(const std::shared_ptr<CPVRRecording>& recording,
                                               int count)
{
  if (recording)
  {
    std::unique_lock lock(m_critSection);

    CVideoDatabase& db = GetVideoDatabase();
    if (db.IsOpen())
    {
      if (count == INCREMENT_PLAY_COUNT)
        recording->IncrementPlayCount();
      else
        recording->SetPlayCount(count);

      // Clear resume bookmark
      if (recording->GetPlayCount() > 0)
      {
        db.ClearBookMarksOfFile(recording->m_strFileNameAndPath, CBookmark::RESUME);
        recording->SetResumePoint(CBookmark());
      }

      SyncFromRecording(*recording);

      ClearVideoDatabaseMetadata();

      CServiceBroker::GetPVRManager().PublishEvent(PVREvent::RecordingsInvalidated);
      return true;
    }
  }

  return false;
}

bool CPVRRecordings::MarkWatched(const std::shared_ptr<CPVRRecording>& recording, bool bWatched)
{
  if (bWatched)
    return IncrementRecordingsPlayCount(recording);
  else
    return SetRecordingsPlayCount(recording, 0);
}

bool CPVRRecordings::ResetResumePoint(const std::shared_ptr<CPVRRecording>& recording)
{
  bool bResult = false;

  if (recording)
  {
    std::unique_lock lock(m_critSection);

    CVideoDatabase& db = GetVideoDatabase();
    if (db.IsOpen())
    {
      bResult = true;

      db.ClearBookMarksOfFile(recording->m_strFileNameAndPath, CBookmark::RESUME);
      recording->SetResumePoint(CBookmark());

      SyncFromRecording(*recording);

      ClearVideoDatabaseMetadata();

      CServiceBroker::GetPVRManager().PublishEvent(PVREvent::RecordingsInvalidated);
    }
  }
  return bResult;
}

bool CPVRRecordings::DeleteRecording(const std::shared_ptr<CPVRRecording>& recording)
{
  CVideoDatabase& db = GetVideoDatabase();
  if (db.IsOpen() && recording->Delete())
  {
    recording->DeleteMetadata(db);
    std::unique_lock lock(m_critSection);
    ClearVideoDatabaseMetadata();
    return true;
  }
  return false;
}

CVideoDatabase& CPVRRecordings::GetVideoDatabase() const
{
  if (!m_database)
  {
    m_database = std::make_unique<CVideoDatabase>();
    m_database->Open();

    if (!m_database->IsOpen())
      CLog::LogF(LOGERROR, "Failed to open the video database");
  }

  return *m_database;
}

void CPVRRecordings::ClearVideoDatabaseMetadata() const
{
  m_videoDatabaseMetadata.clear();
  m_videoDbPathHashes.clear();
  m_videoDbPathsLoaded = false;
}

bool CPVRRecordings::GetVideoDatabaseMetadata(const std::string& fileNameAndPath,
                                              CVideoInfoTag& metadata) const
{
  std::unique_lock lock(m_critSection);

  if (!m_videoDbPathsLoaded)
  {
    std::map<std::string, CVideoDatabase::VideoFileState> states;
    if (GetVideoDatabase().GetFileStatesForPathPrefix(CPVRRecordingsPath::PATH_RECORDINGS,
                                                      states))
    {
      m_videoDbPathHashes.reserve(states.size());
      for (const auto& [path, _] : states)
        m_videoDbPathHashes.insert(HashBytes(path));
      m_videoDbPathsLoaded = true;
    }
  }

  if (m_videoDbPathsLoaded && !m_videoDbPathHashes.contains(HashBytes(fileNameAndPath)))
    return false;

  std::string path;
  std::string fileName;
  URIUtils::Split(fileNameAndPath, path, fileName);

  const auto [it, inserted] = m_videoDatabaseMetadata.try_emplace(path);
  if (inserted)
    GetVideoDatabase().GetFileMetadataForPath(path, (*it).second);

  const auto itFile = (*it).second.find(fileName);
  if (itFile == (*it).second.cend())
    return false;

  metadata = (*itFile).second;
  return true;
}

std::shared_ptr<CPVRRecording> CPVRRecordings::Materialize(uint32_t iIndex) const
{
  std::shared_ptr<CPVRRecordingStore> store;
  CPVRRecordingRecord rec;
  std::shared_ptr<CPVRRecording> existing;
  {
    std::unique_lock lock(m_critSection);
    store = m_store;
    if (!store || iIndex >= store->records.size())
      return {};
    rec = store->records[iIndex];
    if (rec.internalId == 0)
      return {};

    const auto it = m_liveRecordings.find(rec.internalId);
    if (it != m_liveRecordings.end())
    {
      existing = it->second.lock();
      if (!existing)
        m_liveRecordings.erase(it);
    }
  }

  if (existing)
    return existing;

  PVR_RECORDING pvr{};
  pvr.strRecordingId = CStr(rec.clientRecordingId);
  pvr.strTitle = CStr(rec.title);
  pvr.strTitleExtraInfo = CStr(rec.titleExtraInfo);
  pvr.iSeriesNumber = rec.season;
  pvr.iEpisodeNumber = rec.episode;
  pvr.iEpisodePartNumber = rec.episodePart;
  pvr.strEpisodeName = CStr(rec.episodeName);
  pvr.iYear = rec.year;
  pvr.strDirectory = CStr(rec.directory);
  pvr.strPlotOutline = CStr(rec.plotOutline);
  pvr.strPlot = CStr(rec.plot);

  std::string genreDescription;
  if ((rec.genreType == EPG_GENRE_USE_STRING || rec.genreSubType == EPG_GENRE_USE_STRING) &&
      !rec.genreText.empty())
  {
    const std::string& separator = CServiceBroker::GetSettingsComponent()
                                       ->GetAdvancedSettings()
                                       ->m_videoItemSeparator;
    for (const char c : rec.genreText)
    {
      if (c == GENRE_SEPARATOR)
        genreDescription.append(separator);
      else
        genreDescription.push_back(c);
    }
  }
  pvr.strGenreDescription = genreDescription.empty() ? nullptr : genreDescription.c_str();

  pvr.strChannelName = CStr(rec.channelName);
  pvr.strIconPath = CStr(rec.iconPath);
  pvr.strThumbnailPath = CStr(rec.thumbnailPath);
  pvr.strFanartPath = CStr(rec.fanartPath);

  const int timeCorrection =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iPVRTimeCorrection;
  pvr.recordingTime = static_cast<time_t>(rec.recordingTimeUtc - timeCorrection);
  pvr.iDuration = rec.duration;
  pvr.iPriority = rec.priority;
  pvr.iLifetime = rec.lifetime;
  pvr.iGenreType = rec.genreType;
  pvr.iGenreSubType = rec.genreSubType;
  pvr.iPlayCount = rec.playCount;
  pvr.iLastPlayedPosition = 0;
  pvr.bIsDeleted = rec.deleted;
  pvr.iEpgEventId = rec.epgEventId;
  pvr.iChannelUid = rec.channelUid;
  pvr.channelType =
      rec.radio ? PVR_RECORDING_CHANNEL_TYPE_RADIO : PVR_RECORDING_CHANNEL_TYPE_TV;
  pvr.strFirstAired = nullptr;
  pvr.iFlags = rec.flags;
  pvr.sizeInBytes = rec.sizeInBytes;
  pvr.iClientProviderUid = rec.clientProviderUid;
  pvr.strProviderName = CStr(rec.providerName);
  pvr.iParentalRating = rec.parentalRating;
  pvr.strParentalRatingCode = CStr(rec.parentalRatingCode);
  pvr.strParentalRatingIcon = CStr(rec.parentalRatingIconPath);
  pvr.strParentalRatingSource = CStr(rec.parentalRatingSource);

  auto recording =
      std::make_shared<CPVRRecording>(pvr, static_cast<unsigned int>(rec.clientId));
  recording->SetRecordingID(rec.internalId);

  if (rec.firstAired.IsValid())
    recording->m_firstAired = rec.firstAired;

  if (rec.resumeTime > 0.0)
  {
    CBookmark resume;
    resume.timeInSeconds = rec.resumeTime;
    resume.totalTimeInSeconds = rec.resumeTotal > 0.0 ? rec.resumeTotal : rec.duration;
    resume.type = CBookmark::RESUME;
    recording->CVideoInfoTag::SetResumePoint(resume);
  }

  if (const std::shared_ptr<CPVRClient> client =
          CServiceBroker::GetPVRManager().GetClient(rec.clientId))
  {
    CVideoInfoTag metadata;
    const bool hasMetadata = GetVideoDatabaseMetadata(recording->m_strFileNameAndPath, metadata);
    if (hasMetadata)
    {
      // The compact record is authoritative for the local watched state; the folder cache
      // may predate local changes.
      if (!client->GetClientCapabilities().SupportsRecordingsPlayCount())
        metadata.SetPlayCount(rec.playCount);

      if (!client->GetClientCapabilities().SupportsRecordingsLastPlayedPosition())
      {
        CBookmark resume;
        if (rec.resumeTime > 0.0)
        {
          resume = metadata.GetResumePoint();
          resume.timeInSeconds = rec.resumeTime;
          resume.totalTimeInSeconds = rec.resumeTotal > 0.0 ? rec.resumeTotal : rec.duration;
          resume.type = CBookmark::RESUME;
        }
        metadata.SetResumePoint(resume);
      }
    }
    recording->UpdateMetadata(hasMetadata ? &metadata : nullptr, *client);
  }

  auto syncContext = std::make_shared<std::weak_ptr<CPVRRecordings>>(
      const_cast<CPVRRecordings*>(this)->weak_from_this());
  recording->SetStoreSyncCallback(
      syncContext, [](void* context, const CPVRRecording& changed)
      {
        const auto& ownerRef = *static_cast<std::weak_ptr<CPVRRecordings>*>(context);
        if (const std::shared_ptr<CPVRRecordings> owner = ownerRef.lock())
          owner->SyncFromRecording(changed);
      });

  {
    std::unique_lock lock(m_critSection);
    if (m_store == store)
    {
      const auto it = m_liveRecordings.find(rec.internalId);
      if (it != m_liveRecordings.end())
      {
        if (const std::shared_ptr<CPVRRecording> live = it->second.lock())
          return live;
      }
      m_liveRecordings[rec.internalId] = recording;

      const auto now = std::chrono::steady_clock::now();
      if (m_liveRecordings.size() > 1024 &&
          (m_lastLiveCleanup.time_since_epoch().count() == 0 ||
           now - m_lastLiveCleanup > std::chrono::seconds(10)))
      {
        for (auto liveIt = m_liveRecordings.begin(); liveIt != m_liveRecordings.end();)
        {
          if (liveIt->second.expired())
            liveIt = m_liveRecordings.erase(liveIt);
          else
            ++liveIt;
        }
        m_lastLiveCleanup = now;
      }
    }
  }

  return recording;
}

void CPVRRecordings::SyncFromRecording(const CPVRRecording& recording)
{
  std::unique_lock lock(m_critSection);

  const auto it = m_store->byInternalId.find(recording.RecordingID());
  if (it == m_store->byInternalId.end() || it->second >= m_store->records.size())
    return;

  CPVRRecordingRecord& rec = m_store->records[it->second];
  if (rec.internalId != recording.RecordingID())
    return;

  FillRecordFromRecording(rec, *m_store, recording);
}

void CPVRRecordings::ApplyVideoDatabaseMetadata()
{
  if (m_pendingMetadata.empty())
    return;

  std::map<std::string, CVideoDatabase::VideoFileState> states;
  if (!GetVideoDatabase().GetFileStatesForPathPrefix(CPVRRecordingsPath::PATH_RECORDINGS, states))
    return; // Retry on the next update.

  m_videoDbPathHashes.clear();
  m_videoDbPathHashes.reserve(states.size());
  for (const auto& [path, _] : states)
    m_videoDbPathHashes.insert(HashBytes(path));
  m_videoDbPathsLoaded = true;

  if (!states.empty())
  {
    std::unordered_map<int, std::pair<bool, bool>> clientCapabilities;
    std::array<std::unordered_map<std::string_view, bool, StringHash, StringEqual>, 4>
        directoryHasState;
    for (const uint32_t index : m_pendingMetadata)
    {
      if (index >= m_store->records.size())
        continue;

      CPVRRecordingRecord& rec = m_store->records[index];
      if (rec.internalId == 0)
        continue;

      // Most recordings have no video database state; avoid constructing the full record
      // path unless the record's directory contains at least one database path.
      auto& directoryCache = directoryHasState[(rec.deleted ? 2 : 0) + (rec.radio ? 1 : 0)];
      auto [dirIt, inserted] = directoryCache.try_emplace(rec.directory, false);
      if (inserted)
      {
        std::string prefix = rec.deleted ? (rec.radio ? CPVRRecordingsPath::PATH_DELETED_RADIO_RECORDINGS
                                                      : CPVRRecordingsPath::PATH_DELETED_TV_RECORDINGS)
                                         : (rec.radio ? CPVRRecordingsPath::PATH_ACTIVE_RADIO_RECORDINGS
                                                      : CPVRRecordingsPath::PATH_ACTIVE_TV_RECORDINGS);
        prefix += CPVRRecordingsPath::EncodeDirectoryPath(rec.directory);
        const auto stateIt = states.lower_bound(prefix);
        dirIt->second = stateIt != states.end() && StringUtils::StartsWith(stateIt->first, prefix);
      }
      if (!dirIt->second)
        continue;

      const auto stateIt = states.find(BuildRecordPath(rec));
      if (stateIt == states.end())
        continue;

      auto capsIt = clientCapabilities.find(rec.clientId);
      if (capsIt == clientCapabilities.end())
      {
        bool bPlayCount = false;
        bool bLastPlayed = false;
        if (const std::shared_ptr<CPVRClient> client =
                CServiceBroker::GetPVRManager().GetClient(rec.clientId))
        {
          bPlayCount = client->GetClientCapabilities().SupportsRecordingsPlayCount();
          bLastPlayed = client->GetClientCapabilities().SupportsRecordingsLastPlayedPosition();
        }
        capsIt = clientCapabilities.emplace(rec.clientId, std::make_pair(bPlayCount, bLastPlayed))
                     .first;
      }

      const CVideoDatabase::VideoFileState& state = stateIt->second;
      const bool bSupportsPlayCount = capsIt->second.first;
      const bool bSupportsLastPlayed = capsIt->second.second;
      if (!bSupportsPlayCount)
        rec.playCount = state.playCount;
      if (!bSupportsLastPlayed)
      {
        rec.resumeTime = state.resumePoint.timeInSeconds;
        rec.resumeTotal = state.resumePoint.totalTimeInSeconds;
      }

      const auto liveIt = m_liveRecordings.find(rec.internalId);
      if (liveIt != m_liveRecordings.end())
      {
        if (const std::shared_ptr<CPVRRecording> live = liveIt->second.lock())
        {
          if (!bSupportsPlayCount)
            live->SetLocalPlayCount(rec.playCount);
          if (!bSupportsLastPlayed)
            live->CVideoInfoTag::SetResumePoint(state.resumePoint);
        }
      }
    }
  }

  m_pendingMetadata.clear();
}

CDateTime CPVRRecordings::View::RecordingTimeAsUTC() const
{
  return UtcSecondsToDateTime(m_recordingTimeUtc);
}

CDateTime CPVRRecordings::View::RecordingTimeAsLocalTime() const
{
  CDateTime ret;
  ret.SetFromUTCDateTime(RecordingTimeAsUTC());
  return ret;
}

CBookmark CPVRRecordings::View::GetLocalResumePoint() const
{
  CBookmark bookmark;
  if (m_resumeTime > 0.0)
  {
    bookmark.timeInSeconds = m_resumeTime;
    bookmark.totalTimeInSeconds = m_resumeTotal > 0.0 ? m_resumeTotal : m_duration;
    bookmark.type = CBookmark::RESUME;
  }
  return bookmark;
}

std::shared_ptr<CPVRRecording> CPVRRecordings::View::Materialize() const
{
  const std::shared_ptr<CPVRRecordings> owner = m_owner.lock();
  if (!owner || !m_store)
    return {};

  std::shared_ptr<CPVRRecording> recording = owner->Materialize(m_index);
  if (!recording || recording->RecordingID() != m_recordingId ||
      recording->ClientID() != m_clientId)
    return {};

  return recording;
}

CPVRRecordings::View CPVRRecordings::Listing::Get(size_t i) const
{
  View view;
  const std::shared_ptr<CPVRRecordings> owner = m_owner.lock();
  if (!owner || !m_store || i >= m_indices.size())
    return view;

  std::unique_lock lock(owner->m_critSection);
  const uint32_t index = m_indices[i];
  if (index >= m_store->records.size())
    return view;

  const CPVRRecordingRecord& rec = m_store->records[index];

  view.m_store = m_store;
  view.m_owner = m_owner;
  view.m_index = index;
  view.m_clientId = rec.clientId;
  view.m_clientProviderUid = rec.clientProviderUid;
  view.m_recordingId = rec.internalId;
  view.m_bRadio = rec.radio;
  view.m_bDeleted = rec.deleted;
  view.m_playCount = rec.playCount;
  view.m_duration = rec.duration;
  view.m_year = rec.year;
  view.m_season = rec.season;
  view.m_episode = rec.episode;
  view.m_sizeInBytes = rec.sizeInBytes;
  view.m_recordingTimeUtc = rec.recordingTimeUtc;
  view.m_resumeTime = rec.resumeTime;
  view.m_resumeTotal = rec.resumeTotal;
  view.m_directory = rec.directory;
  view.m_title = rec.title;
  view.m_channelName = rec.channelName;
  return view;
}

void CPVRRecordings::Listing::ForEach(
    const std::function<bool(size_t i, const View& view)>& func) const
{
  const std::shared_ptr<CPVRRecordings> owner = m_owner.lock();
  if (!owner || !m_store)
    return;

  std::unique_lock lock(owner->m_critSection);

  View view;
  view.m_store = m_store;
  view.m_owner = m_owner;

  for (size_t i = 0; i < m_indices.size(); ++i)
  {
    const uint32_t index = m_indices[i];
    if (index >= m_store->records.size())
      continue;

    const CPVRRecordingRecord& rec = m_store->records[index];
    if (rec.internalId == 0)
      continue;

    view.m_index = index;
    view.m_clientId = rec.clientId;
    view.m_clientProviderUid = rec.clientProviderUid;
    view.m_recordingId = rec.internalId;
    view.m_bRadio = rec.radio;
    view.m_bDeleted = rec.deleted;
    view.m_playCount = rec.playCount;
    view.m_duration = rec.duration;
    view.m_year = rec.year;
    view.m_season = rec.season;
    view.m_episode = rec.episode;
    view.m_sizeInBytes = rec.sizeInBytes;
    view.m_recordingTimeUtc = rec.recordingTimeUtc;
    view.m_resumeTime = rec.resumeTime;
    view.m_resumeTotal = rec.resumeTotal;
    view.m_directory = rec.directory;
    view.m_title = rec.title;
    view.m_channelName = rec.channelName;

    if (!func(i, view))
      break;
  }
}

std::shared_ptr<CPVRRecording> CPVRRecordings::Listing::Materialize(size_t i) const
{
  const std::shared_ptr<CPVRRecordings> owner = m_owner.lock();
  if (!owner || !m_store || i >= m_indices.size())
    return {};

  std::shared_ptr<CPVRRecording> recording = owner->Materialize(m_indices[i]);
  if (!recording || recording->RecordingID() != m_internalIds[i])
    return {};

  return recording;
}

int CPVRRecordings::CleanupCachedImages()
{
  static const std::vector<PVRImagePattern> urlPatterns = {
      {CPVRRecording::IMAGE_OWNER_PATTERN,
       ""}, // client-supplied icon, thumbnail, fanart, parental rating icon
      {"video", "pvr://recordings/"}, // kodi-generated video thumbnail
  };

  CPVRCachedImages cachedImages;
  const std::vector<PVRImageEntry> entries = cachedImages.GetImages(urlPatterns);
  if (entries.empty())
    return 0;

  std::unordered_set<std::string, StringHash, StringEqual> unusedUrls;
  for (const auto& entry : entries)
    unusedUrls.insert(entry.url);

  {
    std::unique_lock lock(m_critSection);

    const auto eraseIfUnused = [&unusedUrls](std::string_view url)
    {
      if (!url.empty())
      {
        const auto it = unusedUrls.find(url);
        if (it != unusedUrls.end())
          unusedUrls.erase(it);
      }
    };

    for (const CPVRRecordingRecord& rec : m_store->records)
    {
      if (rec.internalId == 0)
        continue;

      eraseIfUnused(rec.iconPath);
      eraseIfUnused(rec.thumbnailPath);
      eraseIfUnused(rec.fanartPath);
      eraseIfUnused(rec.parentalRatingIconPath);
      if (!unusedUrls.empty())
        eraseIfUnused(BuildRecordPath(rec));

      if (unusedUrls.empty())
        break;
    }
  }

  std::vector<PVRImageEntry> staleEntries;
  for (const auto& entry : entries)
  {
    if (unusedUrls.contains(entry.url))
      staleEntries.push_back(entry);
  }

  return cachedImages.ClearImages(staleEntries);
}
