pluginManagement {
    repositories {
        google()
        // CI can select the official Google Cloud mirror of the same Maven Central artifacts.
        // Select exactly one endpoint per attempt: Gradle binds artifact downloads to
        // the repository that supplied the module metadata.
        if (System.getenv("KYTY_MAVEN_CENTRAL_ROUTE") == "google") {
            maven {
                name = "GoogleCloudMavenCentralMirror"
                url = uri("https://maven-central.storage-download.googleapis.com/maven2/")
            }
        } else {
            mavenCentral()
        }
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        // CI can select the official Google Cloud mirror of the same Maven Central artifacts.
        // Select exactly one endpoint per attempt: Gradle binds artifact downloads to
        // the repository that supplied the module metadata.
        if (System.getenv("KYTY_MAVEN_CENTRAL_ROUTE") == "google") {
            maven {
                name = "GoogleCloudMavenCentralMirror"
                url = uri("https://maven-central.storage-download.googleapis.com/maven2/")
            }
        } else {
            mavenCentral()
        }
    }
}

rootProject.name = "KytyPS5Plus"
include(":app")
