// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2026 Polefront Software
//
// Thin Swift API over the CPare C core. The behaviour is defined in
// Docs/Spec.md; this file only wraps the C functions.

import CPare

/// An error from the Pare core. `code` is the stable `pare_status` number.
public struct PareError: Error, Equatable, CustomStringConvertible {
    public let code: Int
    public let message: String

    init(_ status: pare_status) {
        code = Int(status.rawValue)
        message = String(cString: pare_status_string(status))
    }

    public var description: String { "Pare error \(code): \(message)" }
}

@inline(__always)
private func check(_ status: pare_status) throws {
    if status != PARE_OK {
        throw PareError(status)
    }
}

/// Quality presets (Spec 9).
public enum ParePreset: UInt8, CaseIterable, Sendable {
    case high = 0
    case standard = 1
    case portable = 2

    var cValue: pare_preset {
        switch self {
        case .high: return PARE_PRESET_HIGH
        case .standard: return PARE_PRESET_STANDARD
        case .portable: return PARE_PRESET_PORTABLE
        }
    }
}

/// Channel modes (Spec 8).
public enum PareChannelMode: UInt8, Sendable {
    case independent = 0
    case linked = 1

    var cValue: pare_channel_mode {
        self == .linked ? PARE_CHANNELS_LINKED : PARE_CHANNELS_INDEPENDENT
    }
}

/// The parameters of one run (Spec 9.1).
public struct PareConfiguration: Equatable, Sendable {
    /// The preset these values came from, or nil for custom values.
    public var preset: ParePreset?
    public var gain: Double
    public var highFrequency: UInt32
    public var guardBits: UInt8
    public var errorAllowance: UInt8
    public var channelMode: PareChannelMode

    public init(preset: ParePreset, channelMode: PareChannelMode = .independent) {
        var c = pare_config()
        // A listed preset always succeeds.
        _ = pare_config_preset(preset.cValue, &c)
        self.preset = preset
        gain = c.gain
        highFrequency = c.f_hi
        guardBits = c.guard_bits
        errorAllowance = c.error_allowance
        self.channelMode = channelMode
    }

    var cValue: pare_config {
        var c = pare_config()
        c.preset = preset?.cValue ?? PARE_PRESET_CUSTOM
        c.gain = gain
        c.f_hi = highFrequency
        c.guard_bits = guardBits
        c.error_allowance = errorAllowance
        c.channel_mode = channelMode.cValue
        return c
    }
}

/// What set the final number of bits for a block and channel.
public enum PareLimit: UInt8, Sendable {
    case silent = 0, floor, depth, busy, check, linked
}

/// Statistics for one block and one channel.
public struct PareBlockInfo: Sendable {
    public let blockIndex: UInt64
    public let firstFrame: UInt64
    public let frames: Int
    public let channel: Int
    public let noiseFloor: Double
    public let b0: Int
    public let b1: Int
    public let bitsRemoved: Int
    public let inputZeroBits: Int
    public let isSilent: Bool
    public let limit: PareLimit
    public let clipGuardCount: Int

    init(_ i: pare_block_info) {
        blockIndex = i.block_index
        firstFrame = i.first_frame
        frames = Int(i.frames)
        channel = Int(i.channel)
        noiseFloor = i.noise_floor
        b0 = Int(i.b0)
        b1 = Int(i.b1)
        bitsRemoved = Int(i.bits_removed)
        inputZeroBits = Int(i.input_zero_bits)
        isSilent = i.silent != 0
        limit = PareLimit(rawValue: i.limit) ?? .floor
        clipGuardCount = Int(i.clip_guard_count)
    }
}

/// The `pare` chunk (Spec 10.3).
public struct PareChunk: Equatable, Sendable {
    public enum Role: UInt8, Sendable { case processed = 0, correction = 1 }

    public var version: UInt16
    public var role: Role
    public var preset: UInt8
    public var channelMode: UInt8
    public var gain: Double
    public var highFrequency: UInt32
    public var guardBits: UInt8
    public var errorAllowance: UInt8
    public var frames: UInt64
    public var originalSHA256: [UInt8]
    public var processedSHA256: [UInt8]

    init(_ c: pare_chunk) {
        var copy = c
        version = c.version
        role = Role(rawValue: c.role) ?? .processed
        preset = c.preset
        channelMode = c.channel_mode
        gain = c.gain
        highFrequency = c.f_hi
        guardBits = c.guard_bits
        errorAllowance = c.error_allowance
        frames = c.frames
        originalSHA256 = withUnsafeBytes(of: &copy.original_sha256) { Array($0) }
        processedSHA256 = withUnsafeBytes(of: &copy.processed_sha256) { Array($0) }
    }

