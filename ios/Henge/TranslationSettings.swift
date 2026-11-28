import Darwin
import Foundation
import SwiftUI
import UniformTypeIdentifiers

enum TranslationMode: Int, CaseIterable, Identifiable {
    case jit, persistent, hybrid

    var id: Int { rawValue }

    var title: String {
        switch self {
        case .jit: "Standard JIT"
        case .persistent: "Persistent JIT Cache"
        case .hybrid: "Hybrid AOT + JIT"
        }
    }
}

enum TranslationSettings {
    static let modeKey = "henge.translation.mode"
    static let profilingKey = "henge.translation.profiling"
    static let compressionKey = "henge.translation.compression"
    static let diagnosticsKey = "henge.translation.diagnostics"
    static let diskLimitKey = "henge.translation.diskLimit"
    static let defaultDiskMiB = 32

    static var directory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Translation", isDirectory: true)
    }

    static var imported: URL { directory.appendingPathComponent("imported.hengeaot") }
    static var persistent: URL { directory.appendingPathComponent("persistent.hengeaot") }
    static var profile: URL { directory.appendingPathComponent("translation.hengeprofile") }

    static func prepareDirectory() throws {
        var url = directory
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        var values = URLResourceValues()
        values.isExcludedFromBackup = true
        try url.setResourceValues(values)
    }

    static func configureSession() {
        let defaults = UserDefaults.standard
        let mode = TranslationMode(rawValue: defaults.integer(forKey: modeKey)) ?? .jit
        let profiling = defaults.bool(forKey: profilingKey)
        let diagnostics = defaults.bool(forKey: diagnosticsKey)
        let compression = defaults.bool(forKey: compressionKey)
        let limit = min(128, max(1, defaults.object(forKey: diskLimitKey) as? Int ?? defaultDiskMiB))
        if mode != .jit || profiling {
            do { try prepareDirectory() }
            catch {
                HengeLog.log("translation", "Could not prepare the translation cache directory.")
                henge_vm_translation_configure(0, 0, diagnostics ? 1 : 0, 0, 0, nil, nil, nil)
                return
            }
        }
        henge_vm_translation_configure(Int32(mode.rawValue), profiling ? 1 : 0, diagnostics ? 1 : 0,
                                       compression ? 1 : 0, limit << 20, imported.path, persistent.path, profile.path)
    }

    static func bytes(at url: URL) -> Int {
        (try? url.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0
    }

    static func importCache(_ url: URL, limit: Int) throws {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        try prepareDirectory()
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        let data = try file.read(upToCount: limit + 1) ?? Data()
        guard !data.isEmpty, data.count <= limit else { throw CacheError.size }
        let staging = directory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: staging) }
        try data.write(to: staging)
        guard henge_vm_check_translation_cache(staging.path, limit) == 0 else { throw CacheError.invalid }
        guard rename(staging.path, imported.path) == 0 else { throw CacheError.storage }
        if bytes(at: persistent) > limit - data.count {
            try FileManager.default.removeItem(at: persistent)
        }
    }

    enum CacheError: LocalizedError {
        case size, invalid, storage, profile
        var errorDescription: String? {
            switch self {
            case .size: "The cache is empty or exceeds the disk storage limit."
            case .invalid: "The cache is damaged or uses an incompatible format."
            case .storage: "Henge could not save the translation cache."
            case .profile: "No profile is available. Enable profiling before starting a Mac."
            }
        }
    }
}

struct ExperimentalTranslationSettings: View {
    @AppStorage(TranslationSettings.modeKey) private var mode = TranslationMode.jit
    @AppStorage(TranslationSettings.profilingKey) private var profiling = false
    @AppStorage(TranslationSettings.compressionKey) private var compression = false
    @AppStorage(TranslationSettings.diagnosticsKey) private var diagnostics = false
    @AppStorage(TranslationSettings.diskLimitKey) private var diskLimit = TranslationSettings.defaultDiskMiB
    @AppStorage(JITBootstrap.codeCacheKey) private var codeCacheMB = JITBootstrap.defaultCodeCacheMB
    @AppStorage(JITBootstrap.customCodeCacheKey) private var customCacheMB = 1536
    @State private var importing = false
    @State private var working = false
    @State private var confirmClear = false
    @State private var idle = false
    @State private var profileReady = false
    @State private var importedBytes = 0
    @State private var error: String?

