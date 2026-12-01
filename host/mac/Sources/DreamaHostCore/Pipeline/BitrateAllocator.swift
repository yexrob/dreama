import Foundation

/// Splits the stream's total bitrate budget across primary (screen 0) and active secondary screens.
///
/// Policy:
/// - Single screen: primary gets 100 % of `totalKbps`.
/// - Up to 3 total screens (1–2 secondaries): primary keeps 60 %, the remaining 40 % is split evenly.
/// - Beyond 3 screens (≥ 3 secondaries): primary keeps at least 40 %, the rest is split evenly.
/// - Re-run whenever AIMD adapts total bitrate, `SET_STREAM_PARAMS` changes the ceiling, or a
///   secondary screen drops mid-session.
public enum BitrateAllocator {
    public static let primaryShareUpTo3: Double = 0.60
    public static let primaryShareBeyond3: Double = 0.40
    public static let minTotalKbps: UInt32 = 2_000
    public static let minPrimaryKbps: UInt32 = 1_500
    public static let minSecondaryKbps: UInt32 = 500

    public static func primaryShare(forTotalScreens totalScreens: Int) -> Double {
        if totalScreens <= 1 { return 1.0 }
        if totalScreens <= 3 { return primaryShareUpTo3 }
        return primaryShareBeyond3
    }

    public static func allocate(totalKbps: UInt32, secondaryScreens: [UInt8]) -> [UInt8: UInt32] {
        let clampedTotal = max(minTotalKbps, totalKbps)
        let uniqueSecondaries = Array(Set(secondaryScreens.filter { $0 > 0 })).sorted()
        guard !uniqueSecondaries.isEmpty else {
            return [0: clampedTotal]
        }

        let share = primaryShare(forTotalScreens: 1 + uniqueSecondaries.count)
        let primary = max(minPrimaryKbps, UInt32((Double(clampedTotal) * share).rounded()))
        let remainder = clampedTotal > primary ? clampedTotal - primary : 0
        let perSecondary = max(minSecondaryKbps, remainder / UInt32(uniqueSecondaries.count))

        var out: [UInt8: UInt32] = [0: primary]
        for s in uniqueSecondaries {
            out[s] = perSecondary
        }
        return out
    }
}
