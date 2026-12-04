package com.kytyps5.android.library

/** Reserve space for the two-line title and large play/settings touch targets. */
object LibraryCardSize {
    fun coverHeight(availableDp: Int): Int = (availableDp - 96).coerceIn(104, 220)
}
