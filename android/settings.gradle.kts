pluginManagement {
    repositories {
        google()
        // Google-hosted mirror reduces build failures when repo.maven.apache.org
        // rate-limits shared GitHub Actions runners (HTTP 429).
        maven { url = uri("https://maven-central.storage-download.googleapis.com/maven2") }
        mavenCentral()
        gradlePluginPortal()
    }
}
dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        maven { url = uri("https://maven-central.storage-download.googleapis.com/maven2") }
        mavenCentral()
    }
}
rootProject.name = "ResidentEvil2Recomp"
include(":app")
// Keep Maven Central's Google-hosted mirror first to avoid CI HTTP 429 throttling.
