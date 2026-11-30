package com.kytyps5.android.library

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.*
import org.junit.Test

class DemonsSoulsSpawnRecoveryTest {
    private fun rehash(bytes: ByteArray): ByteArray {
        var h = 0x811c9dc5u.toInt()
        for (i in 16 until bytes.size) h = (h xor (bytes[i].toInt() and 255)) * 0x01000193
        ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).putInt(4, h)
        return bytes
    }
    private fun fixture(map: Int = 0x08000000, placed: Byte = 1, x: Float = 20f): ByteArray {
        val b = ByteBuffer.allocate(128).order(ByteOrder.LITTLE_ENDIAN)
        b.putInt(7).putInt(0).putInt(112).putInt(1)
        b.putInt(0x9243d4c1u.toInt()).put(4).putInt(map)
        b.putInt(0x4819bb27).put(0x0c).put(placed)
        b.putInt(0xfb0faeb2u.toInt()).put(0x0e).put(16).putFloat(x).putFloat(10f).putFloat(-20f).putFloat(0f)
        b.putInt(0x739273b8).put(0x0e).put(16).putFloat(-0.33981556f).putFloat(2.3561945f).putFloat(0f).putFloat(0f)
        b.putInt(0x12345678)
        return rehash(b.array())
    }
    private val spawn = floatArrayOf(201f, -1.1f, -96.2f)
    private fun patch(bytes: ByteArray) = DemonsSoulsSpawnRecovery.patchKnownPosition(bytes, spawn, 115f)
    @Test fun exactBadPositionOnlyAndChecksumUpdated() {
        val bytes = fixture()
        val untouched = bytes.copyOf()
        val result = patch(bytes)!!
        assertArrayEquals(untouched, bytes)
        val r = ByteBuffer.wrap(result).order(ByteOrder.LITTLE_ENDIAN)
        for (i in 0..2) assertEquals(spawn[i], r.getFloat(37 + i * 4), 0f)
        assertEquals(1f, r.getFloat(49), 0f)
        assertEquals(115f * Math.PI.toFloat() / 180f, r.getFloat(63), 1e-6f)
        assertArrayEquals(result, rehash(result.copyOf()))
        assertArrayEquals(bytes.copyOfRange(75, bytes.size), result.copyOfRange(75, result.size))
        assertNull(patch(result))
        assertNull(patch(fixture(map = 0x02000000)))
        assertNull(patch(fixture(placed = 0)))
        assertNull(patch(fixture(x = 21f)))
        assertNull(patch(bytes.copyOf().apply { this[90] = 7 }))
        assertNull(patch(bytes.copyOf(8)))
        assertNull(DemonsSoulsSpawnRecovery.recoverBytes(bytes, ByteArray(77450)))
        assertNull(DemonsSoulsSpawnRecovery.patchKnownPosition(bytes, floatArrayOf(Float.NaN, 0f, 0f), 0f))
    }
}
