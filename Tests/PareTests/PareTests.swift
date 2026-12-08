// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2026 Polefront Software
//
// Swift tests for Pare: the Swift API, bit-exact restore on generated
// signals, and the same determinism vectors as the C tests.

import XCTest
import CPare
import CPareTestSupport
@testable import Pare

final class PareTests: XCTestCase {

    private func generate(_ kind: pts_signal, level: Double, freq: UInt32 = 1000,
                          bits: Int, rate: Int, channels: Int, frames: Int,
                          seed: UInt64 = 1) -> [Int32] {
        var params = pts_params()
        params.kind = kind
        params.level = level
        params.freq = freq
        params.seed = seed
        var out = [Int32](repeating: 0, count: max(1, frames * channels))
        let rc = out.withUnsafeMutableBufferPointer { buf in
            pts_generate(&params, CUnsignedInt(bits), UInt32(rate), CUnsignedInt(channels),
                         frames, buf.baseAddress)
        }
        XCTAssertEqual(rc, 0)
        return Array(out.prefix(frames * channels))
    }

    func testSelfCheck() throws {
        try Pare.selfCheck()
    }

    func testPresets() {
        XCTAssertEqual(PareConfiguration(preset: .high).gain, 0.25)
        XCTAssertEqual(PareConfiguration(preset: .standard).gain, 1.0)
        XCTAssertEqual(PareConfiguration(preset: .portable).gain, 4.0)
        XCTAssertEqual(PareConfiguration(preset: .standard).highFrequency, 16000)
    }

    func testBitExactRestore() throws {
        let formats: [(bits: Int, rate: Int)] = [(16, 44100), (24, 96000), (24, 192000)]
        let signals: [(pts_signal, Double)] = [(PTS_MIX, 0.8), (PTS_WHITE, 0.01), (PTS_SILENCE, 0),
                                               (PTS_SQUARE_FS, 1.0)]
        for format in formats {
            for channels in [1, 2] {
                for (kind, level) in signals {
                    for mode in [PareChannelMode.independent, .linked] {
                        let frames = format.rate / 8 + 123
                        let x = generate(kind, level: level, freq: 441, bits: format.bits,
                                         rate: format.rate, channels: channels, frames: frames)
                        let config = PareConfiguration(preset: .portable, channelMode: mode)
                        let result = try Pare.encode(x, configuration: config, bitDepth: format.bits,
                                                     sampleRate: format.rate, channels: channels)
                        XCTAssertEqual(result.processed.count, x.count)
                        let restored = try Pare.restore(processed: result.processed,
                                                        correction: result.correction,
                                                        bitDepth: format.bits)
                        XCTAssertEqual(restored, x)
                        XCTAssertEqual(Pare.sha256PCM(x, bitDepth: format.bits),
                                       result.correctionChunk.originalSHA256)
                        XCTAssertEqual(Pare.sha256PCM(result.processed, bitDepth: format.bits),
                                       result.correctionChunk.processedSHA256)
                        XCTAssertEqual(result.blocks.count, ((frames + 511) / 512) * channels)
                        for info in result.blocks {
                            let step = Int32(1) << Int32(info.bitsRemoved)
                            let start = Int(info.firstFrame)
                            for i in start..<(start + info.frames) {
                                XCTAssertEqual(result.processed[i * channels + info.channel] % step, 0)
                            }
                        }
                    }
                }
            }
        }
    }

    func testShortFiles() throws {
        for frames in [0, 1, 511, 512, 513] {
            let x = generate(PTS_WHITE, level: 0.2, bits: 16, rate: 44100, channels: 2, frames: frames)
            let result = try Pare.encode(x, configuration: PareConfiguration(preset: .standard),
                                         bitDepth: 16, sampleRate: 44100, channels: 2)
            XCTAssertEqual(try Pare.restore(processed: result.processed, correction: result.correction,
                                            bitDepth: 16), x)
        }
    }

    func testUnsupportedInput() {
        let config = PareConfiguration(preset: .standard)
        XCTAssertThrowsError(try PareEncoder(configuration: config, bitDepth: 8, sampleRate: 44100,
                                             channels: 2))
        XCTAssertThrowsError(try PareEncoder(configuration: config, bitDepth: 16, sampleRate: 22050,
                                             channels: 2))
        XCTAssertThrowsError(try PareEncoder(configuration: config, bitDepth: 16, sampleRate: 44100,
                                             channels: 9))
    }

    func testChunkRoundTrip() throws {
        let x = generate(PTS_MIX, level: 0.5, bits: 24, rate: 96000, channels: 2, frames: 5000)
        let result = try Pare.encode(x, configuration: PareConfiguration(preset: .high),
                                     bitDepth: 24, sampleRate: 96000, channels: 2)
        let bytes = result.correctionChunk.encoded()
        XCTAssertEqual(bytes.count, 96)
        let decoded = try PareChunk(decoding: bytes)
        XCTAssertEqual(decoded, result.correctionChunk)
        XCTAssertEqual(decoded.role, .correction)
        let comments = Dictionary(uniqueKeysWithValues: decoded.vorbisComments().map { ($0.key, $0.value) })
        XCTAssertEqual(comments["PARE_GAIN"], "0x1p-2")
        XCTAssertEqual(comments["PARE_FRAMES"], "5000")
    }

    /// The same vectors as the C tests (Spec 14.3). They must match on every
    /// platform, in debug and release builds.
    func testDeterminismVectors() throws {
        let url = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .appendingPathComponent("Vectors/determinism.txt")
        let text = try String(contentsOf: url, encoding: .utf8)
        let expected = text.split(separator: "\n").map(String.init).filter { !$0.hasPrefix("#") && !$0.isEmpty }
        XCTAssertEqual(expected.count, pts_vector_line_count())
        var buffer = [CChar](repeating: 0, count: 512)
        for (index, want) in expected.enumerated() {
            let rc = buffer.withUnsafeMutableBufferPointer { b in
                pts_vector_line(index, b.baseAddress, b.count)
            }
            XCTAssertEqual(rc, 0)
            let got = buffer.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
            XCTAssertEqual(got, want, "vector line \(index)")
        }
    }
}