    var cValue: pare_chunk {
        var c = pare_chunk()
        c.version = version
        c.role = role.rawValue
        c.preset = preset
        c.channel_mode = channelMode
        c.gain = gain
        c.f_hi = highFrequency
        c.guard_bits = guardBits
        c.error_allowance = errorAllowance
        c.frames = frames
        withUnsafeMutableBytes(of: &c.original_sha256) { dst in
            for (i, v) in originalSHA256.prefix(32).enumerated() { dst[i] = v }
        }
        withUnsafeMutableBytes(of: &c.processed_sha256) { dst in
            for (i, v) in processedSHA256.prefix(32).enumerated() { dst[i] = v }
        }
        return c
    }

    /// Decode a chunk payload of at least 96 bytes.
    public init(decoding bytes: [UInt8]) throws {
        var c = pare_chunk()
        let status = bytes.withUnsafeBufferPointer { buf in
            pare_chunk_decode(buf.baseAddress, buf.count, &c)
        }
        try check(status)
        self.init(c)
    }

    /// The 96-byte chunk payload, little-endian.
    public func encoded() -> [UInt8] {
        var c = cValue
        var out = [UInt8](repeating: 0, count: Int(PARE_CHUNK_SIZE))
        out.withUnsafeMutableBufferPointer { buf in
            pare_chunk_encode(&c, buf.baseAddress)
        }
        return out
    }

    /// The same fields as Vorbis comments for FLAC, in a fixed order.
    public func vorbisComments() -> [(key: String, value: String)] {
        var c = cValue
        let needed = pare_chunk_format_vorbis(&c, nil, 0)
        var buf = [CChar](repeating: 0, count: needed + 1)
        _ = buf.withUnsafeMutableBufferPointer { b in
            pare_chunk_format_vorbis(&c, b.baseAddress, b.count)
        }
        let text = buf.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
        var result: [(key: String, value: String)] = []
        for line in text.split(separator: "\n") {
            guard let eq = line.firstIndex(of: "=") else { continue }
            result.append((key: String(line[..<eq]), value: String(line[line.index(after: eq)...])))
        }
        return result
    }
}

/// Streaming encoder. Write interleaved samples, call `finish()` once,
/// and read processed and correction samples as they become ready.
///
/// Not thread-safe: use one encoder from one thread at a time.
public final class PareEncoder {
    public let configuration: PareConfiguration
    public let bitDepth: Int
    public let sampleRate: Int
    public let channels: Int

    /// Called once per block and channel, in block order.
    public var onBlock: ((PareBlockInfo) -> Void)?

    private var encoder: OpaquePointer?

    public init(configuration: PareConfiguration, bitDepth: Int, sampleRate: Int,
                channels: Int) throws {
        guard bitDepth > 0, sampleRate > 0, channels > 0,
              sampleRate <= Int(UInt32.max) else {
            throw PareError(PARE_ERR_ARGUMENT)
        }
        self.configuration = configuration
        self.bitDepth = bitDepth
        self.sampleRate = sampleRate
        self.channels = channels
        var cfg = configuration.cValue
        var enc: OpaquePointer?
        try check(pare_encoder_create(&cfg, CUnsignedInt(bitDepth), UInt32(sampleRate),
                                      CUnsignedInt(channels), &enc))
        encoder = enc
        let user = Unmanaged.passUnretained(self).toOpaque()
        pare_encoder_set_block_callback(enc, { user, info in
            guard let user = user, let info = info else { return }
            let me = Unmanaged<PareEncoder>.fromOpaque(user).takeUnretainedValue()
            me.onBlock?(PareBlockInfo(info.pointee))
        }, user)
    }

    deinit {
        pare_encoder_destroy(encoder)
    }

    /// Write interleaved frames (count must be a multiple of `channels`).
    public func write(_ interleaved: UnsafeBufferPointer<Int32>) throws {
        guard interleaved.count % channels == 0 else { throw PareError(PARE_ERR_ARGUMENT) }
        try check(pare_encoder_write(encoder, interleaved.baseAddress, interleaved.count / channels))
    }

    public func write(_ interleaved: [Int32]) throws {
        try interleaved.withUnsafeBufferPointer { try write($0) }
    }

    /// Mark the end of the input. All remaining blocks are processed.
    public func finish() throws {
        try check(pare_encoder_finish(encoder))
    }

    /// Frames ready to read.
    public var availableFrames: Int { pare_encoder_available(encoder) }

    /// Frames written so far.
    public var framesWritten: UInt64 { pare_encoder_frames(encoder) }

