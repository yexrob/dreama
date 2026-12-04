package com.limelight.local.library

import androidx.room.Dao
import androidx.room.Entity
import androidx.room.Index
import androidx.room.PrimaryKey
import androidx.room.Query
import androidx.room.Transaction
import androidx.room.Upsert
import androidx.room.migration.Migration
import androidx.sqlite.db.SupportSQLiteDatabase
import com.limelight.local.privacy.PRIVACY_EXCLUDED_SOURCES_SQL
import kotlinx.coroutines.flow.Flow

enum class MatchState {
    PENDING,
    MATCHED,
    UNMATCHED,
    OTHER,
}

enum class MatchSource {
    NFO,
    TMDB,
    PLUGIN,
    USER,
    NONE,
}

enum class TitleKind {
    MOVIE,
    SERIES,
}

object HomeRowIds {
    const val UP_NEXT = "upnext"
    const val RECENT = "recent"
    const val MOVIES = "movies"
    const val SERIES = "series"
    const val FAVORITES = "favorites"
    const val OTHER = "other"

    fun sourceShelf(sourceId: String, shelfId: String): String = "src:$sourceId:$shelfId"
    fun sourcePrefix(sourceId: String): String = "src:$sourceId:"

    /** Default home row order and enabled flags from `design-opus/ux-spec.md` §3.8.2. */
    fun defaultBuiltInRows(): List<HomeRowEntity> = listOf(
        HomeRowEntity(rowId = UP_NEXT, position = 0, enabled = true),
        HomeRowEntity(rowId = RECENT, position = 1, enabled = true),
        HomeRowEntity(rowId = MOVIES, position = 2, enabled = true),
        HomeRowEntity(rowId = SERIES, position = 3, enabled = true),
        HomeRowEntity(rowId = FAVORITES, position = 4, enabled = true),
        HomeRowEntity(rowId = OTHER, position = 5, enabled = false),
    )
}

/**
 * One indexed media file discovered in a local folder, WebDAV share, or future library source.
 * Keyed by `(sourceId, itemId)` matching `watch_progress`.
 */
@Entity(
    tableName = "library_files",
    primaryKeys = ["sourceId", "itemId"],
    indices = [
        Index(value = ["titleKey"]),
        Index(value = ["sourceId", "folderPath"]),
        Index(value = ["matchState"]),
    ],
)
data class LibraryFileEntity(
    val sourceId: String,
    val itemId: String,
    val folderPath: String,
    val fileName: String,
    val sizeBytes: Long,
    val modifiedAt: Long,
    val etag: String? = null,
    val durationMs: Long? = null,
    val height: Int? = null,
    val hdr: String? = null,
    val codec: String? = null,
    val parsedTitle: String,
    val parsedAltTitle: String? = null,
    val parsedYear: Int? = null,
    /** [GuessKind.name]: MOVIE / EPISODE / UNKNOWN / OTHER. */
    val guessKind: String,
    val edition: String? = null,
    val part: Int? = null,
    val titleKey: String? = null,
    val season: Int? = null,
    val episode: Int? = null,
    val episodeEnd: Int? = null,
    /** [MatchState.name]: PENDING / MATCHED / UNMATCHED / OTHER. */
    val matchState: String,
    /** [MatchSource.name]: NFO / TMDB / PLUGIN / USER / NONE. */
    val matchSource: String,
    val confidence: Float,
    val locked: Boolean,
    val firstSeenAt: Long,
    val lastSeenAt: Long,
    val missingSince: Long? = null,
)

/**
 * One deduplicated movie or series work in the merged library.
 */
@Entity(
    tableName = "titles",
    indices = [
        Index(value = ["kind"]),
    ],
)
data class TitleEntity(
    @PrimaryKey
    val titleKey: String,
    /** [TitleKind.name]: MOVIE / SERIES. */
    val kind: String,
    val tmdbId: String? = null,
    val imdbId: String? = null,
    val title: String,
    val originalTitle: String? = null,
    val year: Int? = null,
    val overview: String? = null,
    val rating: Float? = null,
    val voteCount: Int? = null,
    val runtimeMin: Int? = null,
    /** JSON array of genre strings, e.g. `["科幻","冒险"]`. */
    val genres: String = "[]",
    val posterUrl: String? = null,
    val backdropUrl: String? = null,
    val status: String? = null,
    val seasonCount: Int? = null,
    val language: String,
    val provider: String,
    val fetchedAt: Long,
    val addedAt: Long,
    val lastAddedAt: Long,
)

/**
 * Per-season metadata for a [TitleKind.SERIES] work.
 */
@Entity(
    tableName = "title_seasons",
    primaryKeys = ["titleKey", "season"],
)
data class TitleSeasonEntity(
    val titleKey: String,
    val season: Int,
    val name: String? = null,
    val posterUrl: String? = null,
    val episodeCount: Int? = null,
)

/**
 * Per-episode metadata for a [TitleKind.SERIES] work.
 */
@Entity(
    tableName = "title_episodes",
    primaryKeys = ["titleKey", "season", "episode"],
)
data class TitleEpisodeEntity(
    val titleKey: String,
    val season: Int,
    val episode: Int,
    val name: String? = null,
    val overview: String? = null,
    val stillUrl: String? = null,
    val airDate: String? = null,
    val runtimeMin: Int? = null,
)

/**
 * Ordered cast and crew credits for a work.
 */
@Entity(
    tableName = "title_people",
    primaryKeys = ["titleKey", "ord"],
)
data class TitlePersonEntity(
    val titleKey: String,
    val ord: Int,
    val name: String,
    val role: String? = null,
    val job: String? = null,
    val profileUrl: String? = null,
    val personId: String? = null,
)

/**
 * Per-work user preferences that outlive individual files and survive titleKey merges.
 */
@Entity(tableName = "title_prefs")
data class TitlePrefsEntity(
    @PrimaryKey
    val titleKey: String,
    val favoriteAt: Long? = null,
    /** `"<sourceId>/<itemId>"` for preferred movie version. */
    val preferredFile: String? = null,
    /** Preferred source id for multi-source series. */
    val preferredSourceId: String? = null,
    val upNextDismissedAt: Long? = null,
)

/**
 * Ordered and toggleable home wall rows.
 */
@Entity(tableName = "home_rows")
data class HomeRowEntity(
    @PrimaryKey
    val rowId: String,
    val position: Int,
    val enabled: Boolean,
)

/**
 * Per-source scan bookkeeping (initial scan completion, last success/attempt timestamps,
 * and last sanitized diagnostic error) persisted in Room for P2+ library scanning.
 */
@Entity(tableName = "library_sources")
data class LibrarySourceEntity(
    @PrimaryKey
    val sourceId: String,
    /** Epoch ms when the source first completed an initial scan, or `null` before then. */
    val firstScanDoneAt: Long? = null,
    /** Epoch ms of the most recent successful scan (used for the 6-hour foreground cooldown). */
    val lastSuccessAt: Long? = null,
    /** Epoch ms of the most recent scan attempt. */
    val lastAttemptAt: Long? = null,
    /** Sanitized diagnostic error from the last failed scan, or `null` when healthy. */
    val lastError: String? = null,
)

/**
 * Per-folder scan metadata persisted in Room:
 * - `sidecarDigest`: SHA-1 digest of sidecars in this folder (and parent show folder for season
 *   subfolders) so adding/modifying `.nfo` or artwork invalidates incremental skip.
 * - `emptySince`: epoch ms when a previously-populated root or large folder first returned an
 *   empty listing; background scans confirm real deletion after 24 hours (while `fullRescan`
 *   bypasses the guard immediately).
 */
@Entity(
    tableName = "library_folders",
    primaryKeys = ["sourceId", "folderPath"],
)
data class LibraryFolderEntity(
    val sourceId: String,
    val folderPath: String,
    val sidecarDigest: String? = null,
    val emptySince: Long? = null,
)

