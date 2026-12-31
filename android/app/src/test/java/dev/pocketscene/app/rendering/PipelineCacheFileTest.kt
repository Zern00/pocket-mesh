package dev.pocketscene.app.rendering

import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.nio.ByteBuffer
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertNull
import org.junit.Test

class PipelineCacheFileTest {
    private val payload = ByteArray(64) { it.toByte() }
    private val snapshot = ByteArrayOutputStream().apply {
        PipelineCacheFile.encode(DataOutputStream(this), payload)
    }.toByteArray()

    private fun read(bytes: ByteArray) =
        PipelineCacheFile.decode(DataInputStream(bytes.inputStream()))

    @Test
    fun keepsExactDriverBytes() {
        assertArrayEquals(payload, read(snapshot))
    }

    @Test
    fun rejectsTruncationTrailingBytesAndCorruption() {
        for (size in snapshot.indices) assertNull(read(snapshot.copyOf(size)))
        assertNull(read(snapshot + byteArrayOf(0)))
        assertNull(read(snapshot.clone().apply { this[lastIndex] = 0 }))
    }

    @Test
    fun rejectsUnknownVersionAndInvalidSizes() {
        fun modified(offset: Int, value: Int) = snapshot.clone().apply {
            ByteBuffer.wrap(this).putInt(offset, value)
        }
        assertNull(read(modified(0, 2)))
        for (size in listOf(-1, 0, PipelineCacheFile.LIMIT + 1, Int.MAX_VALUE)) {
            assertNull(read(modified(4, size)))
        }
    }
}
