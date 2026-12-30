/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "XBDateTime.h"
#include "threads/CriticalSection.h"
#include "video/Bookmark.h"
#include "video/VideoInfoTag.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

class CVideoDatabase;

namespace PVR
{
class CPVRClient;
class CPVREpgInfoTag;
class CPVRRecording;
class CPVRRecordingsPath;

struct CPVRRecordingStore;

class CPVRRecordings : public std::enable_shared_from_this<CPVRRecordings>
{
public:
  /*!
   * @brief Lightweight view of a recording, for listing without materializing a
   *        CPVRRecording object. The referenced strings stay valid as long as the
   *        view (and the listing/store it came from) is alive.
   */
  class View
  {
  public:
    int ClientID() const { return m_clientId; }
    int ClientProviderUid() const { return m_clientProviderUid; }
    bool IsRadio() const { return m_bRadio; }
    bool IsDeleted() const { return m_bDeleted; }
    unsigned int RecordingID() const { return m_recordingId; }
    const std::string_view& Directory() const { return m_directory; }
    const std::string_view& Title() const { return m_title; }
    const std::string_view& ChannelName() const { return m_channelName; }
    int GetPlayCount() const { return m_playCount; }
    int GetDuration() const { return m_duration; }
    int GetYear() const { return m_year; }
    int GetSeason() const { return m_season; }
    int GetEpisode() const { return m_episode; }
    int64_t GetSizeInBytes() const { return m_sizeInBytes; }
    CDateTime RecordingTimeAsUTC() const;
    CDateTime RecordingTimeAsLocalTime() const;
    CBookmark GetLocalResumePoint() const;

    /*!
     * @brief Materialize the recording into a CPVRRecording object.
     * @return The recording object.
     */
    std::shared_ptr<CPVRRecording> Materialize() const;

  private:
    friend class CPVRRecordings;
    friend class Listing;

    std::shared_ptr<const CPVRRecordingStore> m_store;
    std::weak_ptr<CPVRRecordings> m_owner;
    uint32_t m_index{0};
    int m_clientId{-1};
    int m_clientProviderUid{-1};
    unsigned int m_recordingId{0};
    bool m_bRadio{false};
    bool m_bDeleted{false};
    int m_playCount{0};
    int m_duration{0};
    int m_year{0};
    int m_season{-1};
    int m_episode{-1};
    int64_t m_sizeInBytes{0};
    int64_t m_recordingTimeUtc{0};
    double m_resumeTime{0.0};
    double m_resumeTotal{0.0};
    std::string_view m_directory;
    std::string_view m_title;
    std::string_view m_channelName;
  };

  /*!
   * @brief Snapshot of the recording indexes, used to iterate recordings with View objects
   *        while the store may be updated concurrently.
   */
  class Listing
  {
  public:
    size_t Size() const { return m_indices.size(); }
    bool IsValid() const { return !m_owner.expired() && m_store != nullptr; }
    View Get(size_t i) const;
    std::shared_ptr<CPVRRecording> Materialize(size_t i) const;

    /*!
     * @brief Iterate the listing while holding the recordings lock once. The view is reused
     *        between iterations. Return false from the callback to stop iterating.
     */
    void ForEach(const std::function<bool(size_t i, const View& view)>& func) const;

  private:
    friend class CPVRRecordings;
    std::shared_ptr<const CPVRRecordingStore> m_store;
    std::weak_ptr<CPVRRecordings> m_owner;
    std::vector<uint32_t> m_indices;
    std::vector<uint32_t> m_internalIds;
  };

  CPVRRecordings();
  virtual ~CPVRRecordings();

  /*!
   * @brief Update all recordings from the given PVR clients.
   * @param clients The PVR clients data should be loaded for. Leave empty for all clients.
   * @return True on success, false otherwise.
   */
  bool Update(const std::vector<std::shared_ptr<CPVRClient>>& clients);

  /*!
   * @brief unload all recordings.
   */
  void Unload();

  /*!
   * @brief Update data with recordings from the given clients, sync with local data.
   * @param clients The clients to fetch data from. Leave empty to fetch data from all created clients.
   * @return True on success, false otherwise.
   */
  bool UpdateFromClients(const std::vector<std::shared_ptr<CPVRClient>>& clients);

  /*!
   * @brief client has delivered a new/updated recording.
   * @param tag The recording
   * @param client The client the recording belongs to.
   */
  void UpdateFromClient(const std::shared_ptr<CPVRRecording>& tag, const CPVRClient& client);

  /*!
   * @brief refresh the size of any in progress recordings from the clients.
   */
  void UpdateInProgressSize();

  int GetNumTVRecordings() const;
  bool HasDeletedTVRecordings() const;
  int GetNumRadioRecordings() const;
  bool HasDeletedRadioRecordings() const;

  /*!
   * @brief Set a recording's watched state
   * @param recording The recording
   * @param bWatched True to set watched, false to set unwatched state
   * @return True on success, false otherwise
   */
  bool MarkWatched(const std::shared_ptr<CPVRRecording>& recording, bool bWatched);

  /*!
   * @brief Reset a recording's resume point, if any
   * @param recording The recording
   * @return True on success, false otherwise
   */
  bool ResetResumePoint(const std::shared_ptr<CPVRRecording>& recording);