/**
 * Per-(pluginId, fileFingerprint) metadata-plugin miss/failure cache entry (`P7 R3 #1/#2`).
 * Indexed by `(pluginId, expiresAtMs)` for incremental expiry pruning and per-plugin cap eviction.
 */
@Entity(
    tableName = "metadata_plugin_lookup_cache",
    primaryKeys = ["pluginId", "fileFingerprint"],
    indices = [
        Index(value = ["pluginId", "expiresAtMs"]),
    ],
)
data class MetadataPluginLookupCacheEntity(
    val pluginId: String,
    val fileFingerprint: String,
    val expiresAtMs: Long,
    val failureCount: Int,
)

/**
 * Per-plugin cross-scan circuit-breaker backoff state (`10m -> 1h -> 6h`, reset on success).
 */
@Entity(tableName = "metadata_plugin_backoff")
data class MetadataPluginBackoffEntity(
    @PrimaryKey
    val pluginId: String,
    val consecutiveFailures: Int,
    val backoffLevel: Int,
    val backoffUntilMs: Long,
)

/** Lightweight projection of active library files for list/index consumers without pulling every column. */
data class ActiveFileSummary(
    val sourceId: String,
    val itemId: String,
    val titleKey: String?,
    val season: Int?,
    val episode: Int?,
    val height: Int?,
    val firstSeenAt: Long,
)

data class LibraryFileStats(
    val total: Int,
    val matched: Int,
    val unmatched: Int,
    val pending: Int,
)

/** Slim projection for paginated 电影 / 剧集 grids (never pulls overview/genres/etc. on list scroll). */
data class LibraryTitleCardRow(
    val titleKey: String,
    val kind: String,
    val title: String,
    val year: Int?,
    val rating: Float?,
    val voteCount: Int?,
    val posterUrl: String?,
    val lastAddedAt: Long,
    val provider: String = "",
)

/** Per-source active title or other-video count for the 媒体库 source filter modal. */
data class SourceItemCount(
    val sourceId: String,
    val itemCount: Int,
)

/** Lightweight (sourceId, itemId) projection for batch key existence queries. */
data class SourceItemKey(
    val sourceId: String,
    val itemId: String,
)

/** Slim projection for Home 「收藏」 row (covers both merged library works and local plugin favorites). */
data class HomeFavoriteRow(
    val titleKey: String,
    val kind: String,
    val title: String,
    val year: Int?,
    val rating: Float?,
    val voteCount: Int?,
    val posterUrl: String?,
    val backdropUrl: String?,
    val provider: String,
    val lastAddedAt: Long,
    val favoriteAt: Long,
)

@Dao
interface LibraryFileDao {

    @Upsert
    suspend fun upsert(file: LibraryFileEntity)

    @Upsert
    suspend fun upsertAll(files: List<LibraryFileEntity>)

    @Query("SELECT * FROM library_files WHERE sourceId = :sourceId AND itemId = :itemId")
    suspend fun get(sourceId: String, itemId: String): LibraryFileEntity?

    @Query("SELECT * FROM library_files WHERE sourceId = :sourceId ORDER BY folderPath ASC, fileName ASC")
    suspend fun listBySource(sourceId: String): List<LibraryFileEntity>

    @Query("SELECT * FROM library_files WHERE sourceId = :sourceId AND folderPath = :folderPath ORDER BY fileName ASC")
    suspend fun listByFolder(sourceId: String, folderPath: String): List<LibraryFileEntity>

    @Query(
        "SELECT * FROM library_files WHERE titleKey = :titleKey AND missingSince IS NULL " +
            "ORDER BY season ASC, episode ASC, height DESC, sizeBytes DESC",
    )
    suspend fun listActiveByTitleKey(titleKey: String): List<LibraryFileEntity>

    @Query(
        "SELECT * FROM library_files WHERE titleKey = :titleKey AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "ORDER BY season ASC, episode ASC, height DESC, sizeBytes DESC",
    )
    fun observeActiveByTitleKey(titleKey: String): Flow<List<LibraryFileEntity>>

    @Query(
        "SELECT * FROM library_files WHERE titleKey IN (:titleKeys) AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "ORDER BY season ASC, episode ASC, height DESC, sizeBytes DESC",
    )
    suspend fun listActiveByTitleKeys(titleKeys: List<String>): List<LibraryFileEntity>

    @Query(
        "SELECT * FROM library_files WHERE sourceId = :sourceId AND itemId IN (:itemIds) AND missingSince IS NULL",
    )
    suspend fun listActiveBySourceAndItemIds(sourceId: String, itemIds: List<String>): List<LibraryFileEntity>

    @Query(
        "SELECT * FROM library_files WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "ORDER BY firstSeenAt DESC, fileName COLLATE NOCASE ASC, itemId ASC LIMIT :limit",
    )
    suspend fun queryHomeOtherVideos(limit: Int): List<LibraryFileEntity>

    /**
     * Observes active file summaries (slim column projection, bounded by [limit]).
     * UI consumers in P4+ should apply `.distinctUntilChanged()` since Room invalidates on
     * any write to `library_files`.
     */
    @Query(
        "SELECT sourceId, itemId, titleKey, season, episode, height, firstSeenAt " +
            "FROM library_files WHERE missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " ORDER BY firstSeenAt DESC LIMIT :limit",
    )
    fun observeAllActive(limit: Int = DEFAULT_ACTIVE_LIMIT): Flow<List<ActiveFileSummary>>

    /**
     * Observes "Other videos" (`titleKey IS NULL`, bounded by [limit]).
     * UI consumers in P4+ should apply `.distinctUntilChanged()`.
     */
    @Query(
        "SELECT * FROM library_files WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "ORDER BY firstSeenAt DESC LIMIT :limit",
    )
    fun observeOtherVideos(limit: Int = DEFAULT_ACTIVE_LIMIT): Flow<List<LibraryFileEntity>>

    @Query(
        "SELECT COUNT(*) FROM library_files WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR sourceId = :sourceId)",
    )
    fun observeOtherVideoCount(sourceId: String?): Flow<Int>

    @Query(
        "SELECT sourceId AS sourceId, COUNT(*) AS itemCount FROM library_files " +
            "WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " GROUP BY sourceId",
    )
    fun observeOtherVideoCountsBySource(): Flow<List<SourceItemCount>>

    @Query(
        "SELECT * FROM library_files WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR sourceId = :sourceId) " +
            "ORDER BY firstSeenAt DESC, fileName COLLATE NOCASE ASC, itemId ASC LIMIT :limit OFFSET :offset",
    )
    suspend fun queryOtherVideosPageByRecent(sourceId: String?, limit: Int, offset: Int): List<LibraryFileEntity>

    @Query(
        "SELECT * FROM library_files WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR sourceId = :sourceId) " +
            "ORDER BY parsedTitle COLLATE NOCASE ASC, fileName COLLATE NOCASE ASC, itemId ASC LIMIT :limit OFFSET :offset",
    )
    suspend fun queryOtherVideosPageByName(sourceId: String?, limit: Int, offset: Int): List<LibraryFileEntity>

    @Query(
        "SELECT * FROM library_files WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR sourceId = :sourceId) " +
            "ORDER BY CASE WHEN parsedYear IS NULL THEN 1 ELSE 0 END ASC, parsedYear DESC, firstSeenAt DESC, itemId ASC " +
            "LIMIT :limit OFFSET :offset",
    )
    suspend fun queryOtherVideosPageByYear(sourceId: String?, limit: Int, offset: Int): List<LibraryFileEntity>

    @Query(
        "SELECT sourceId, itemId FROM library_files " +
            "WHERE titleKey IS NULL AND missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR sourceId = :sourceId) " +
            "AND itemId IN (:itemIds)",
    )
    suspend fun listExistingOtherVideoKeys(sourceId: String?, itemIds: List<String>): List<SourceItemKey>

