package com.example.pkgextractor

/** JNI name exported by the project's PS5 raw extractor. */
object NativeBridge {
    init { System.loadLibrary("ps5extract") }
    external fun extractPs5(pkgPath: String, outDir: String): String?
}