    /// Read up to `maxFrames` ready frames into the buffers (either may be
    /// nil). Each buffer needs room for maxFrames * channels samples.
    /// Returns the number of frames read.
    public func read(processed: UnsafeMutablePointer<Int32>?, correction: UnsafeMutablePointer<Int32>?,
                     maxFrames: Int) -> Int {
        pare_encoder_read(encoder, processed, correction, maxFrames)
    }

    /// Read all ready frames.
    public func readAvailable() -> (processed: [Int32], correction: [Int32]) {
        let n = availableFrames
        var p = [Int32](repeating: 0, count: n * channels)
        var c = [Int32](repeating: 0, count: n * channels)
        let got = p.withUnsafeMutableBufferPointer { pb in
            c.withUnsafeMutableBufferPointer { cb in
                pare_encoder_read(encoder, pb.baseAddress, cb.baseAddress, n)
            }
        }
        if got < n {
            p.removeLast((n - got) * channels)
            c.removeLast((n - got) * channels)
        }
        return (p, c)
    }

    /// SHA-256 of the original and the processed PCM. Valid after finish().
    public func digests() throws -> (original: [UInt8], processed: [UInt8]) {
        var o = [UInt8](repeating: 0, count: 32)
        var p = [UInt8](repeating: 0, count: 32)
        let status = o.withUnsafeMutableBufferPointer { ob in
            p.withUnsafeMutableBufferPointer { pb in
                pare_encoder_digests(encoder, ob.baseAddress, pb.baseAddress)
            }
        }
        try check(status)
        return (o, p)
    }

    /// The `pare` chunk for the processed or the correction file. Valid
    /// after finish().
    public func chunk(role: PareChunk.Role) throws -> PareChunk {
        var c = pare_chunk()
        try check(pare_encoder_chunk(encoder, role.rawValue, &c))
        return PareChunk(c)
    }
}

/// Whole-buffer helpers.
public enum Pare {
    public static let specVersion = Int(PARE_SPEC_VERSION)
    public static let blockFrames = Int(PARE_BLOCK_FRAMES)

    /// Check the cosine table and the floating-point mode.
    public static func selfCheck() throws {
        try check(pare_self_check())
    }

    public struct Result {
        public var processed: [Int32]
        public var correction: [Int32]
        public var blocks: [PareBlockInfo]
        public var processedChunk: PareChunk
        public var correctionChunk: PareChunk
    }

    /// Process a whole interleaved buffer.
    public static func encode(_ interleaved: [Int32], configuration: PareConfiguration,
                              bitDepth: Int, sampleRate: Int, channels: Int) throws -> Result {
        let encoder = try PareEncoder(configuration: configuration, bitDepth: bitDepth,
                                      sampleRate: sampleRate, channels: channels)
        var blocks: [PareBlockInfo] = []
        encoder.onBlock = { blocks.append($0) }
        var processed: [Int32] = []
        var correction: [Int32] = []
        processed.reserveCapacity(interleaved.count)
        correction.reserveCapacity(interleaved.count)
        try encoder.write(interleaved)
        try encoder.finish()
        let out = encoder.readAvailable()
        processed += out.processed
        correction += out.correction
        let processedChunk = try encoder.chunk(role: .processed)
        let correctionChunk = try encoder.chunk(role: .correction)
        return Result(processed: processed, correction: correction, blocks: blocks,
                      processedChunk: processedChunk, correctionChunk: correctionChunk)
    }

    /// processed + correction, with a range check (Spec 10.4).
    public static func restore(processed: [Int32], correction: [Int32],
                               bitDepth: Int) throws -> [Int32] {
        guard processed.count == correction.count else { throw PareError(PARE_ERR_MISMATCH) }
        var out = [Int32](repeating: 0, count: processed.count)
        let status = processed.withUnsafeBufferPointer { p in
            correction.withUnsafeBufferPointer { c in
                out.withUnsafeMutableBufferPointer { o in
                    pare_restore_samples(p.baseAddress, c.baseAddress, p.count,
                                         CUnsignedInt(bitDepth), o.baseAddress)
                }
            }
        }
        try check(status)
        return out
    }

    /// SHA-256 of samples as little-endian integers of bitDepth/8 bytes.
    public static func sha256PCM(_ samples: [Int32], bitDepth: Int) -> [UInt8] {
        var ctx = pare_sha256()
        pare_sha256_init(&ctx)
        samples.withUnsafeBufferPointer { buf in
            pare_sha256_update_pcm(&ctx, buf.baseAddress, buf.count, CUnsignedInt(bitDepth))
        }
        var digest = [UInt8](repeating: 0, count: 32)
        digest.withUnsafeMutableBufferPointer { d in
            pare_sha256_final(&ctx, d.baseAddress)
        }
        return digest
    }
}
