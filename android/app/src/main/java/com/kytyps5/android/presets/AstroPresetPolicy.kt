package com.kytyps5.android.presets

/** Fixed title-scoped launch patch, independent of saved UI selections. */
internal object AstroPresetPolicy {
    const val fixedId = "astro_resolution_cap"
    val visibleIds = setOf("astro_disable_gi", "astro_nontiled")
    val launchIds = visibleIds + fixedId
    fun applies(titleId: String) = titleId.equals("PPSA21564", ignoreCase = true)
    fun selected(saved: Set<String>): Set<String> = saved.intersect(visibleIds)
    fun effective(saved: Set<String>): Set<String> = selected(saved) + fixedId
}