    @Query(
        "SELECT titleKey FROM library_files " +
            "WHERE sourceId = :sourceId AND itemId = :itemId AND missingSince IS NULL LIMIT 1",
    )
    suspend fun getTitleKey(sourceId: String, itemId: String): String?

    @Query(
        "UPDATE library_files SET " +
            "durationMs = CASE WHEN :durationMs > 0 THEN :durationMs ELSE durationMs END, " +
            "height = CASE WHEN :height IS NOT NULL AND :height > 0 THEN :height ELSE height END " +
            "WHERE sourceId = :sourceId AND itemId = :itemId AND (" +
            "(:durationMs > 0 AND (durationMs IS NULL OR durationMs != :durationMs)) OR " +
            "(:height IS NOT NULL AND :height > 0 AND (height IS NULL OR height != :height))" +
            ")",
    )
    suspend fun updatePlaybackFacts(sourceId: String, itemId: String, durationMs: Long, height: Int?): Int

    @Query("SELECT DISTINCT folderPath FROM library_files WHERE sourceId = :sourceId AND missingSince IS NULL")
    suspend fun listDistinctActiveFolders(sourceId: String): List<String>

    @Query(
        "UPDATE library_files SET missingSince = :missingSince " +
            "WHERE sourceId = :sourceId AND folderPath = :folderPath AND missingSince IS NULL",
    )
    suspend fun markFolderMissing(sourceId: String, folderPath: String, missingSince: Long): Int

    @Query("SELECT COUNT(*) FROM library_files WHERE sourceId = :sourceId")
    suspend fun countBySource(sourceId: String): Int

    @Query("SELECT COUNT(*) FROM library_files WHERE sourceId = :sourceId AND missingSince IS NULL")
    suspend fun countActiveBySource(sourceId: String): Int

    @Query(
        "SELECT COUNT(*) FROM library_files " +
            "WHERE sourceId = :sourceId AND folderPath = :folderPath AND missingSince IS NULL",
    )
    suspend fun countActiveByFolder(sourceId: String, folderPath: String): Int

    @Query(
        "SELECT COUNT(*) FROM library_files " +
            "WHERE sourceId = :sourceId AND missingSince IS NULL " +
            "AND (folderPath = :folderPath OR SUBSTR(folderPath, 1, LENGTH(:folderPrefix)) = :folderPrefix)",
    )
    suspend fun countActiveInSubtree(sourceId: String, folderPath: String, folderPrefix: String): Int

    @Query(
        "SELECT * FROM library_files WHERE matchState = :matchState AND missingSince IS NULL " +
            "ORDER BY firstSeenAt ASC",
    )
    suspend fun listActiveByMatchState(matchState: String): List<LibraryFileEntity>

    @Query("SELECT DISTINCT sourceId FROM library_files WHERE matchState = 'PENDING' AND missingSince IS NULL")
    suspend fun listDistinctPendingSources(): List<String>

    @Query(
        "SELECT * FROM library_files WHERE sourceId = :sourceId AND matchState = 'PENDING' AND missingSince IS NULL " +
            "ORDER BY firstSeenAt ASC",
    )
    suspend fun listActivePendingBySource(sourceId: String): List<LibraryFileEntity>

    @Query("SELECT COUNT(*) FROM library_files WHERE matchState = 'PENDING' AND missingSince IS NULL")
    fun observePendingCount(): Flow<Int>

    @Query(
        "SELECT * FROM library_files WHERE missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " AND " +
            "(matchState = 'UNMATCHED' OR (matchState = 'OTHER' AND NOT (locked = 1 AND matchSource = 'USER'))) " +
            "ORDER BY firstSeenAt DESC",
    )
    fun observeUnmatchedForSettings(): Flow<List<LibraryFileEntity>>

    @Query(
        "SELECT * FROM library_files WHERE sourceId = :sourceId AND titleKey = :titleKey " +
            "AND locked = 0 AND missingSince IS NULL ORDER BY fileName ASC",
    )
    suspend fun listSameSourceUnlockedByTitleKey(sourceId: String, titleKey: String): List<LibraryFileEntity>

    @Query(
        "SELECT COUNT(*) AS total, " +
            "COALESCE(SUM(CASE WHEN matchState = 'MATCHED' THEN 1 ELSE 0 END), 0) AS matched, " +
            "COALESCE(SUM(CASE WHEN matchState = 'UNMATCHED' OR (matchState = 'OTHER' AND NOT (locked = 1 AND matchSource = 'USER')) THEN 1 ELSE 0 END), 0) AS unmatched, " +
            "COALESCE(SUM(CASE WHEN matchState = 'PENDING' THEN 1 ELSE 0 END), 0) AS pending " +
            "FROM library_files WHERE missingSince IS NULL AND sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL,
    )
    fun observeStats(): Flow<LibraryFileStats>

    @Query(
        "UPDATE library_files SET missingSince = :missingSince " +
            "WHERE sourceId = :sourceId AND itemId = :itemId AND missingSince IS NULL",
    )
    suspend fun markMissing(sourceId: String, itemId: String, missingSince: Long)

    @Query(
        "UPDATE library_files SET missingSince = NULL, lastSeenAt = :lastSeenAt " +
            "WHERE sourceId = :sourceId AND itemId = :itemId",
    )
    suspend fun clearMissing(sourceId: String, itemId: String, lastSeenAt: Long)

    @Query("DELETE FROM library_files WHERE missingSince IS NOT NULL AND missingSince < :cutoffMs")
    suspend fun deleteMissingOlderThan(cutoffMs: Long): Int

    @Query("DELETE FROM library_files WHERE sourceId = :sourceId")
    suspend fun deleteBySource(sourceId: String): Int

    companion object {
        const val DEFAULT_ACTIVE_LIMIT = 5_000
    }
}

@Dao
interface TitleDao {

    @Upsert
    suspend fun upsert(title: TitleEntity)

    @Upsert
    suspend fun upsertAll(titles: List<TitleEntity>)

    @Query("SELECT * FROM titles WHERE titleKey = :titleKey")
    suspend fun get(titleKey: String): TitleEntity?

    @Query("SELECT * FROM titles WHERE titleKey = :titleKey")
    fun observe(titleKey: String): Flow<TitleEntity?>

    @Query("SELECT * FROM titles WHERE titleKey IN (:titleKeys)")
    suspend fun listByKeys(titleKeys: List<String>): List<TitleEntity>

