import CryptoKit
import Foundation

/// Media packet type codes.
public enum MediaType {
    public static let video: UInt8 = 0x01
    public static let depth: UInt8 = 0x02
    public static let audio: UInt8 = 0x03
    public static let fec: UInt8 = 0x04
    public static let udpPong: UInt8 = 0x05
    public static let udpHello: UInt8 = 0x10
    public static let nack: UInt8 = 0x11
    public static let feedback: UInt8 = 0x12
    public static let keyframeRequest: UInt8 = 0x13
    public static let udpPing: UInt8 = 0x14
    public static let nackScreen: UInt8 = 0x15
    public static let keyframeRequestScreen: UInt8 = 0x16
}

/// The 16-byte clear-text header of every media datagram (also the GCM AAD).
public struct MediaHeader: Equatable, Sendable {
    public static let size = 16
    public var version: UInt8
    public var type: UInt8
    public var flags: UInt16
    public var sessionId: UInt32
    public var counter: UInt64

    public init(version: UInt8 = DreamaConstants.mediaVersion, type: UInt8, flags: UInt16 = 0, sessionId: UInt32, counter: UInt64) {
        self.version = version; self.type = type; self.flags = flags; self.sessionId = sessionId; self.counter = counter
    }

    public func encoded() -> Data {
        var w = ByteWriter(capacity: 16)
        w.u8(version); w.u8(type); w.u16(flags); w.u32(sessionId); w.u64(counter)
        return w.data
    }

    /// Parses the header without touching the ciphertext; nil when the datagram is too short.
    public static func peek(_ datagram: Data) -> MediaHeader? {
        guard datagram.count >= size + WireLimits.gcmTagSize else { return nil }
        var r = ByteReader([UInt8](datagram.prefix(size)))
        guard let v = try? r.u8(), let t = try? r.u8(), let f = try? r.u16(), let s = try? r.u32(), let c = try? r.u64() else { return nil }
        return MediaHeader(version: v, type: t, flags: f, sessionId: s, counter: c)
    }
}

public enum MediaCryptoError: Error, Equatable {
    case tooShort
    case wrongVersion
    case wrongSession
    case authenticationFailed
    case replayed
    case plaintextTooLarge(Int)
    case invalidKey
}

/// AES-256-GCM sealing / opening of media datagrams for one stream session.
/// nonce = u32 direction ‖ u64 counter; AAD = the 16-byte header.
public struct MediaCipher: @unchecked Sendable {
    public let sessionId: UInt32
    private let key: SymmetricKey

    public init(key: Data, sessionId: UInt32) throws {
        guard key.count == 32 else { throw MediaCryptoError.invalidKey }
        self.key = SymmetricKey(data: key)
        self.sessionId = sessionId
    }

    public static func nonce(direction: UInt32, counter: UInt64) -> Data {
        var w = ByteWriter(capacity: 12)
        w.u32(direction); w.u64(counter)
        return w.data
    }

    /// Builds a complete datagram. Throws if the result would exceed 1400 bytes.
    public func seal(type: UInt8, counter: UInt64, direction: UInt32, plaintext: Data) throws -> Data {
        guard plaintext.count <= WireLimits.maxMediaPlaintext else { throw MediaCryptoError.plaintextTooLarge(plaintext.count) }
        let header = MediaHeader(type: type, sessionId: sessionId, counter: counter).encoded()
        let nonce = try AES.GCM.Nonce(data: Self.nonce(direction: direction, counter: counter))
        let box = try AES.GCM.seal(plaintext, using: key, nonce: nonce, authenticating: header)
        var out = header
        out.reserveCapacity(header.count + plaintext.count + 16)
        out.append(box.ciphertext)
        out.append(box.tag)
        return out
    }

    /// Checks version and sessionId first (no decryption for foreign packets), then authenticates.
    /// Replay protection is the caller's job (see `ReplayWindow`) because the window must only be
    /// updated after authentication succeeded.
    public func open(_ datagram: Data, direction: UInt32) throws -> (MediaHeader, Data) {
        guard datagram.count >= MediaHeader.size + WireLimits.gcmTagSize, datagram.count <= 65535 else { throw MediaCryptoError.tooShort }
        guard let header = MediaHeader.peek(datagram) else { throw MediaCryptoError.tooShort }
        guard header.version == DreamaConstants.mediaVersion else { throw MediaCryptoError.wrongVersion }
        guard header.sessionId == sessionId else { throw MediaCryptoError.wrongSession }
        let bytes = Data(datagram) // re-base indices at 0
        let aad = bytes.prefix(MediaHeader.size)
        let ct = bytes.subdata(in: MediaHeader.size..<(bytes.count - WireLimits.gcmTagSize))
        let tag = bytes.subdata(in: (bytes.count - WireLimits.gcmTagSize)..<bytes.count)
        do {
            let nonce = try AES.GCM.Nonce(data: Self.nonce(direction: direction, counter: header.counter))
            let box = try AES.GCM.SealedBox(nonce: nonce, ciphertext: ct, tag: tag)
            let pt = try AES.GCM.open(box, using: key, authenticating: aad)
            return (header, pt)
        } catch {
            throw MediaCryptoError.authenticationFailed
        }
    }
}

/// Anti-replay sliding window over the 64-bit packet counter (RFC 4303 style, 1024 packets wide).
public struct ReplayWindow {
    public let width: Int
    private var highest: UInt64 = 0
    private var bits: [UInt64]

    public init(width: Int = DreamaConstants.replayWindow) {
        self.width = width
        bits = [UInt64](repeating: 0, count: (width + 63) / 64)
    }

    public var highestAccepted: UInt64 { highest }

    /// Whether `counter` would be accepted (does not modify the window).
    public func check(_ counter: UInt64) -> Bool {
        if counter == 0 { return false }
        if counter > highest { return true }
        let delta = highest - counter
        if delta >= UInt64(width) { return false }
        return !bit(Int((counter) % UInt64(width)))
    }

    /// Records an authenticated `counter`. Returns false (and changes nothing) for replays / too-old packets.
    @discardableResult
    public mutating func accept(_ counter: UInt64) -> Bool {
        guard check(counter) else { return false }
        if counter > highest {
            let advance = counter - highest
            if advance >= UInt64(width) {
                for i in 0..<bits.count { bits[i] = 0 }
            } else {
                var c = highest + 1
                while c <= counter { clear(Int(c % UInt64(width))); c += 1 }
            }
            highest = counter
        }
        set(Int(counter % UInt64(width)))
        return true
    }

    private func bit(_ i: Int) -> Bool { bits[i >> 6] & (1 << UInt64(i & 63)) != 0 }
    private mutating func set(_ i: Int) { bits[i >> 6] |= (1 << UInt64(i & 63)) }
    private mutating func clear(_ i: Int) { bits[i >> 6] &= ~(1 << UInt64(i & 63)) }
}
