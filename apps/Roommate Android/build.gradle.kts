plugins {
    id("com.android.application") version "9.5.3" apply false
    id("org.jetbrains.kotlin.plugin.compose") version "2.4.21" apply false
}

// With everything else that is built, outside the source folders.
val out = rootDir.resolve("../../build/android").canonicalFile
layout.buildDirectory = out.resolve("project")
subprojects { layout.buildDirectory = out.resolve(name) }