    @Query(
        "SELECT COUNT(*) FROM titles t " +
            "WHERE EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ")",
    )
    fun observeActiveWorkTotalCount(): Flow<Int>

    @Query(
        "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t " +
            "WHERE EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "ORDER BY t.lastAddedAt DESC, t.title COLLATE NOCASE ASC, t.titleKey ASC LIMIT :limit",
    )
    suspend fun queryHomeRecentTitles(limit: Int): List<LibraryTitleCardRow>

    @Query(
        "SELECT t.titleKey FROM titles t WHERE t.titleKey IN (:titleKeys) " +
            "AND EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ")",
    )
    suspend fun listExistingRecentTitleKeys(titleKeys: List<String>): List<String>

    /**
     * Home 「电影」 row (§3.11.1): merged movies excluding watched movies, newest added first.
     * Multi-version movies are judged in a single O(W) pass by their latest `watch_progress` entry
     * (`MAX(updatedAt * 2 + isWatched)`).
     */
    @Query(
        "WITH watched_movies AS (" +
            "SELECT f.titleKey " +
            "FROM library_files f " +
            "INNER JOIN watch_progress wp ON wp.sourceId = f.sourceId AND wp.itemId = f.itemId " +
            "WHERE f.titleKey IS NOT NULL AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "GROUP BY f.titleKey " +
            "HAVING (MAX(wp.updatedAt * 2 + (" +
            "CASE WHEN wp.durationMs > 0 AND wp.positionMs > 0 " +
            "AND (wp.positionMs >= wp.durationMs OR (wp.positionMs >= 30000 AND (wp.durationMs - wp.positionMs) < MAX(60000, wp.durationMs / 20))) " +
            "THEN 1 ELSE 0 END" +
            ")) % 2) = 1" +
            ") " +
            "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t " +
            "LEFT JOIN watched_movies wm ON wm.titleKey = t.titleKey " +
            "WHERE t.kind = 'MOVIE' " +
            "AND wm.titleKey IS NULL " +
            "AND EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "ORDER BY t.lastAddedAt DESC, t.title COLLATE NOCASE ASC, t.titleKey ASC LIMIT :limit",
    )
    suspend fun queryHomeUnwatchedMovies(limit: Int): List<LibraryTitleCardRow>

    @Query(
        "WITH watched_movies AS (" +
            "SELECT f.titleKey " +
            "FROM library_files f " +
            "INNER JOIN watch_progress wp ON wp.sourceId = f.sourceId AND wp.itemId = f.itemId " +
            "WHERE f.titleKey IN (:titleKeys) AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "GROUP BY f.titleKey " +
            "HAVING (MAX(wp.updatedAt * 2 + (" +
            "CASE WHEN wp.durationMs > 0 AND wp.positionMs > 0 " +
            "AND (wp.positionMs >= wp.durationMs OR (wp.positionMs >= 30000 AND (wp.durationMs - wp.positionMs) < MAX(60000, wp.durationMs / 20))) " +
            "THEN 1 ELSE 0 END" +
            ")) % 2) = 1" +
            ") " +
            "SELECT t.titleKey FROM titles t " +
            "LEFT JOIN watched_movies wm ON wm.titleKey = t.titleKey " +
            "WHERE t.kind = 'MOVIE' AND t.titleKey IN (:titleKeys) " +
            "AND wm.titleKey IS NULL " +
            "AND EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ")",
    )
    suspend fun listExistingUnwatchedMovieKeys(titleKeys: List<String>): List<String>

    /**
     * Home 「剧集」 row (§3.11.1): merged series with at least one unwatched episode slot, newest added first.
     * Aggregates per `(titleKey, season, episode)` slot in strictly linear O(N) GROUP BY passes
     * (zero self-joins, zero O(E^2) correlated subqueries) and judges multi-version slots by latest `updatedAt`.
     */
    @Query(
        "WITH series_has_regular AS (" +
            "SELECT f.titleKey " +
            "FROM library_files f " +
            "INNER JOIN titles t ON t.titleKey = f.titleKey AND t.kind = 'SERIES' " +
            "WHERE f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " AND COALESCE(f.season, 1) > 0 " +
            "GROUP BY f.titleKey" +
            "), " +
            "watched_slots AS (" +
            "SELECT f.titleKey, COALESCE(f.season, 1) AS effSeason, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN f.episode ELSE -1 END AS effEpisode, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN '' ELSE f.sourceId || char(0) || f.itemId END AS unnumberedKey " +
            "FROM library_files f " +
            "INNER JOIN watch_progress wp ON wp.sourceId = f.sourceId AND wp.itemId = f.itemId " +
            "WHERE f.titleKey IS NOT NULL AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "GROUP BY f.titleKey, effSeason, effEpisode, unnumberedKey " +
            "HAVING (MAX(wp.updatedAt * 2 + (" +
            "CASE WHEN wp.durationMs > 0 AND wp.positionMs > 0 " +
            "AND (wp.positionMs >= wp.durationMs OR (wp.positionMs >= 30000 AND (wp.durationMs - wp.positionMs) < MAX(60000, wp.durationMs / 20))) " +
            "THEN 1 ELSE 0 END" +
            ")) % 2) = 1" +
            "), " +
            "eligible_slots AS (" +
            "SELECT f.titleKey, COALESCE(f.season, 1) AS effSeason, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN f.episode ELSE -1 END AS effEpisode, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN '' ELSE f.sourceId || char(0) || f.itemId END AS unnumberedKey " +
            "FROM library_files f " +
            "INNER JOIN titles t ON t.titleKey = f.titleKey AND t.kind = 'SERIES' " +
            "LEFT JOIN series_has_regular r ON r.titleKey = f.titleKey " +
            "WHERE f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (COALESCE(f.season, 1) > 0 OR r.titleKey IS NULL) " +
            "GROUP BY f.titleKey, effSeason, effEpisode, unnumberedKey" +
            "), " +
            "unwatched_series AS (" +
            "SELECT e.titleKey " +
            "FROM eligible_slots e " +
            "LEFT JOIN watched_slots w ON w.titleKey = e.titleKey " +
            "AND w.effSeason = e.effSeason AND w.effEpisode = e.effEpisode AND w.unnumberedKey = e.unnumberedKey " +
            "GROUP BY e.titleKey " +
            "HAVING COUNT(*) > COUNT(w.titleKey)" +
            ") " +
            "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t " +
            "INNER JOIN unwatched_series u ON u.titleKey = t.titleKey " +
            "ORDER BY t.lastAddedAt DESC, t.title COLLATE NOCASE ASC, t.titleKey ASC LIMIT :limit",
    )
    suspend fun queryHomeUnwatchedSeries(limit: Int): List<LibraryTitleCardRow>

    @Query(
        "WITH series_has_regular AS (" +
            "SELECT f.titleKey " +
            "FROM library_files f " +
            "WHERE f.titleKey IN (:titleKeys) AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " AND COALESCE(f.season, 1) > 0 " +
            "GROUP BY f.titleKey" +
            "), " +
            "watched_slots AS (" +
            "SELECT f.titleKey, COALESCE(f.season, 1) AS effSeason, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN f.episode ELSE -1 END AS effEpisode, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN '' ELSE f.sourceId || char(0) || f.itemId END AS unnumberedKey " +
            "FROM library_files f " +
            "INNER JOIN watch_progress wp ON wp.sourceId = f.sourceId AND wp.itemId = f.itemId " +
            "WHERE f.titleKey IN (:titleKeys) AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "GROUP BY f.titleKey, effSeason, effEpisode, unnumberedKey " +
            "HAVING (MAX(wp.updatedAt * 2 + (" +
            "CASE WHEN wp.durationMs > 0 AND wp.positionMs > 0 " +
            "AND (wp.positionMs >= wp.durationMs OR (wp.positionMs >= 30000 AND (wp.durationMs - wp.positionMs) < MAX(60000, wp.durationMs / 20))) " +
            "THEN 1 ELSE 0 END" +
            ")) % 2) = 1" +
            "), " +
            "eligible_slots AS (" +
            "SELECT f.titleKey, COALESCE(f.season, 1) AS effSeason, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN f.episode ELSE -1 END AS effEpisode, " +
            "CASE WHEN f.episode IS NOT NULL AND f.episode > 0 THEN '' ELSE f.sourceId || char(0) || f.itemId END AS unnumberedKey " +
            "FROM library_files f " +
            "INNER JOIN titles t ON t.titleKey = f.titleKey AND t.kind = 'SERIES' " +
            "LEFT JOIN series_has_regular r ON r.titleKey = f.titleKey " +
            "WHERE f.titleKey IN (:titleKeys) AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (COALESCE(f.season, 1) > 0 OR r.titleKey IS NULL) " +
            "GROUP BY f.titleKey, effSeason, effEpisode, unnumberedKey" +
            ") " +
            "SELECT e.titleKey " +
            "FROM eligible_slots e " +
            "LEFT JOIN watched_slots w ON w.titleKey = e.titleKey " +
            "AND w.effSeason = e.effSeason AND w.effEpisode = e.effEpisode AND w.unnumberedKey = e.unnumberedKey " +
            "GROUP BY e.titleKey " +
            "HAVING COUNT(*) > COUNT(w.titleKey)",
    )
    suspend fun listExistingUnwatchedSeriesKeys(titleKeys: List<String>): List<String>

    /** Home 「收藏」 row (§3.11.1): favorited active library works + local plugin favorites ordered by favoriteAt DESC. */
    @Query(
        "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.backdropUrl, t.provider, t.lastAddedAt, p.favoriteAt " +
            "FROM titles t INNER JOIN title_prefs p ON p.titleKey = t.titleKey " +
            "WHERE p.favoriteAt IS NOT NULL AND (" +
            "EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "OR SUBSTR(t.titleKey, 1, 7) = 'plugin:'" +
            ") ORDER BY p.favoriteAt DESC, t.titleKey ASC LIMIT :limit",
    )
    suspend fun queryHomeFavorites(limit: Int): List<HomeFavoriteRow>

    @Query(
        "SELECT t.titleKey FROM titles t INNER JOIN title_prefs p ON p.titleKey = t.titleKey " +
            "WHERE t.titleKey IN (:titleKeys) AND p.favoriteAt IS NOT NULL AND (" +
            "EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "OR SUBSTR(t.titleKey, 1, 7) = 'plugin:'" +
            ")",
    )
    suspend fun listExistingFavoriteTitleKeys(titleKeys: List<String>): List<String>

    /**
     * Observes active works (at least one non-missing file in `library_files`), bounded by [limit].
     * Room re-triggers this query whenever `library_files` changes, so P4+ UI consumers MUST apply
     * `.distinctUntilChanged()` to avoid redundant recompositions.
     */
    @Query(
        "SELECT t.* FROM titles t " +
            "WHERE EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "ORDER BY t.lastAddedAt DESC LIMIT :limit",
    )
    fun observeAllActive(limit: Int = DEFAULT_TITLE_LIMIT): Flow<List<TitleEntity>>

    /**
     * Observes active works of a given [kind] (`MOVIE` / `SERIES`), bounded by [limit].
     * P4+ UI consumers MUST apply `.distinctUntilChanged()` on this Flow.
     */
    @Query(
        "SELECT t.* FROM titles t " +
            "WHERE t.kind = :kind AND " +
            "EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "ORDER BY t.lastAddedAt DESC LIMIT :limit",
    )
    fun observeActiveByKind(kind: String, limit: Int = DEFAULT_TITLE_LIMIT): Flow<List<TitleEntity>>

    @Query(
        "SELECT COUNT(*) FROM titles t WHERE t.kind = :kind AND EXISTS (" +
            "SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR f.sourceId = :sourceId))",
    )
    fun observeActiveTitleCount(kind: String, sourceId: String?): Flow<Int>

    @Query(
        "SELECT f.sourceId AS sourceId, COUNT(DISTINCT f.titleKey) AS itemCount " +
            "FROM library_files f INNER JOIN titles t ON t.titleKey = f.titleKey " +
            "WHERE t.kind = :kind AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " GROUP BY f.sourceId",
    )
    fun observeActiveTitleCountsBySource(kind: String): Flow<List<SourceItemCount>>

    @Query(
        "SELECT COUNT(DISTINCT f.titleKey) FROM library_files f " +
            "INNER JOIN titles t ON t.titleKey = f.titleKey " +
            "WHERE f.sourceId = :sourceId AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + "",
    )
    fun observeActiveWorkCountBySource(sourceId: String): Flow<Int>

    @Query(
        "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t WHERE t.kind = :kind AND EXISTS (" +
            "SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR f.sourceId = :sourceId)) " +
            "ORDER BY t.lastAddedAt DESC, t.title COLLATE NOCASE ASC, t.titleKey ASC LIMIT :limit OFFSET :offset",
    )
    suspend fun queryActiveTitlePageByRecent(
        kind: String,
        sourceId: String?,
        limit: Int,
        offset: Int,
    ): List<LibraryTitleCardRow>

    @Query(
        "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t WHERE t.kind = :kind AND EXISTS (" +
            "SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR f.sourceId = :sourceId)) " +
            "ORDER BY t.title COLLATE NOCASE ASC, t.year DESC, t.titleKey ASC LIMIT :limit OFFSET :offset",
    )
    suspend fun queryActiveTitlePageByName(
        kind: String,
        sourceId: String?,
        limit: Int,
        offset: Int,
    ): List<LibraryTitleCardRow>

    @Query(
        "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t WHERE t.kind = :kind AND EXISTS (" +
            "SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR f.sourceId = :sourceId)) " +
            "ORDER BY CASE WHEN t.year IS NULL THEN 1 ELSE 0 END ASC, t.year DESC, t.lastAddedAt DESC, t.titleKey ASC " +
            "LIMIT :limit OFFSET :offset",
    )
    suspend fun queryActiveTitlePageByYear(
        kind: String,
        sourceId: String?,
        limit: Int,
        offset: Int,
    ): List<LibraryTitleCardRow>

    @Query(
        "SELECT t.titleKey, t.kind, t.title, t.year, t.rating, t.voteCount, t.posterUrl, t.lastAddedAt, t.provider " +
            "FROM titles t WHERE t.kind = :kind AND EXISTS (" +
            "SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR f.sourceId = :sourceId)) " +
            "ORDER BY CASE WHEN t.rating IS NULL OR t.rating <= 0 " +
            "OR (t.voteCount IS NOT NULL AND t.voteCount < 20) " +
            "OR (LOWER(COALESCE(t.provider, '')) = 'tmdb' AND t.voteCount IS NULL) THEN 1 ELSE 0 END ASC, " +
            "t.rating DESC, COALESCE(t.voteCount, 0) DESC, t.lastAddedAt DESC, t.titleKey ASC " +
            "LIMIT :limit OFFSET :offset",
    )
    suspend fun queryActiveTitlePageByRating(
        kind: String,
        sourceId: String?,
        limit: Int,
        offset: Int,
    ): List<LibraryTitleCardRow>

    @Query(
        "SELECT t.titleKey FROM titles t WHERE t.kind = :kind AND t.titleKey IN (:titleKeys) AND EXISTS (" +
            "SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + " " +
            "AND (:sourceId IS NULL OR f.sourceId = :sourceId))",
    )
    suspend fun listExistingActiveTitleKeys(
        kind: String,
        sourceId: String?,
        titleKeys: List<String>,
    ): List<String>

    /**
     * Observes recently added active works (`LIMIT :limit`).
     * P4+/P6 UI consumers MUST apply `.distinctUntilChanged()` on this Flow.
     */
    @Query(
        "SELECT t.* FROM titles t " +
            "WHERE EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "ORDER BY t.lastAddedAt DESC LIMIT :limit",
    )
    fun observeRecentActive(limit: Int): Flow<List<TitleEntity>>

    /**
     * Observes favorited active works ordered by `favoriteAt DESC` (`LIMIT :limit`).
     * P4+/P6 UI consumers MUST apply `.distinctUntilChanged()` on this Flow.
     */
    @Query(
        "SELECT t.* FROM titles t " +
            "INNER JOIN title_prefs p ON p.titleKey = t.titleKey " +
            "WHERE p.favoriteAt IS NOT NULL AND " +
            "EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = t.titleKey AND f.missingSince IS NULL AND f.sourceId NOT IN " + PRIVACY_EXCLUDED_SOURCES_SQL + ") " +
            "ORDER BY p.favoriteAt DESC LIMIT :limit",
    )
    fun observeFavoritesActive(limit: Int): Flow<List<TitleEntity>>

    @Upsert
    suspend fun upsertSeasons(seasons: List<TitleSeasonEntity>)

    @Query("SELECT * FROM title_seasons WHERE titleKey = :titleKey ORDER BY season ASC")
    fun observeSeasons(titleKey: String): Flow<List<TitleSeasonEntity>>

    @Query("SELECT * FROM title_seasons WHERE titleKey = :titleKey ORDER BY season ASC")
    suspend fun listSeasons(titleKey: String): List<TitleSeasonEntity>

    @Upsert
    suspend fun upsertEpisodes(episodes: List<TitleEpisodeEntity>)

    @Query("SELECT * FROM title_episodes WHERE titleKey = :titleKey ORDER BY season ASC, episode ASC")
    fun observeEpisodes(titleKey: String): Flow<List<TitleEpisodeEntity>>

    @Query("SELECT * FROM title_episodes WHERE titleKey = :titleKey AND season = :season ORDER BY episode ASC")
    fun observeSeasonEpisodes(titleKey: String, season: Int): Flow<List<TitleEpisodeEntity>>

    @Query("SELECT * FROM title_episodes WHERE titleKey = :titleKey ORDER BY season ASC, episode ASC")
    suspend fun listEpisodes(titleKey: String): List<TitleEpisodeEntity>

    @Query("SELECT * FROM title_episodes WHERE titleKey IN (:titleKeys) ORDER BY season ASC, episode ASC")
    suspend fun listEpisodesByTitleKeys(titleKeys: List<String>): List<TitleEpisodeEntity>

    @Query("DELETE FROM title_people WHERE titleKey = :titleKey")
    suspend fun deletePeopleForTitle(titleKey: String)

    @Upsert
    suspend fun upsertPeople(people: List<TitlePersonEntity>)

    @Transaction
    suspend fun replacePeople(titleKey: String, people: List<TitlePersonEntity>) {
        deletePeopleForTitle(titleKey)
        if (people.isNotEmpty()) {
            upsertPeople(people)
        }
    }

    @Query("DELETE FROM titles WHERE titleKey = :titleKey")
    suspend fun deleteTitle(titleKey: String)

    @Query("DELETE FROM title_seasons WHERE titleKey = :titleKey")
    suspend fun deleteSeasonsForTitle(titleKey: String)

    @Query("DELETE FROM title_episodes WHERE titleKey = :titleKey")
    suspend fun deleteEpisodesForTitle(titleKey: String)

    @Transaction
    suspend fun replaceSeasons(titleKey: String, seasons: List<TitleSeasonEntity>) {
        deleteSeasonsForTitle(titleKey)
        if (seasons.isNotEmpty()) {
            upsertSeasons(seasons)
        }
    }

    @Transaction
    suspend fun replaceEpisodes(titleKey: String, episodes: List<TitleEpisodeEntity>) {
        deleteEpisodesForTitle(titleKey)
        if (episodes.isNotEmpty()) {
            upsertEpisodes(episodes)
        }
    }

    @Transaction
    suspend fun deleteTitleAndChildren(titleKey: String) {
        deletePeopleForTitle(titleKey)
        deleteEpisodesForTitle(titleKey)
        deleteSeasonsForTitle(titleKey)
        deleteTitle(titleKey)
    }

    @Query("SELECT * FROM title_people WHERE titleKey = :titleKey ORDER BY ord ASC")
    fun observePeople(titleKey: String): Flow<List<TitlePersonEntity>>

    @Query("SELECT * FROM title_people WHERE titleKey = :titleKey ORDER BY ord ASC")
    suspend fun listPeople(titleKey: String): List<TitlePersonEntity>

    /**
     * Deletes unreferenced `titles` cache rows older than [cutoffMs].
     *
     * Approximate semantics: `titles` does not store a separate `orphanedSince` column, so
     * staleness is approximated via `fetchedAt < cutoffMs AND lastAddedAt < cutoffMs` combined
     * with `NOT EXISTS (SELECT 1 FROM library_files ...)`. A title whose files were just deleted
     * may therefore be purged on the next cleanup pass if its metadata was fetched and last added
     * more than 90 days ago (acceptable because `titles` is purely a rebuildable metadata cache,
     * while `title_prefs` and `watch_progress` are never deleted here).
     */
    @Query(
        "DELETE FROM titles WHERE fetchedAt < :cutoffMs AND lastAddedAt < :cutoffMs " +
            "AND NOT EXISTS (SELECT 1 FROM library_files f WHERE f.titleKey = titles.titleKey) " +
            "AND NOT (SUBSTR(titles.titleKey, 1, 7) = 'plugin:' " +
            "AND EXISTS (SELECT 1 FROM title_prefs p WHERE p.titleKey = titles.titleKey AND p.favoriteAt IS NOT NULL))",
    )
    suspend fun deleteOrphanTitleRowsOlderThan(cutoffMs: Long): Int

    @Query("DELETE FROM titles WHERE SUBSTR(titleKey, 1, LENGTH(:prefix)) = :prefix")
    suspend fun deleteByTitleKeyPrefix(prefix: String): Int

    @Query("DELETE FROM title_seasons WHERE NOT EXISTS (SELECT 1 FROM titles t WHERE t.titleKey = title_seasons.titleKey)")
    suspend fun deleteOrphanSeasons()

    @Query("DELETE FROM title_episodes WHERE NOT EXISTS (SELECT 1 FROM titles t WHERE t.titleKey = title_episodes.titleKey)")
    suspend fun deleteOrphanEpisodes()

    @Query("DELETE FROM title_people WHERE NOT EXISTS (SELECT 1 FROM titles t WHERE t.titleKey = title_people.titleKey)")
    suspend fun deleteOrphanPeople()

    /**
     * Purges cached `titles` rows that have no remaining file references and whose `fetchedAt`
     * and `lastAddedAt` are older than [cutoffMs], along with their seasons, episodes, and people
     * rows. Never touches `title_prefs`. See [deleteOrphanTitleRowsOlderThan] for approximation notes.
     */
    @Transaction
    suspend fun deleteOrphanTitlesOlderThan(cutoffMs: Long): Int {
        val deleted = deleteOrphanTitleRowsOlderThan(cutoffMs)
        if (deleted > 0) {
            deleteOrphanSeasons()
            deleteOrphanEpisodes()
            deleteOrphanPeople()
        }
        return deleted
    }

    companion object {
        const val DEFAULT_TITLE_LIMIT = 5_000
    }
}

