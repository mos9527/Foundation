plugins {
    id("com.android.application")
}

val foundationAssets = layout.buildDirectory.dir("generated/foundationAssets")

android {
    namespace = "foundation.examples"
    compileSdk = 34
    sourceSets["main"].assets.setSrcDirs(listOf(foundationAssets))

    // CI pins the NDK to the version present on the runner image; unset locally.
    System.getenv("FOUNDATION_ANDROID_NDK_VERSION")?.takeIf { it.isNotBlank() }?.let { ndkVersion = it }

    defaultConfig {
        applicationId = "foundation.examples"
        minSdk = 33
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"

        externalNativeBuild {
            cmake {
                arguments(
                    "-DANDROID_STL=c++_shared",
                    "-DFOUNDATION_ANDROID_ASSETS_DIR=${foundationAssets.get().asFile.invariantSeparatorsPath}",
                    "-DFOUNDATION_WITH_EXAMPLES=ON",
                    "-DFOUNDATION_RHIVULKAN_VALIDATION_LAYER=OFF",
                    "-DFOUNDATION_WITH_JOLT_EXAMPLES=ON",
                    "-DANDROID_PLATFORM=android-33",
                    "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384",
                    "-DCMAKE_EXE_LINKER_FLAGS=-Wl,-z,max-page-size=16384",
                    "-Wno-deprecated"
                )
                // BEGIN GENERATED ANDROID EXAMPLE TARGETS
                targets(
                    "ExampleRenderer_JoltPhysics",
                    "ExampleRenderer_Dynamic",
                    "ExampleRenderer_Gltf",
                    "ExampleRenderer_Probes",
                    "ExampleRenderer_Materials",
                    "ExampleRenderer_OIT",
                    "ExampleRenderer_Volume",
                    "Example_BindlessSimple",
                    "Example_DebugText",
                    "Example_SDF2D",
                    "Example_MipGeneration",
                    "Example_AutodiffSimple",
                    "Example_Triangle",
                    "Example_ImGui",
                    "Example_MandelbrotCompute",
                    "Example_CIEChromacity"
                )
                // END GENERATED ANDROID EXAMPLE TARGETS
            }
        }
        
        ndk {
            abiFilters.add("arm64-v8a")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "3.26.0+"
        }
    }
    
    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }
    
    // Asset file descriptors expose offsets only for uncompressed APK entries.
    androidResources {
        noCompress.add("")
    }
}

afterEvaluate {
    tasks.matching { it.name.startsWith("merge") && it.name.endsWith("Assets") }.configureEach {
        val variantName = name.removePrefix("merge").removeSuffix("Assets")
        val nativeVariant = variantName.removeSuffix("AndroidTest").removeSuffix("UnitTest")
        tasks.findByName("externalNativeBuild$nativeVariant")?.let { dependsOn(it) }
    }
}
