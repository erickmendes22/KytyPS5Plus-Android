package com.kytyps5.android

import com.kytyps5.android.library.EnvVars

/** Shared global defaults and per-title overrides. The launcher and native args use one catalog. */
object PresentationOptions {
    enum class Group { GRAPHICS, POST, PERFORMANCE }
    data class Entry(val key: String, val title: String, val description: String,
                     val group: Group, val fallback: String, val choices: List<Pair<String,String>>) {
        fun valid(value: String?): String? = value?.takeIf { v -> choices.any { it.first == v } }
        fun label(value: String): String = choices.firstOrNull { it.first == value }?.second ?: value
    }
    val entries = listOf(
        Entry("upscaler", "Upscaling", "Filtro de ampliação da imagem. Não altera a resolução interna.", Group.GRAPHICS, "bilinear",
            listOf("bilinear" to "Bilinear", "fsr1" to "FSR 1", "gsr" to "Snapdragon GSR", "nearest" to "Nearest")),
        Entry("sharpen", "Nitidez RCAS", "Realce de detalhes após a ampliação.", Group.POST, "0",
            listOf("0" to "Desligada", "0.25" to "25%", "0.5" to "50%", "0.75" to "75%", "1" to "100%")),
        Entry("aa", "Antialiasing", "Suaviza contornos; pode consumir GPU adicional.", Group.POST, "off",
            listOf("off" to "Desligado", "smaa" to "SMAA")),
        Entry("postfx", "Efeito visual", "Pós-processamento opcional da imagem final.", Group.POST, "off",
            listOf("off" to "Desligado", "bloom" to "Bloom", "denoise" to "Denoise", "filmic" to "Filmic",
                "sharpen" to "Sharpen", "vignette" to "Vinheta", "deband" to "Deband", "crt" to "CRT")),
        Entry("framegen", "Geração de quadros", "Multiplicador máximo de apresentação; não aumenta FPS real.", Group.PERFORMANCE, "0",
            listOf("0" to "Desligada", "1" to "Até 2×", "2" to "Até 3×", "3" to "Até 4×")),
        Entry("mesh", "Mesh shaders", "Automático usa o caminho compatível com o driver.", Group.PERFORMANCE, "auto",
            listOf("auto" to "Automático", "emulated" to "Emulado", "native" to "Nativo")),
        Entry("mesh_merge", "Mesh Merge", "Agrupa trabalho emulado quando a semântica permite.", Group.PERFORMANCE, "1",
            listOf("1" to "Ativo", "0" to "Desligado")),
        Entry("state_shadow", "Cache de estado Vulkan", "Evita comandos de estado redundantes.", Group.PERFORMANCE, "7",
            listOf("7" to "Ativo", "0" to "Desligado")),
    )
    fun normalize(values: Map<String,String>): Map<String,String> =
        entries.mapNotNull { e -> e.valid(values[e.key])?.let { e.key to it } }.toMap()

    fun resolve(global: (String,String) -> String, overrides: Map<String,String>): Map<String,String> =
        entries.associate { e -> e.key to (e.valid(overrides[e.key])
            ?: e.valid(global(e.key,e.fallback)) ?: e.fallback) }

    fun env(global: (String,String) -> String, overrides: Map<String,String>): List<String> {
        val v=resolve(global,overrides)
        val n=v.getValue("framegen")
        return listOf(
            "KYTY_UPSCALER="+v.getValue("upscaler"),
            "KYTY_SHARPEN="+v.getValue("sharpen"),
            "KYTY_AA="+v.getValue("aa"),
            "KYTY_POSTFX="+v.getValue("postfx"),
            "KYTY_FRAMEGEN="+if(n=="0") "0" else "1",
            "KYTY_FRAMEGEN_MAX="+if(n=="0") "1" else n,
            "KYTY_MESH_PATH="+v.getValue("mesh"),
            "KYTY_MESH_MERGE="+v.getValue("mesh_merge"),
            "KYTY_STATE_SHADOW="+v.getValue("state_shadow"),
        )
    }
    private val controlled=env({ _, fallback -> fallback },emptyMap()).map { it.substringBefore("=") }.toSet()

    /** Explicit launcher options win over preset env only for their managed keys.
     * Manual KEY=VALUE entered by the user is already last in the launch intent.
     * Direct adb launches without managed intent options retain existing preset rules.
     */
    fun applyToArgs(base: Array<String>, lines: Array<String>?): Array<String> {
        val selected=EnvVars.parse(lines?.joinToString("\n").orEmpty()).vars.filter { it.key in controlled }
        if(selected.isEmpty())return base
        val keys=selected.map { it.key }.toSet()
        val out=mutableListOf<String>()
        var i=0
        while(i<base.size) {
            if(base[i]=="--env" && i+1<base.size && base[i+1].substringBefore("=") in keys) {
                i+=2
            } else {
                out+=base[i++]
            }
        }
        selected.forEach { out+="--env";out+=it.toString() }
        return out.toTypedArray()
    }
}
