// swift-tools-version:5.9
// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2026 Polefront Software
//
// Pare: C core (CPare), Swift API (Pare), command-line tool (pare) and tests.
//
// Determinism (Docs/Spec.md 11.2): the C sources turn off floating-point
// contraction with `#pragma STDC FP_CONTRACT OFF`, which clang honours. No
// unsafe flags are used, so the package can be a versioned dependency.
// pare_self_check() (called by every encoder) refuses to run if
// contraction is on anyway.

import PackageDescription

let package = Package(
    name: "Pare",
    platforms: [
        .macOS(.v13),
        .iOS(.v16),
    ],
    products: [
        .library(name: "Pare", targets: ["Pare"]),
        .library(name: "CPare", targets: ["CPare"]),
        .executable(name: "pare", targets: ["pare-cli"]),
    ],
    targets: [
        .target(
            name: "CPare",
            path: "Sources/CPare",
            publicHeadersPath: "include"
        ),
        .target(
            name: "Pare",
            dependencies: ["CPare"],
            path: "Sources/Pare"
        ),
        .executableTarget(
            name: "pare-cli",
            dependencies: ["CPare"],
            path: "Sources/pare-cli"
        ),
        // Generated test signals and determinism vectors, shared with the
        // C tests (Tests/CTests, built by the Makefile).
        .target(
            name: "CPareTestSupport",
            dependencies: ["CPare"],
            path: "Tests/CPareTestSupport",
            publicHeadersPath: "include"
        ),
        .testTarget(
            name: "PareTests",
            dependencies: ["Pare", "CPare", "CPareTestSupport"],
            path: "Tests/PareTests"
        ),
    ],
    cLanguageStandard: .c11
)
