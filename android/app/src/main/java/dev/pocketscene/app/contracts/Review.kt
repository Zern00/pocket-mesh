package dev.pocketscene.app.contracts

import java.io.File
import java.util.UUID
import kotlinx.coroutines.flow.Flow

/** B maps application/problem+json to this error. Keep cancellation as CancellationException. */
class ServiceFailure(val status: Int, val code: String, val traceId: String? = null) :
    Exception("HTTP $status $code")

enum class Role { OWNER, EDITOR, VIEWER }
enum class GrantedRole { EDITOR, VIEWER }
enum class IndexStatus { MISSING_PREVIEWS, QUEUED, PROCESSING, READY, FAILED }

data class Account(val id: UUID, val displayName: String)

/** Token rotation stays inside the network adapter. No tokens reach the screens. */
interface AccountRepository {
    suspend fun current(): Account?
    suspend fun register(email: String, password: String, displayName: String): Account
    suspend fun login(email: String, password: String): Account
    suspend fun logout()
}

data class Project(val id: UUID, val name: String, val role: Role) {
    val canPublish: Boolean get() = role == Role.OWNER || role == Role.EDITOR
}

data class ProjectMember(val userId: UUID, val displayName: String, val role: Role)

/** Repositories combine cursor pages. The viewer receives files only after checksum verification. */
interface ProjectRepository {
    suspend fun list(): List<Project>
    suspend fun create(name: String, idempotencyKey: UUID): Project
    suspend fun members(projectId: UUID): List<ProjectMember>
    suspend fun grant(projectId: UUID, email: String, role: GrantedRole): ProjectMember
    suspend fun revoke(projectId: UUID, userId: UUID)
}

data class ReadyVersion(
    val id: UUID,
    val assetId: UUID,
    val versionNumber: Int,
    val byteSize: Long,
    val contentSha256: String,
    val triangleCount: Long,
    val indexStatus: IndexStatus,
) {
    init {
        require(versionNumber > 0 && byteSize > 0 && triangleCount >= 0)
        require(contentSha256.matches(Regex("[0-9a-f]{64}")))
    }
}

data class AssetSummary(
    val id: UUID,
    val projectId: UUID,
    val name: String,
    val latestVersion: ReadyVersion?,
)

sealed interface VersionState {
    data class Pending(val id: UUID, val number: Int, val processing: Boolean) : VersionState
    data class Available(val version: ReadyVersion) : VersionState
    data class Failed(val id: UUID, val number: Int, val code: String) : VersionState
}

sealed interface UploadTarget {
    data class NewAsset(val projectId: UUID, val name: String) : UploadTarget
    data class NewVersion(val assetId: UUID) : UploadTarget
}

/** Upload waits for GLB validation. Opening a version never waits for indexing. */
interface AssetRepository {
    suspend fun list(projectId: UUID): List<AssetSummary>
    suspend fun versions(assetId: UUID): List<VersionState>
    suspend fun getVersion(versionId: UUID): VersionState
    suspend fun publish(file: File, target: UploadTarget, idempotencyKey: UUID): ReadyVersion
    suspend fun download(versionId: UUID): ModelSource
    suspend fun uploadPreviews(previews: PreviewPack)
}

data class Annotation(
    val id: UUID,
    val authorId: UUID,
    val location: VersionAnchor,
    val revision: Int,
    val body: String,
)

interface AnnotationRepository {
    suspend fun list(versionId: UUID): List<Annotation>
    suspend fun get(versionId: UUID, annotationId: UUID): Annotation
    suspend fun create(location: VersionAnchor, body: String, idempotencyKey: UUID): Annotation
    suspend fun update(note: Annotation, body: String): Annotation
    suspend fun delete(note: Annotation)
}

data class Participant(val id: UUID, val userId: UUID, val displayName: String)

data class ReviewSession(val id: UUID, val versionId: UUID, val hostId: UUID, val expiresAtMillis: Long)

interface ReviewRepository {
    suspend fun create(versionId: UUID, idempotencyKey: UUID): ReviewSession
    suspend fun resolve(sessionId: UUID): ReviewSession
    suspend fun join(session: ReviewSession): ReviewConnection
    suspend fun closeForEveryone(sessionId: UUID)
}

/** Inbound events have already passed session, version and sequence checks in B's adapter. */
sealed interface ReviewEvent {
    data class Snapshot(val selfId: UUID, val participants: List<Participant>) : ReviewEvent
    data class Pointer(val participantId: UUID, val anchor: SurfaceAnchor?) : ReviewEvent
    data class Selection(val participantId: UUID, val nodeIndex: Int?) : ReviewEvent
    data class AnnotationChanged(val annotationId: UUID, val revision: Int, val deleted: Boolean) :
        ReviewEvent
    data class Error(val code: String, val relatedMessageId: UUID?) : ReviewEvent
}

interface ReviewConnection {
    val versionId: UUID
    val sessionId: UUID
    val events: Flow<ReviewEvent>
    suspend fun point(anchor: SurfaceAnchor?)
    suspend fun select(nodeIndex: Int?)
    suspend fun leave()
}
