import AppKit
import DreamaHostCore
import Foundation
#if canImport(DreamaHostServer)
import DreamaHostServer
#endif

let commandLine: HostCommandLine
do {
    commandLine = try HostCommandLine.parse(Array(CommandLine.arguments.dropFirst()))
} catch {
    FileHandle.standardError.write(Data("\(error)\n".utf8))
    exit(2)
}

DreamaLog.enableFileLogging()
DreamaLog.setEchoToStderr(commandLine.logToStderr || commandLine.headless)

/// The identity and trust store live next to the model: ~/Library/Application Support/Dreama Host.
let stateDirectory = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
    .appendingPathComponent("Dreama Host", isDirectory: true)

var hostOptions = commandLine.options
hostOptions.stateDirectory = stateDirectory
let service = HostService(options: hostOptions)
if let display = commandLine.displayOverride { service.displayOverride = display }

enum LaunchError: Error, CustomStringConvertible {
    case serverNotBuilt
    var description: String { "this build has no network server (DreamaHostServer missing)" }
}

func startServer() throws -> HostServerHandle {
    #if canImport(DreamaHostServer)
    return try HostServerBridge.start(service: service, port: commandLine.port, stateDirectory: stateDirectory,
                                      hostName: Host.current().localizedName ?? "Mac", advertise: true)
    #else
    throw LaunchError.serverNotBuilt
    #endif
}

if commandLine.headless {
    // Same service, no UI (launchd). Never asks for permissions. Pairing needs the menu-bar app,
    // since the PIN is only ever shown on screen.
    DreamaLog.info("Dreama Host \(DreamaHostVersion.string) starting headless")
    service.loadModel()
    let server: HostServerHandle
    do { server = try startServer() } catch {
        DreamaLog.error("cannot start: \(error)")
        exit(1)
    }
    var signalSources: [DispatchSourceSignal] = []
    for sig in [SIGTERM, SIGINT] {
        signal(sig, SIG_IGN)
        let source = DispatchSource.makeSignalSource(signal: sig, queue: .main)
        source.setEventHandler {
            DreamaLog.info("signal \(sig): stopping")
            service.stopStream()
            server.stop()
            exit(0)
        }
        source.resume()
        signalSources.append(source)
    }
    withExtendedLifetime(signalSources) { dispatchMain() }
} else {
    let app = NSApplication.shared
    app.setActivationPolicy(.accessory)
    let menuBar = MenuBarController(service: service, startServer: startServer)
    app.delegate = menuBar
    withExtendedLifetime(menuBar) { app.run() }
}