@Dao
interface TitlePrefsDao {

    @Query("SELECT * FROM title_prefs WHERE titleKey = :titleKey")
    suspend fun get(titleKey: String): TitlePrefsEntity?

    @Query("SELECT * FROM title_prefs WHERE titleKey = :titleKey")
    fun observe(titleKey: String): Flow<TitlePrefsEntity?>

    @Query("SELECT * FROM title_prefs")
    fun observeAll(): Flow<List<TitlePrefsEntity>>

    @Query("SELECT * FROM title_prefs WHERE titleKey IN (:titleKeys)")
    suspend fun listByKeys(titleKeys: List<String>): List<TitlePrefsEntity>

    @Query(
        "SELECT CAST(COUNT(*) AS TEXT) || '|' || COALESCE(SUM(COALESCE(favoriteAt, 0)), 0) || '|' || " +
            "COALESCE(SUM(COALESCE(upNextDismissedAt, 0)), 0) || '|' || COALESCE(COUNT(preferredSourceId), 0) " +
            "FROM title_prefs",
    )
    fun observeRevisionCount(): Flow<String>

    @Upsert
    suspend fun upsert(prefs: TitlePrefsEntity)

    @Transaction
    suspend fun setFavorite(titleKey: String, favoriteAt: Long?) {
        val current = get(titleKey) ?: TitlePrefsEntity(titleKey = titleKey)
        upsert(current.copy(favoriteAt = favoriteAt))
    }

