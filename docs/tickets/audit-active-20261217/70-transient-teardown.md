# [P0] FrameTransient: certificare teardown reale su warm daemon, errori e percorso DirectYUV

**Baseline:** fe1685172. **Stato:** aperto; verifica runtime necessaria.
**Issue:** [#70](https://github.com/Marcuss-ops/Chronon3d/issues/70)

## Evidenza su fe1685172
`video_export_native.cpp` chiama `release_frame_transient_registry_entries` dopo loop/encoder close nel ramo native encoder && renderer_ptr. `transient_surface_cleanup.hpp` libera le entry FrameTransient. Il test nuovo `tests/cli/test_surface_registry_zero_leak.cpp` prova helper e 50 iterazioni con cleanup invocato a mano, non il percorso reale del daemon. Early return prima di preparation e DirectYUV senza renderer_ptr meritano verifica, non sono leak già dimostrati. Il leak storico ~9 handle/frame è corretto nel percorso nominale, ma nessun batch post-deploy documentato.
## Soluzione
1. Riprodurre il benchmark storico su binario Release pinned, con `doctor --json`, test plan overlay e daemon caldo. Misurare registry_live_handles, lifetime per classe, RSS/VRAM, surfaces_created, dopo ogni job e frame peak; confrontare con fixed baseline e warmup.
2. Costruire test integration su export nativo reale, DirectYUV, cancel mid-frame, errore prepare, encoder close fail, Vulkan submission fail e ripetuti job nello stesso daemon. Acquisire fence/encoder completion prima di release. Verificare che tutti i return/exception path puliscano solo risorse di quel job senza invalidare JobPersistent o altri in-flight.
3. Se un percorso perde entry, centralizzare il teardown in guard RAII con ownership/job e ordering espliciti, idempotente; non liberare globalmente surface ancora in uso. Propagare failure nel report/health e quarantine daemon se stato non recuperabile; nessun successo falso. Evitare nuova cache o lifetime class ad hoc.
4. Aggiungere fixture che esercita l'exporter, non solo il registry helper; test CTest sul preset video-test, build Release e ASan/UBSan dove supportato. Test anche bitstream pix_fmt/AVCC con ffprobe, senza confondere formato hardware e codificato.
## Chiusura
Almeno 100 render piccoli consecutivi per daemon + longform rappresentativo, zero delta persistente FrameTransient a fine job, JobPersistent validi, memoria plateau dopo warmup, zero regressioni visuali o errori NVENC. Allegare SHAs, CTest output, serie temporale, artifact hash e rollback binario precedente solo se sicuro. Collegato a PipelineGen perf audit 01/04.
