import DreamaHostCore
import Foundation
#if canImport(DreamaHostServer)
import DreamaHostServer
#endif

/// `serve`: the full host (pipeline + network server) without UI, for the fake client and the
/// Kotlin interop test. `--pin-file` writes the pairing PIN (mode 0600) while a pairing is
/// pending and deletes it when the pairing ends. This exists for tests only; the menu-bar app
/// never writes the PIN anywhere.
///
/// Pairing stays open for the whole run (no 120 s deadline, not closed by a successful pairing),
/// as if the user had chosen 「配对新头显…」 and never stopped: any number of test clients can pair,
/// one at a time. The menu-bar app opens it only on that explicit choice.
func runServe(_ args: Args) throws {
    #if canImport(DreamaHostServer)
    let (capture, captureLabel) = try parseCapture(args)
    var options = HostService.Options()
    options.capture = capture
    options.model = try parseModel(args)
    options.requireHardwareEncoder = !args.flag("--software")
    let port = UInt16(try args.int("--port", 48100))
    let stateDir = try args.value("--state-dir").map { URL(fileURLWithPath: $0, isDirectory: true) }
        ?? FileManager.default.temporaryDirectory.appendingPathComponent("dreama-host-bench-\(getpid())", isDirectory: true)
    let pinFile = try args.value("--pin-file").map { URL(fileURLWithPath: $0) }
    let duration = try args.double("--duration", 0)
    let advertise = !args.flag("--no-mdns")
    let loss = try args.double("--loss", 0)
    try args.finish()
    try FileManager.default.createDirectory(at: stateDir, withIntermediateDirectories: true,
                                            attributes: [.posixPermissions: 0o700])
    options.stateDirectory = stateDir

    let service = HostService(options: options, injector: NullInjector())
    service.loadModel()
    let pinWriter = PinFileWriter(url: pinFile)
    let server = try HostServerBridge.start(service: service, port: port, stateDirectory: stateDir,
                                            hostName: "dreama-host-bench", advertise: advertise,
                                            pairingObserver: pinWriter.observe, downlinkLossPct: loss)
    server.server.openPairing(durationSec: nil, closeAfterPairing: false)
    print("serving on port \(server.controlPort), capture \(captureLabel), host fingerprint "
          + "\(server.hostFingerprintHex.prefix(16))")
    var sources: [DispatchSourceSignal] = []
    let stop = {
        service.stopStream()
        server.stop()
        pinWriter.remove()
        exit(0)
    }
    for sig in [SIGTERM, SIGINT] {
        signal(sig, SIG_IGN)
        let s = DispatchSource.makeSignalSource(signal: sig, queue: .main)
        s.setEventHandler(handler: stop)
        s.resume()
        sources.append(s)
    }
    if duration > 0 { DispatchQueue.main.asyncAfter(deadline: .now() + duration, execute: stop) }
    withExtendedLifetime(sources) { dispatchMain() }
    #else
    _ = args
    throw BenchError("serve needs the network server (DreamaHostServer), which this build does not include")
    #endif
}

/// Writes the pending PIN to a file for automated pairing; removes it when pairing ends.
final class PinFileWriter {
    let url: URL?
    init(url: URL?) { self.url = url }

    func observe(_ pin: String?) {
        guard let url else { return }
        guard let pin else {
            remove()
            return
        }
        let tmp = url.appendingPathExtension("tmp")
        FileManager.default.createFile(atPath: tmp.path, contents: Data(pin.utf8), attributes: [.posixPermissions: 0o600])
        _ = try? FileManager.default.replaceItemAt(url, withItemAt: tmp)
        if !FileManager.default.fileExists(atPath: url.path) { try? FileManager.default.moveItem(at: tmp, to: url) }
    }

    func remove() {
        guard let url else { return }
        try? FileManager.default.removeItem(at: url)
    }
}