    @Transaction
    suspend fun setPreferredFile(titleKey: String, preferredFile: String?) {
        val current = get(titleKey) ?: TitlePrefsEntity(titleKey = titleKey)
        upsert(current.copy(preferredFile = preferredFile))
    }

    @Transaction
    suspend fun setPreferredSourceId(titleKey: String, preferredSourceId: String?) {
        val current = get(titleKey) ?: TitlePrefsEntity(titleKey = titleKey)
        upsert(current.copy(preferredSourceId = preferredSourceId))
    }

    @Transaction
    suspend fun setUpNextDismissedAt(titleKey: String, dismissedAt: Long?) {
        val current = get(titleKey) ?: TitlePrefsEntity(titleKey = titleKey)
        upsert(current.copy(upNextDismissedAt = dismissedAt))
    }

    @Query("DELETE FROM title_prefs WHERE titleKey = :titleKey")
    suspend fun delete(titleKey: String)

    @Query("DELETE FROM title_prefs WHERE SUBSTR(titleKey, 1, LENGTH(:prefix)) = :prefix")
    suspend fun deleteByTitleKeyPrefix(prefix: String): Int

    /**
     * Merges [oldKey] preferences into [newKey] when a file's `titleKey` changes (e.g.
     * unmatched -> matched, or user Fix Match):
     * - `favoriteAt`: favorited if either key was favorited (takes newer timestamp when both are set).
     * - `preferredFile` / `preferredSourceId`: keeps [newKey]'s existing choice if present.
     * - `upNextDismissedAt`: keeps the newer dismissal timestamp when set.
     */
    @Transaction
    suspend fun mergeOnTitleKeyChange(oldKey: String, newKey: String) {
        if (oldKey == newKey) return
        val old = get(oldKey) ?: return
        val current = get(newKey)
        val mergedFavorite = maxOfNotNull(current?.favoriteAt, old.favoriteAt)
        val mergedPreferredFile = current?.preferredFile ?: old.preferredFile
        val mergedPreferredSource = current?.preferredSourceId ?: old.preferredSourceId
        val mergedDismissed = maxOfNotNull(current?.upNextDismissedAt, old.upNextDismissedAt)
        upsert(
            TitlePrefsEntity(
                titleKey = newKey,
                favoriteAt = mergedFavorite,
                preferredFile = mergedPreferredFile,
                preferredSourceId = mergedPreferredSource,
                upNextDismissedAt = mergedDismissed,
            ),
        )
        delete(oldKey)
    }

