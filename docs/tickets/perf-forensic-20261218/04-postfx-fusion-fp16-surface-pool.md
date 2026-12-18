# 04 — [P1] Post-FX: fusione sicura, formati FP16 e pool temporanei

**Stato:** aperto / da implementare o certificare. **Data:** 2026-12-18. **Owner tecnico:** Chronon3d. Fonte: report telemetrico fornito (13–17/12), repository main consultato il 18/12; i dati live non sono stati riletti. I target sono proposti, non risultati già ottenuti.

## Evidenza
src/render_graph/nodes/effect_stack_node_native_detail.cpp:139–215,230–320 crea source/output/scratch e gestisce lifecycle per effetti nativi. A 1080p una superficie RGBA32F pesa 33.177.600 B (~31,6 MiB). Parte di bloom è già FP16; commenti segnalano copy host rimosse e precedenti problemi di teardown. Non inferire allocazioni driver effettive dal solo registry; misurare #70/#71.
## Implementazione
1. Inventariare ogni pass: input/output, dipendenza spaziale, temporal state, order, blend, gamma/HDR, alpha, coordinate e costi GPU/CPU. Dividere operatori elementwise (grid/scanline/vignette se compatibili) da sampling spaziale (chromatic aberration/glitch), bloom/blur e history. Non riordinare compositing.
2. Compilare sequenze contigue fuse solo se il risultato matematico è equivalente; per operatori remap valutare correttamente la catena di coordinate e il sampling precedente (oppure boundary esplicito se non equivalente). Specialization constants/variant key per stack, parametri dinamici in UBO; preservare RNG/time del glitch. Preferire pochi variant bounded e fallback per stack non supportato.
3. Introdurre formati per ruolo (RGBA16F per scratch/lineare HDR, FP32 accumulator/oracle, UNORM8 solo SDR già output-mapped e senza perdita approvata). Verificare storage/sampled/transfer format features Vulkan e conversion/premul/matrix; evitare conversioni ad ogni pass. Non cambiare NV12/YUV finale o color metadata.
4. Pool per daemon con key extent/format/usage, budget bytes e eviction LRU di superfici non in-flight; completion per timeline semaphore/fence, double/ring buffering, reset su device lost, cleanup error/cancel RAII; bind descriptor in lifetime valido. Coordinare già esistente FrameTransient cleanup #70.
5. Aggiungere contatori allocation/reuse, pool bytes, dispatch e barrier per frame; versionare cache e pipeline, testare flag per formato e fusion separatamente.
## Accettazione
- Test sequenze invertite, tutte le permutazioni supportate, HDR >1, alpha, glitch seed, motion; confronto software/oracle e decoded MP4 (zero black/torn frames). Golden approvati; nessuna modifica editoriale.
- Bench identico 1/2/3 lane: almeno -30% pass/byte logici per stack compatibile e -20% P95 render_loop come target, VRAM bounded su 100–300 clip, niente validation errors/eviction cliff; pubblicare frame/s aggregati, non estrapolare dal solo NVENC.
- Rollback disabilitando fusion e/o FP16, pool bounded indipendente; conservare vecchi golden e chiavi cache.

## Tracciamento
https://github.com/Marcuss-ops/Chronon3d/issues/74
