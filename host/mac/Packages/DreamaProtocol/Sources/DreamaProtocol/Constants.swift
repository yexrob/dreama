import Foundation

/// Constants from the "常量" section of the spec.
public enum DreamaConstants {
    public static let serviceType = "_dreama-host._tcp"
    public static let defaultControlPort: UInt16 = 48100
    public static let alpn = "dreama-host/1"
    public static let magic: UInt32 = 0x4452_4D48 // "DRMH"
    public static let protocolVersion: UInt16 = 1
    public static let protocolMinorVersion: UInt8 = 2
    /// Wire limit of `extraScreens` (`u8`); runtime limits are discovered on Mac and headset.
    public static let maxExtraScreensWire: UInt8 = 255

    public static let mediaVersion: UInt8 = 1
    public static let directionHostToClient: UInt32 = 1
    public static let directionClientToHost: UInt32 = 2

    public static let replayWindow = 1024
    public static let retransmitRetentionNs: UInt64 = 300_000_000

    public static let pinDigits: UInt8 = 6
    public static let pinRounds = 20
    /// How long pairing stays open after the user opens it on the Mac (PAIR_START is refused with
    /// PAIR_RESULT(5) otherwise).
    public static let pairingWindowSec: UInt16 = 120
    /// PAIR_START → first PAIR_COMMIT_C (the PIN's validity, PAIR_READY.timeoutSec).
    public static let pinTimeoutSec: UInt16 = 60
    /// First PAIR_COMMIT_C → PAIR_DONE: a real headset runs the 20 rounds in well under a second.
    public static let pairingRoundsTimeoutNs: UInt64 = 10_000_000_000
    public static let pairingMaxFailures = 5
    public static let pairingFailureWindowNs: UInt64 = 600_000_000_000
    public static let pairingLockoutNs: UInt64 = 600_000_000_000
    /// Per source address: after a pairing attempt that did not succeed, the next PAIR_START waits
    /// 5 s, doubling with every further failure up to 10 minutes.
    public static let pairingBackoffBaseNs: UInt64 = 5_000_000_000
    public static let pairingBackoffMaxNs: UInt64 = 600_000_000_000

    public static let mediaPauseAfterNs: UInt64 = 3_000_000_000
    public static let mediaStopAfterNs: UInt64 = 13_000_000_000
    public static let controlIdleTimeoutNs: UInt64 = 10_000_000_000
    public static let tlsHandshakeTimeoutNs: UInt64 = 5_000_000_000
    public static let helloTimeoutNs: UInt64 = 5_000_000_000
    /// Control connections of paired headsets.
    public static let maxControlConnections = 4
    /// Connections still in the TLS handshake or not paired; when full, the source holding the most
    /// of them gives up its oldest one that is not pairing.
    public static let maxUnpairedConnections = 8
    /// Connections from one source address still in the TLS handshake; one more closes that
    /// source's oldest handshake.
    public static let maxHandshakingPerSource = 2
    /// An unpaired connection is closed after this long, unless a pairing on it is in progress.
    public static let unpairedLifetimeNs: UInt64 = 30_000_000_000
}

public enum WireLimits {
    /// Control frame `length` (type + payload) bounds.
    public static let minFrameLength = 1
    public static let maxFrameLength = 65536
    /// String caps: 256 bytes, except TEXT (0x45) which allows 4096.
    public static let maxString = 256
    public static let maxTextString = 4096
    /// UDP datagram cap and derived plaintext cap (1400 - 16 header - 16 tag).
    public static let maxDatagram = 1400
    public static let mediaHeaderSize = 16
    public static let gcmTagSize = 16
    public static let maxMediaPlaintext = maxDatagram - mediaHeaderSize - gcmTagSize // 1368
    /// Fragment header (VIDEO / DEPTH) and the per-fragment data cap.
    public static let fragmentHeaderSize = 32
    public static let maxFragmentData = maxMediaPlaintext - fragmentHeaderSize // 1336
    /// Sanity cap for a single reassembled frame (well above a 4K HEVC IDR).
    public static let maxFrameSize = 16 * 1024 * 1024
}
