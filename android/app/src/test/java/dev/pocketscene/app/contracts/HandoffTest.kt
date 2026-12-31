package dev.pocketscene.app.contracts

import java.io.File
import java.util.UUID
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class HandoffTest {
    private val versionId = UUID.randomUUID()
    private val anchor = SurfaceAnchor(0, 0, 0, 0.2, 0.3, 0.5)

    @Test
    fun anchorsMatchNativeAndWireCases() {
        val cases = requireNotNull(javaClass.getResourceAsStream("/anchors.tsv"))
            .bufferedReader().use { it.readLines().drop(1) }
        check(cases.isNotEmpty())
        for (line in cases) {
            val f = line.split('\t')
            val accepted = try {
                SurfaceAnchor(f[0].toInt(), f[1].toInt(), f[2].toInt(),
                    f[3].toDouble(), f[4].toDouble(), f[5].toDouble())
                true
            } catch (_: IllegalArgumentException) {
                false
            }
            assertEquals(line, f[6] == "1", accepted)
        }
    }

    @Test
    fun onlyCurrentSingleModelHitCanBeShared() {
        val frame = FrameToken(versionId, 1, 4)
        val tap = PickRequest(UUID.randomUUID(), frame, 0.5f, 0.5f)
        val hit = PickResult.Hit(tap, anchor)
        assertEquals(VersionAnchor(versionId, anchor), hit.sharedAnchor(tap, frame))
        assertNull(hit.sharedAnchor(tap.copy(id = UUID.randomUUID()), frame))
        assertNull(hit.sharedAnchor(tap, frame.copy(viewGeneration = 2)))
        assertNull(hit.sharedAnchor(tap, frame.copy(frameNumber = 5)))
        assertNull(hit.sharedAnchor(tap, null))
        assertNull(hit.sharedAnchor(tap, frame.copy(versionId = UUID.randomUUID())))
        assertNull(hit.sharedAnchor(null, frame))
        for (current in listOf(frame.copy(versionId = null), frame.copy(instanceCount = 1000))) {
            val request = tap.copy(frame = current)
            assertNull(PickResult.Hit(request, anchor).sharedAnchor(request, current))
        }
        for (reason in PickResult.Reason.entries) {
            assertNull(PickResult.NoHit(tap, reason).sharedAnchor(tap, frame))
        }
    }

    @Test
    fun viewerCanReviewWithoutPublicationControls() {
        val project = Project(UUID.randomUUID(), "Studio", Role.VIEWER)
        assertEquals(false, project.canPublish)
        assertEquals(true, project.copy(role = Role.EDITOR).canPublish)
        assertEquals(true, project.copy(role = Role.OWNER).canPublish)
    }

    @Test
    fun canonicalPackIsCompleteAndSearchOnlyOpensAnIndexedVersion() {
        val files = PreviewView.entries.associateWith { File(it.part + ".png") }
        val pack = PreviewPack(versionId, files)
        assertEquals(setOf("front", "back", "left", "right", "angled"),
            pack.files.keys.map { it.part }.toSet())
        assertThrows(IllegalArgumentException::class.java) {
            PreviewPack(versionId, files - PreviewView.FRONT)
        }
        val version = ReadyVersion(versionId, UUID.randomUUID(), 1, 388, "a".repeat(64), 1,
            IndexStatus.READY)
        val hit = SearchHit(UUID.randomUUID(), "Triangle", version, 0.9)
        assertEquals(versionId, hit.version.id)
        assertThrows(IllegalArgumentException::class.java) {
            hit.copy(version = version.copy(indexStatus = IndexStatus.QUEUED))
        }
        assertThrows(IllegalArgumentException::class.java) { SearchFilters(limit = 0) }
        assertThrows(IllegalArgumentException::class.java) { SearchQuery.Text("  ") }
        assertThrows(IllegalArgumentException::class.java) {
            GenerationState.Active(GenerationState.Phase.RUNNING, 1.5)
        }
    }
}
