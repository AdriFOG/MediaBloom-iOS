
// MARK: - BloomAudio Inspector 2.1
private struct MBInspector2View: View {
    let english: Bool
    @AppStorage("MediaBloomInspector2Enabled", store: LCUtils.appGroupUserDefault) private var enabled = false
    @AppStorage("MediaBloomInspector2Trace", store: LCUtils.appGroupUserDefault) private var trace = false
    @AppStorage("MediaBloomInspector2Log", store: LCUtils.appGroupUserDefault) private var log = ""
    private func t(_ es: String, _ en: String) -> String { english ? en : es }
    var body: some View {
        Form {
            Section {
                Toggle(t("Inspector de Spotify", "Spotify inspector"), isOn: $enabled)
                Toggle(t("Rastreo avanzado de AudioUnit", "Advanced AudioUnit tracing"), isOn: $trace)
                    .disabled(!enabled)
                Text(t("El modo normal observa reproductores y estado. El avanzado cuenta llamadas de AudioUnit del ejecutable verificado de Spotify 9.2.6. Es experimental: si falla, desactívalo y vuelve a abrir Spotify.",
                       "Normal mode observes players and state. Advanced mode counts AudioUnit calls in the verified Spotify 9.2.6 executable. Experimental: if it fails, turn it off and reopen Spotify."))
                    .font(.footnote).foregroundStyle(.secondary)
                Text(t("Cierra Spotify por completo al cambiar estos ajustes. Reproduce 15 segundos, pausa, reanuda y mueve el volumen. Regresa aquí y copia el registro. No se graba audio.",
                       "Fully close Spotify after changing these settings. Play for 15 seconds, pause, resume and change volume. Return here and copy the log. No audio is recorded."))
                    .font(.footnote).foregroundStyle(.secondary)
            }
            Section(header: Text(t("Registro", "Log"))) {
                Button(t("Copiar diagnóstico", "Copy diagnostics")) { UIPasteboard.general.string = log }
                    .disabled(log.isEmpty)
                Button(t("Limpiar registro", "Clear log"), role: .destructive) {
                    log = ""
                    LCUtils.appGroupUserDefault.synchronize()
                }.disabled(log.isEmpty)
                Text(log.isEmpty ? t("Sin datos todavía", "No data yet") : log)
                    .font(.system(.caption2, design: .monospaced))
                    .textSelection(.enabled)
            }
        }
        .navigationTitle("BloomAudio Inspector 2.1")
        .onChange(of: enabled) { _ in LCUtils.appGroupUserDefault.synchronize() }
        .onChange(of: trace) { _ in LCUtils.appGroupUserDefault.synchronize() }
    }
}