    private fun maxOfNotNull(a: Long?, b: Long?): Long? = when {
        a != null && b != null -> maxOf(a, b)
        a != null -> a
        else -> b
    }
}

@Dao
interface HomeRowDao {

    @Query("SELECT * FROM home_rows ORDER BY position ASC")
    fun observeAll(): Flow<List<HomeRowEntity>>

    @Query("SELECT * FROM home_rows ORDER BY position ASC")
    suspend fun listAll(): List<HomeRowEntity>

    @Upsert
    suspend fun upsert(row: HomeRowEntity)

    @Upsert
    suspend fun upsertAll(rows: List<HomeRowEntity>)

    @Query("DELETE FROM home_rows WHERE rowId = :rowId")
    suspend fun delete(rowId: String)

    @Query("DELETE FROM home_rows WHERE SUBSTR(rowId, 1, LENGTH(:prefix)) = :prefix")
    suspend fun deleteByPrefix(prefix: String): Int

    @Query("DELETE FROM home_rows")
    suspend fun deleteAll()

    @Transaction
    suspend fun replaceAll(rows: List<HomeRowEntity>) {
        deleteAll()
        if (rows.isNotEmpty()) {
            upsertAll(rows)
        }
    }
}

@Dao
interface LibrarySourceDao {

    @Query("SELECT * FROM library_sources WHERE sourceId = :sourceId")
    suspend fun get(sourceId: String): LibrarySourceEntity?

    @Query("SELECT * FROM library_sources WHERE sourceId = :sourceId")
    fun observe(sourceId: String): Flow<LibrarySourceEntity?>

    @Query("SELECT * FROM library_sources ORDER BY sourceId ASC")
    fun observeAll(): Flow<List<LibrarySourceEntity>>

    @Upsert
    suspend fun upsert(source: LibrarySourceEntity)

    @Query("DELETE FROM library_sources WHERE sourceId = :sourceId")
    suspend fun delete(sourceId: String)
}

@Dao
interface LibraryFolderDao {

    @Query("SELECT * FROM library_folders WHERE sourceId = :sourceId AND folderPath = :folderPath")
    suspend fun get(sourceId: String, folderPath: String): LibraryFolderEntity?

    @Query("SELECT * FROM library_folders WHERE sourceId = :sourceId ORDER BY folderPath ASC")
    suspend fun listBySource(sourceId: String): List<LibraryFolderEntity>

    @Upsert
    suspend fun upsert(folder: LibraryFolderEntity)

    @Query("DELETE FROM library_folders WHERE sourceId = :sourceId AND folderPath = :folderPath")
    suspend fun delete(sourceId: String, folderPath: String)

    @Query("DELETE FROM library_folders WHERE sourceId = :sourceId")
    suspend fun deleteBySource(sourceId: String)
}

@Dao
interface MetadataPluginCacheDao {
    @Query(
        "SELECT * FROM metadata_plugin_lookup_cache " +
            "WHERE pluginId = :pluginId AND expiresAtMs > :nowMs",
    )
    fun listActiveEntriesForPlugin(pluginId: String, nowMs: Long): List<MetadataPluginLookupCacheEntity>

    @Query("SELECT COUNT(*) FROM metadata_plugin_lookup_cache WHERE pluginId = :pluginId")
    fun countEntriesForPlugin(pluginId: String): Int

    @Upsert
    fun upsertEntries(entries: List<MetadataPluginLookupCacheEntity>)

    @Query(
        "DELETE FROM metadata_plugin_lookup_cache " +
            "WHERE pluginId = :pluginId AND fileFingerprint = :fileFingerprint",
    )
    fun deleteEntry(pluginId: String, fileFingerprint: String)

    @Query("DELETE FROM metadata_plugin_lookup_cache WHERE pluginId = :pluginId")
    fun deleteEntriesForPlugin(pluginId: String)

    @Query("DELETE FROM metadata_plugin_lookup_cache")
    fun deleteAllEntries()

    @Query(
        "DELETE FROM metadata_plugin_lookup_cache " +
            "WHERE pluginId = :pluginId AND expiresAtMs <= :nowMs",
    )
    fun deleteExpiredForPlugin(pluginId: String, nowMs: Long)

    @Query(
        "DELETE FROM metadata_plugin_lookup_cache " +
            "WHERE pluginId = :pluginId AND fileFingerprint IN (" +
            "SELECT fileFingerprint FROM metadata_plugin_lookup_cache " +
            "WHERE pluginId = :pluginId ORDER BY expiresAtMs ASC LIMIT :dropCount)",
    )
    fun deleteEarliestExpiringForPlugin(pluginId: String, dropCount: Int)

    @Query("SELECT * FROM metadata_plugin_backoff")
    fun listAllBackoffs(): List<MetadataPluginBackoffEntity>

    @Upsert
    fun upsertBackoffs(backoffs: List<MetadataPluginBackoffEntity>)

    @Query("DELETE FROM metadata_plugin_backoff WHERE pluginId = :pluginId")
    fun deleteBackoff(pluginId: String)

    @Query("DELETE FROM metadata_plugin_backoff")
    fun deleteAllBackoffs()

    /**
     * Atomically applies one incremental delta batch in a single Room transaction so cache
     * updates never re-encode the entire cache or risk partial writes.
     */
    @Transaction
    fun applyBatch(
        clearAll: Boolean,
        invalidatedPlugins: Set<String>,
        deletedEntries: List<Pair<String, String>>,
        upsertedEntries: List<MetadataPluginLookupCacheEntity>,
        deletedBackoffs: Set<String>,
        upsertedBackoffs: List<MetadataPluginBackoffEntity>,
        pluginsToPrune: Set<String>,
        nowMs: Long,
        maxEntriesPerPlugin: Int,
    ) {
        if (clearAll) {
            deleteAllEntries()
            deleteAllBackoffs()
        }
        for (pid in invalidatedPlugins) {
            deleteEntriesForPlugin(pid)
            deleteBackoff(pid)
        }
        for ((pid, fp) in deletedEntries) {
            deleteEntry(pid, fp)
        }
        if (upsertedEntries.isNotEmpty()) {
            for (chunk in upsertedEntries.chunked(500)) {
                upsertEntries(chunk)
            }
        }
        for (pid in deletedBackoffs) {
            deleteBackoff(pid)
        }
        if (upsertedBackoffs.isNotEmpty()) {
            upsertBackoffs(upsertedBackoffs)
        }
        val cap = maxEntriesPerPlugin.coerceAtLeast(1)
        for (pid in pluginsToPrune) {
            deleteExpiredForPlugin(pid, nowMs)
            val count = countEntriesForPlugin(pid)
            if (count > cap) {
                val target = (cap * 3 / 4).coerceAtLeast(1).coerceAtMost(cap)
                val dropCount = (count - target).coerceAtLeast(1)
                deleteEarliestExpiringForPlugin(pid, dropCount)
            }
        }
    }
}

