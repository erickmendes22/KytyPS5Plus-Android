package com.kytyps5.android

import org.junit.Assert.*
import org.junit.Test
import java.io.File
import javax.xml.parsers.DocumentBuilderFactory

class LauncherLocalizationTest {
    private fun strings(folder: String): Map<String,String> {
        val file = File("src/main/res/$folder/launcher_strings.xml")
        val nodes = DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(file).getElementsByTagName("string")
        return (0 until nodes.length).associate { i ->
            val item = nodes.item(i)
            item.attributes.getNamedItem("name").nodeValue to item.textContent
        }
    }
    @Test fun allLanguagesHaveCompleteCatalogAndEquivalentFormatArguments() {
        val base = strings("values")
        assertTrue(base.size >= 250)
        val placeholder = Regex("%[1-9][0-9]*\\$[sdf]")
        for (folder in listOf("values-pt","values-es","values-fr","values-de","values-it","values-ja","values-zh-rCN")) {
            val local = strings(folder)
            assertEquals(folder, base.keys, local.keys)
            for ((key, value) in base) {
                assertTrue("$folder/$key", local.getValue(key).isNotBlank())
                assertEquals("$folder/$key", placeholder.findAll(value).map { it.value }.sorted().toList(),
                    placeholder.findAll(local.getValue(key)).map { it.value }.sorted().toList())
            }
        }
        assertEquals(listOf("", "en","pt-BR","es","fr","de","it","ja","zh-CN"), LauncherLocale.choices.map { it.tag })
        assertEquals("", LauncherLocale.normalize(null))
        assertEquals("", LauncherLocale.normalize("unsupported"))
        for (choice in LauncherLocale.choices) assertEquals(choice.tag, LauncherLocale.normalize(choice.tag))
    }
}
