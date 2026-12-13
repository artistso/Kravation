pluginManagement {
    repositories {
        google()
        // Google Cloud Storage mirror of Maven Central (prevents HTTP 429 on cloud VMs)
        maven(url = "https://maven-central.storage-download.googleapis.com/maven2/")
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        // Google Cloud Storage mirror of Maven Central (prevents HTTP 429 on cloud VMs)
        maven(url = "https://maven-central.storage-download.googleapis.com/maven2/")
        mavenCentral()
    }
}

rootProject.name = "Kravation"
include(":app")