/**
 * WallDatabase migration from v3 to v4: adds the 9 merged-library, scan-state, folder-state, and
 * home-row tables (`library_files`, `titles`, `title_seasons`, `title_episodes`, `title_people`,
 * `title_prefs`, `home_rows`, `library_sources`, `library_folders`) and their indices. Never alters
 * existing `watch_progress` or plugin tables.
 */
val WALL_DATABASE_MIGRATION_3_4: Migration = object : Migration(3, 4) {
    override fun migrate(db: SupportSQLiteDatabase) {
        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `library_files` (
                `sourceId` TEXT NOT NULL,
                `itemId` TEXT NOT NULL,
                `folderPath` TEXT NOT NULL,
                `fileName` TEXT NOT NULL,
                `sizeBytes` INTEGER NOT NULL,
                `modifiedAt` INTEGER NOT NULL,
                `etag` TEXT,
                `durationMs` INTEGER,
                `height` INTEGER,
                `hdr` TEXT,
                `codec` TEXT,
                `parsedTitle` TEXT NOT NULL,
                `parsedAltTitle` TEXT,
                `parsedYear` INTEGER,
                `guessKind` TEXT NOT NULL,
                `edition` TEXT,
                `part` INTEGER,
                `titleKey` TEXT,
                `season` INTEGER,
                `episode` INTEGER,
                `episodeEnd` INTEGER,
                `matchState` TEXT NOT NULL,
                `matchSource` TEXT NOT NULL,
                `confidence` REAL NOT NULL,
                `locked` INTEGER NOT NULL,
                `firstSeenAt` INTEGER NOT NULL,
                `lastSeenAt` INTEGER NOT NULL,
                `missingSince` INTEGER,
                PRIMARY KEY(`sourceId`, `itemId`)
            )
            """.trimIndent(),
        )
        db.execSQL("CREATE INDEX IF NOT EXISTS `index_library_files_titleKey` ON `library_files` (`titleKey`)")
        db.execSQL(
            "CREATE INDEX IF NOT EXISTS `index_library_files_sourceId_folderPath` ON `library_files` (`sourceId`, `folderPath`)",
        )
        db.execSQL("CREATE INDEX IF NOT EXISTS `index_library_files_matchState` ON `library_files` (`matchState`)")

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `titles` (
                `titleKey` TEXT NOT NULL,
                `kind` TEXT NOT NULL,
                `tmdbId` TEXT,
                `imdbId` TEXT,
                `title` TEXT NOT NULL,
                `originalTitle` TEXT,
                `year` INTEGER,
                `overview` TEXT,
                `rating` REAL,
                `voteCount` INTEGER,
                `runtimeMin` INTEGER,
                `genres` TEXT NOT NULL,
                `posterUrl` TEXT,
                `backdropUrl` TEXT,
                `status` TEXT,
                `seasonCount` INTEGER,
                `language` TEXT NOT NULL,
                `provider` TEXT NOT NULL,
                `fetchedAt` INTEGER NOT NULL,
                `addedAt` INTEGER NOT NULL,
                `lastAddedAt` INTEGER NOT NULL,
                PRIMARY KEY(`titleKey`)
            )
            """.trimIndent(),
        )
        db.execSQL("CREATE INDEX IF NOT EXISTS `index_titles_kind` ON `titles` (`kind`)")

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `title_seasons` (
                `titleKey` TEXT NOT NULL,
                `season` INTEGER NOT NULL,
                `name` TEXT,
                `posterUrl` TEXT,
                `episodeCount` INTEGER,
                PRIMARY KEY(`titleKey`, `season`)
            )
            """.trimIndent(),
        )

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `title_episodes` (
                `titleKey` TEXT NOT NULL,
                `season` INTEGER NOT NULL,
                `episode` INTEGER NOT NULL,
                `name` TEXT,
                `overview` TEXT,
                `stillUrl` TEXT,
                `airDate` TEXT,
                `runtimeMin` INTEGER,
                PRIMARY KEY(`titleKey`, `season`, `episode`)
            )
            """.trimIndent(),
        )

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `title_people` (
                `titleKey` TEXT NOT NULL,
                `ord` INTEGER NOT NULL,
                `name` TEXT NOT NULL,
                `role` TEXT,
                `job` TEXT,
                `profileUrl` TEXT,
                `personId` TEXT,
                PRIMARY KEY(`titleKey`, `ord`)
            )
            """.trimIndent(),
        )

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `title_prefs` (
                `titleKey` TEXT NOT NULL,
                `favoriteAt` INTEGER,
                `preferredFile` TEXT,
                `preferredSourceId` TEXT,
                `upNextDismissedAt` INTEGER,
                PRIMARY KEY(`titleKey`)
            )
            """.trimIndent(),
        )

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `home_rows` (
                `rowId` TEXT NOT NULL,
                `position` INTEGER NOT NULL,
                `enabled` INTEGER NOT NULL,
                PRIMARY KEY(`rowId`)
            )
            """.trimIndent(),
        )

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `library_sources` (
                `sourceId` TEXT NOT NULL,
                `firstScanDoneAt` INTEGER,
                `lastSuccessAt` INTEGER,
                `lastAttemptAt` INTEGER,
                `lastError` TEXT,
                PRIMARY KEY(`sourceId`)
            )
            """.trimIndent(),
        )

        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `library_folders` (
                `sourceId` TEXT NOT NULL,
                `folderPath` TEXT NOT NULL,
                `sidecarDigest` TEXT,
                `emptySince` INTEGER,
                PRIMARY KEY(`sourceId`, `folderPath`)
            )
            """.trimIndent(),
        )
    }
}

/**
 * WallDatabase migration from v4 to v5: adds `metadata_plugin_lookup_cache` (indexed by
 * `(pluginId, expiresAtMs)`) and `metadata_plugin_backoff` for incremental Room-backed metadata
 * plugin miss/failure caching and cross-scan backoff (`P7 R3 #1/#2`). Never alters existing tables.
 */
val WALL_DATABASE_MIGRATION_4_5: Migration = object : Migration(4, 5) {
    override fun migrate(db: SupportSQLiteDatabase) {
        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `metadata_plugin_lookup_cache` (
                `pluginId` TEXT NOT NULL,
                `fileFingerprint` TEXT NOT NULL,
                `expiresAtMs` INTEGER NOT NULL,
                `failureCount` INTEGER NOT NULL,
                PRIMARY KEY(`pluginId`, `fileFingerprint`)
            )
            """.trimIndent(),
        )
        db.execSQL(
            "CREATE INDEX IF NOT EXISTS `index_metadata_plugin_lookup_cache_pluginId_expiresAtMs` " +
                "ON `metadata_plugin_lookup_cache` (`pluginId`, `expiresAtMs`)",
        )
        db.execSQL(
            """
            CREATE TABLE IF NOT EXISTS `metadata_plugin_backoff` (
                `pluginId` TEXT NOT NULL,
                `consecutiveFailures` INTEGER NOT NULL,
                `backoffLevel` INTEGER NOT NULL,
                `backoffUntilMs` INTEGER NOT NULL,
                PRIMARY KEY(`pluginId`)
            )
            """.trimIndent(),
        )
    }
}