    var body: some View {
        Section("Experimental") {
            Picker("CPU Translation Mode", selection: $mode) {
                ForEach(TranslationMode.allCases) { Text($0.title).tag($0) }
            }
            Toggle("Enable execution profiling", isOn: $profiling)
            if idle && profileReady {
                ShareLink(item: TranslationSettings.profile) {
                    Label("Export translation profile", systemImage: "square.and.arrow.up")
                }
            } else {
                Button("Capture translation profile", action: captureProfile).disabled(idle || working)
                if profileReady {
                    ShareLink(item: TranslationSettings.profile) {
                        Label("Export translation profile", systemImage: "square.and.arrow.up")
                    }
                }
            }
            Button("Import AOT cache") { importing = true }
                .disabled(!idle || working)
            if importedBytes > 0 {
                LabeledContent("Imported cache", value: ByteText.string(UInt64(importedBytes)))
            }
            Button("Clear translation cache", role: .destructive) { confirmClear = true }
                .disabled(!idle || working)

            Picker("Maximum executable cache size", selection: $codeCacheMB) {
                Text("256 MB").tag(256)
                Text("512 MB").tag(512)
                Text("1 GB").tag(1024)
                Text("1.5 GB").tag(1536)
                Text("2 GB").tag(2048)
                Text("Custom").tag(0)
            }
            if codeCacheMB == 0 {
                Stepper("\(customCacheMB) MB", value: $customCacheMB, in: 256...2048, step: 16)
            }
            Stepper("Disk cache limit: \(diskLimit) MB", value: $diskLimit, in: 1...128)
            Toggle("Enable cache compression", isOn: $compression)
            Toggle("Display translation statistics", isOn: $diagnostics)
            if diagnostics { TranslationStatisticsView() }
            Text("Both engines use one executable region and require JIT access. Translation settings apply the next time a Mac starts. The executable region size applies the next time Henge opens.")
                .font(.footnote).foregroundStyle(.secondary)
            if profiling {
                Text("Profiles contain guest instruction bytes and addresses. Share them only with the device that will compile them.")
                    .font(.footnote).foregroundStyle(.secondary)
            }
        }
        .listRowBackground(Desk.card)
        .fileImporter(isPresented: $importing, allowedContentTypes: [.data]) { result in
            let limit = min(128, max(1, diskLimit)) << 20
            perform {
                guard henge_vm_can_start() != 0 else { throw TranslationSettings.CacheError.storage }
                try TranslationSettings.importCache(result.get(), limit: limit)
            }
        }
        .confirmationDialog("Clear translation cache?", isPresented: $confirmClear, titleVisibility: .visible) {
            Button("Clear translation cache", role: .destructive) {
                perform {
                    let fm = FileManager.default
                    for url in [TranslationSettings.imported, TranslationSettings.persistent]
                        where fm.fileExists(atPath: url.path) {
                        try fm.removeItem(at: url)
                    }
                }
            }
        }
        .alert("Translation cache", isPresented: Binding(
            get: { error != nil }, set: { if !$0 { error = nil } }
        )) {
            Button("OK", role: .cancel) { error = nil }
        } message: {
            Text(error ?? "")
        }
        .task {
            while !Task.isCancelled {
                refreshFiles()
                try? await Task.sleep(nanoseconds: 1_000_000_000)
            }
        }
    }

    private func refreshFiles() {
        idle = henge_vm_can_start() != 0
        importedBytes = TranslationSettings.bytes(at: TranslationSettings.imported)
        profileReady = FileManager.default.fileExists(atPath: TranslationSettings.profile.path)
    }

    private func captureProfile() {
        perform {
            try TranslationSettings.prepareDirectory()
            guard henge_vm_export_translation_profile(TranslationSettings.profile.path) == 0
                else { throw TranslationSettings.CacheError.profile }
        }
    }

    private func perform(_ operation: @escaping @Sendable () throws -> Void) {
        working = true
        Task {
            defer {
                working = false
                refreshFiles()
            }
            do { try await Task.detached(priority: .utility) { try operation() }.value }
            catch { self.error = error.localizedDescription }
        }
    }
}

private struct TranslationStatisticsView: View {
    @State private var stats = HengeTranslationStatistics()

    var body: some View {
        Group {
            LabeledContent("AOT import hit rate", value: rate(stats.aot_hits, stats.aot_probes))
            LabeledContent("Resident JIT hit rate", value: rate(stats.jit_hits, stats.dispatcher_lookups))
            LabeledContent("Resident AOT hits", value: stats.resident_aot_hits.formatted())
            LabeledContent("Translation blocks", value: stats.blocks.formatted())
            LabeledContent("Runtime compilation", value: seconds(stats.jit_seconds))
            LabeledContent("AOT cache load", value: seconds(stats.load_seconds))
            LabeledContent("AOT validation and placement", value: seconds(stats.import_seconds))
            LabeledContent("Validation failures", value: stats.validation_failures.formatted())
            LabeledContent("Invalidations", value: stats.invalidations.formatted())
            LabeledContent("Executable region used", value: ByteText.string(stats.executable_bytes))
            LabeledContent("Resident executable memory", value: stats.resident_available != 0
                           ? ByteText.string(stats.resident_executable_bytes) : "—")
            LabeledContent("Disk cache", value: ByteText.string(stats.disk_bytes))
            LabeledContent("Boot to first guest user code", value: stats.boot_seconds > 0 ? seconds(stats.boot_seconds) : "—")
            LabeledContent("Host CPU utilization", value: (stats.host_cpu_percent / 100).formatted(.percent.precision(.fractionLength(1))))
        }
        .task {
            while !Task.isCancelled {
                henge_vm_translation_statistics(&stats)
                try? await Task.sleep(nanoseconds: 1_000_000_000)
            }
        }
    }

    private func rate(_ hits: UInt64, _ probes: UInt64) -> String {
        guard probes > 0 else { return "—" }
        return (Double(hits) / Double(probes)).formatted(.percent.precision(.fractionLength(1)))
    }

    private func seconds(_ value: Double) -> String { String(format: "%.3f s", value) }
}