  /*!
   * @brief Delete a recording in the backend, cleanup db enries.
   * @param recording The recording
   * @return True on success, false otherwise
   */
  bool DeleteRecording(const std::shared_ptr<CPVRRecording>& recording);

  /*!
   * @brief Get a list of all recordings
   * @return the list of all recordings
   */
  std::vector<std::shared_ptr<CPVRRecording>> GetAll() const;

  /*!
   * @brief Get a lightweight listing of all recordings, avoiding materializing
   *        CPVRRecording objects for every recording.
   * @return The listing.
   */
  std::shared_ptr<const Listing> GetListing() const;

  std::shared_ptr<CPVRRecording> GetByPath(const std::string& path) const;
  std::shared_ptr<CPVRRecording> GetById(int iClientId, const std::string& strRecordingId) const;
  std::shared_ptr<CPVRRecording> GetById(unsigned int iId) const;

  /*!
   * @brief Check whether at least one recording is offered by the given provider.
   * @param isRadio Check radio or TV recordings.
   * @param clientId The clientId to check.
   * @param providerId The providerId to check.
   * @return True, if at least one matching recording is offered by the provider, false otherwise.
   */
  bool HasRecordingForProvider(bool isRadio, int clientId, int providerId) const;

  /*!
   * @brief Get the total count of recordings offered by the given provider.
   * @param isRadio Check radio or TV recordings.
   * @param clientId The clientId of the provider.
   * @param providerId The providerId.
   * @return The total count of matching recordings.
   */
  unsigned int GetRecordingCountByProvider(bool isRadio, int clientId, int providerId) const;

  /*!
   * @brief Get the recording for the given epg tag, if any.
   * @param epgTag The epg tag.
   * @return The requested recording, or an empty recordingptr if none was found.
   */
  std::shared_ptr<CPVRRecording> GetRecordingForEpgTag(
      const std::shared_ptr<const CPVREpgInfoTag>& epgTag) const;

  /*!
   * @brief Erase stale texture db entries and image files.
   * @return number of cleaned up images.
   */
  int CleanupCachedImages();

private:
  /*!
   * @brief Get/Open the video database.
   * @return A reference to the video database.
   */
  CVideoDatabase& GetVideoDatabase() const;

  /*!
   * @brief Get the video database metadata for the given recording.
   * On first access to a recording's folder the metadata of all recordings in that folder is
   * obtained and cached, to not query the video database once per recording.
   * @param fileNameAndPath The path of the recording.
   * @param metadata Filled with the recording's metadata when found.
   * @return True if the recording is known to the video database, false otherwise.
   */
  bool GetVideoDatabaseMetadata(const std::string& fileNameAndPath,
                                CVideoInfoTag& metadata) const;

  /*!
   * @brief Materialize the recording at the given store index.
   * @param iIndex The store index.
   * @return The recording object, or nullptr if the index is invalid.
   */
  std::shared_ptr<CPVRRecording> Materialize(uint32_t iIndex) const;

  /*!
   * @brief Synchronize the compact store record from a materialized recording object.
   * @param recording The recording object.
   */
  void SyncFromRecording(const CPVRRecording& recording);

  /*!
   * @brief Apply metadata from the video database to the compact store records.
   */
  void ApplyVideoDatabaseMetadata();

  void ClearVideoDatabaseMetadata() const;

  /*!
   * @brief Set a recording's play count
   * @param recording The recording
   * @param count The new play count
   * @return True on success, false otherwise
   */
  bool SetRecordingsPlayCount(const std::shared_ptr<CPVRRecording>& recording, int count);

  /*!
   * @brief Increment a recording's play count
   * @param recording The recording
   * @return True on success, false otherwise
   */
  bool IncrementRecordingsPlayCount(const std::shared_ptr<CPVRRecording>& recording);

  /*!
   * @brief special value for parameter count of method ChangeRecordingsPlayCount
   */
  static const int INCREMENT_PLAY_COUNT = -1;

  /*!
   * @brief change the play count of the given recording
   * @param recording The recording
   * @param count The new play count or INCREMENT_PLAY_COUNT to denote that the current play count is to be incremented by one
   * @return true if the play count was changed successfully
   */
  bool ChangeRecordingsPlayCount(const std::shared_ptr<CPVRRecording>& recording, int count);

  mutable CCriticalSection m_critSection;
  bool m_bIsUpdating = false;
  std::shared_ptr<CPVRRecordingStore> m_store;
  // store indices of newly added recordings waiting for video database metadata
  std::vector<uint32_t> m_pendingMetadata;
  mutable std::map<unsigned int, std::weak_ptr<CPVRRecording>> m_liveRecordings;
  unsigned int m_iLastId = 0;
  mutable std::unique_ptr<CVideoDatabase> m_database;
  // video database metadata of the recordings, by folder, then by file name
  mutable std::map<std::string, std::map<std::string, CVideoInfoTag>> m_videoDatabaseMetadata;
  mutable std::unordered_set<uint64_t> m_videoDbPathHashes;
  mutable bool m_videoDbPathsLoaded{false};
  mutable std::chrono::steady_clock::time_point m_lastLiveCleanup;
  std::chrono::steady_clock::time_point m_lastInProgressSizeUpdate;
  bool m_bDeletedTVRecordings = false;
  bool m_bDeletedRadioRecordings = false;
  unsigned int m_iTVRecordings = 0;
  unsigned int m_iRadioRecordings = 0;
};
} // namespace PVR
