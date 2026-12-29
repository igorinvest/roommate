import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

// Yours, and not in git: the app's ID and the key it is signed with. See README.md.
val own = Properties().apply {
    val file = rootProject.file("roommate.properties")
    if (file.exists()) file.inputStream().use { load(it) }
}

android {
    namespace = "org.roommate.app"
    compileSdk {
        version = release(37) { minorApiLevel = 2 }
    }
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = own.getProperty("applicationId", "org.example.roommate")
        minSdk = 29
        targetSdk = 37
        versionCode = own.getProperty("versionCode", "1").toInt()
        versionName = own.getProperty("versionName", "1")
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        externalNativeBuild {
            cmake {
                targets += "roommate_android"
                arguments += listOf(
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DANDROID_STL=c++_static",
                    "-DROOMMATE_BUILD_APP_TUNNEL=ON", "-DROOMMATE_BUILD_CLI=OFF",
                    "-DROOMMATE_BUILD_MANAGER=OFF", "-DROOMMATE_BUILD_APP_SERVICE=OFF",
                )
            }
        }
    }

    // The C++ client.
    externalNativeBuild {
        cmake {
            path = file("../../../CMakeLists.txt")
            version = "4.1.2"
            buildStagingDirectory = file("../../../build/android/native")
        }
    }

    signingConfigs {
        if (own.containsKey("storeFile")) {
            create("own") {
                storeFile = rootProject.file(own.getProperty("storeFile"))
                storePassword = own.getProperty("storePassword")
                keyAlias = own.getProperty("keyAlias")
                keyPassword = own.getProperty("keyPassword")
            }
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            signingConfig = signingConfigs.findByName("own")
        }
    }
    buildFeatures { compose = true }
    dependenciesInfo { includeInApk = false }
}

dependencies {
    implementation(platform("androidx.compose:compose-bom:2026.12.00"))
    implementation("androidx.compose.material3:material3")
    implementation("androidx.activity:activity-compose:1.13.1")
    testImplementation("junit:junit:4.13.2")
}
