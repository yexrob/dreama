// swift-tools-version: 5.10
import PackageDescription

// Dreama Host: standalone Mac streaming server for Dreama (docs/specs/dreama-host-protocol.md).
// Captures the display with ScreenCaptureKit, encodes HEVC/H.264 with VideoToolbox and audio with
// AudioToolbox, computes depth with Depth Anything V2 Small on the Neural Engine, and injects the
// headset's input. System frameworks and the system libz only; no third-party Swift packages.
let package = Package(
    name: "DreamaHost",
    defaultLocalization: "zh-Hans",
    platforms: [
        .macOS(.v13)
    ],
    products: [
        .library(name: "DreamaHostCore", targets: ["DreamaHostCore"]),
        .executable(name: "DreamaHost", targets: ["DreamaHost"]),
        .executable(name: "dreama-host-bench", targets: ["DreamaHostBench"]),
        .executable(name: "dreama-fake-client", targets: ["DreamaFakeClient"])
    ],
    dependencies: [
        // the wire protocol, TLS/UDP server and reference client (built by its own CI job too)
        .package(path: "Packages/DreamaProtocol")
    ],
    targets: [
        .target(
            name: "CGVirtualDisplayShim",
            path: "Sources/CGVirtualDisplayShim",
            publicHeadersPath: "include",
            linkerSettings: [
                .linkedFramework("CoreGraphics"),
                .linkedFramework("Foundation")
            ]
        ),
        .target(
            name: "DreamaHostCore",
            dependencies: ["CGVirtualDisplayShim"],
            path: "Sources/DreamaHostCore",
            resources: [
                // .strings rather than .xcstrings, so the native and the swiftbuild build systems
                // both produce the same zh-Hans.lproj
                .process("Resources")
            ],
            linkerSettings: [
                .linkedFramework("CoreML"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("CoreVideo"),
                .linkedFramework("CoreGraphics"),
                .linkedFramework("Accelerate"),
                .linkedFramework("ScreenCaptureKit"),
                .linkedLibrary("compression"),
                .linkedFramework("VideoToolbox"),
                .linkedFramework("AudioToolbox"),
                .linkedFramework("ApplicationServices"),
                .linkedFramework("IOSurface"),
                .linkedLibrary("z")
            ]
        ),
        .target(
            name: "DreamaHostServer",
            dependencies: ["DreamaHostCore", .product(name: "DreamaNet", package: "DreamaProtocol")],
            path: "Sources/DreamaHostServer"
        ),
        .executableTarget(
            name: "DreamaHost",
            dependencies: ["DreamaHostCore", "DreamaHostServer"],
            path: "Sources/DreamaHost",
            linkerSettings: [
                .linkedFramework("AppKit"),
                .linkedFramework("ServiceManagement")
            ]
        ),
        .executableTarget(
            name: "DreamaHostBench",
            dependencies: ["DreamaHostCore", "DreamaHostServer"],
            path: "Sources/DreamaHostBench"
        ),
        .executableTarget(
            name: "DreamaFakeClient",
            dependencies: ["DreamaHostCore", .product(name: "DreamaNet", package: "DreamaProtocol")],
            path: "Sources/DreamaFakeClient",
            linkerSettings: [.linkedFramework("VideoToolbox"), .linkedFramework("CoreMedia")]
        ),
        .testTarget(
            name: "DreamaHostCoreTests",
            dependencies: ["DreamaHostCore", "DreamaHostServer", .product(name: "DreamaNet", package: "DreamaProtocol")],
            path: "Tests/DreamaHostCoreTests"
        )
    ]
)
