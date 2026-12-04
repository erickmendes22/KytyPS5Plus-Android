package com.kytyps5.android.library
import org.junit.Assert.*
import org.junit.Test
class LibraryCardSizeTest {
    @Test fun coversGrowWithAvailableSpace() {
        assertEquals(104, LibraryCardSize.coverHeight(180))
        assertEquals(132, LibraryCardSize.coverHeight(228))
        assertEquals(180, LibraryCardSize.coverHeight(276))
        assertEquals(220, LibraryCardSize.coverHeight(400))
        for (height in 200..316) assertTrue(LibraryCardSize.coverHeight(height) + 96 <= height)
    }
}
