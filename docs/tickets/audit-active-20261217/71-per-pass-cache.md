# [P1] Profilazione Release per-pass e cache bounded di testo/layer statici

**Baseline:** fe1685172. **Stato:** aperto; verifica runtime necessaria.
**Issue:** [#71](https://github.com/Marcuss-ops/Chronon3d/issues/71)

## Evidenza
PipelineGen `docs/tickets/risoluzione-20261216/04-P1-chronon-cache-per-pass-build-release.md` su c7c399c2d: cache per-pass non implementate, profilo Release non ancora eseguito. Il commit Chronon fe1685172 corregge leak/build type/pix_fmt, non introduce caching per-pass. I numeri pre-deploy Debug non sono baseline Release.
## Procedura
1. Build `linux-video-release` secondo preset del repo, verificare `doctor --json` build_type=Release, SHA e NVENC. Scegliere 3 plan reali (testo statico, stroke/ombra, maschera/effetti animati), stessa risoluzione/fps e warmup. Raccogliere `pass_breakdown_ms`, `text_prepare_per_frame_wall_us`, surface peak, frame p50/p95, encode e wall separati.
2. Classificare per-pass per costo sul frame; implementare solo nodi >5% su Release come criterio del ticket sorgente. Iniziare con text prepare/stroke o subtree statico misurato; non assumere DropShadow/Mask dominanti. Verificare eventuali cache già presenti e ownership in render graph/compiled program.
3. Cache bounded con chiave completa di contenuto/stile/font hash/transform/risoluzione/backend/working color space e intervallo temporale realmente statico; invalidare su input, timeline, animazione, mask/effect, device reset e revision. Gestire VRAM budget, fence e lifetime, LRU e metrics hit/miss/evict. Nessuna cache di frame animato sotto chiave statica.
4. Test C++ per invalidazione, resize, font/style, keyframe e frame dinamici; golden frame e sequenze su software/Vulkan dove supportato. Ottimizzazioni half-res o fusion shader solo con parity esplicita e policy qualità, non sostituzione implicita. Ripetere benchmark su 3 daemon e verificare memory budget con RenderingGen.
## DoD
Profilo before/after stesso plan Release, ≥15% mean frame time come obiettivo del ticket sorgente oppure motivare costo/beneficio reale, nessuna regressione visiva non approvata, memoria bounded e zero leak. CTest + build Release + evidence su batch reale. Se nessun pass supera soglia chiudere con misure senza introdurre cache inutile.
