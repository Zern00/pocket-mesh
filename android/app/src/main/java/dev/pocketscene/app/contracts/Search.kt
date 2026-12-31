package dev.pocketscene.app.contracts

import java.io.File
import java.util.UUID

sealed interface SearchQuery {
    data class Text(val query: String) : SearchQuery {
        init {
            require(query.isNotBlank() && query.codePointCount(0, query.length) <= 500)
        }
    }

    data class Similar(val versionId: UUID) : SearchQuery
    data class Image(val image: File) : SearchQuery
}

data class SearchFilters(
    val projectId: UUID? = null,
    val maxTriangles: Long? = null,
    val limit: Int = 20,
) {
    init {
        require(limit in 1..100 && (maxTriangles == null || maxTriangles > 0))
    }
}

data class SearchHit(
    val projectId: UUID,
    val assetName: String,
    val version: ReadyVersion,
    val score: Double,
) {
    init {
        require(version.indexStatus == IndexStatus.READY && score in 0.0..1.0)
    }
}

/** B implements this client of the public API. C owns the screens and can supply a fake. */
interface SearchRepository {
    suspend fun search(query: SearchQuery, filters: SearchFilters = SearchFilters()): List<SearchHit>
    suspend fun preview(versionId: UUID, view: PreviewView = PreviewView.ANGLED): File
}

sealed interface GenerationState {
    enum class Phase { QUEUED, RUNNING, POSTPROCESSING }

    data class Active(val phase: Phase, val progress: Double?) : GenerationState {
        init {
            require(progress == null || progress in 0.0..1.0)
        }
    }

    data class Done(val versionId: UUID) : GenerationState
    data class Failed(val code: String) : GenerationState
    data object Cancelled : GenerationState
}

data class GenerationJob(val id: UUID, val projectId: UUID, val state: GenerationState)

interface GenerationRepository {
    suspend fun start(projectId: UUID, name: String, image: File, idempotencyKey: UUID): GenerationJob
    suspend fun list(projectId: UUID): List<GenerationJob>
    suspend fun get(jobId: UUID): GenerationJob
    suspend fun cancel(jobId: UUID)
}
