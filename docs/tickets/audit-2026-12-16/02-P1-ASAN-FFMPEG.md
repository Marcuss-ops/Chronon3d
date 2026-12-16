# Correggere header libavcodec nel build sanitizer

Stato: PARTIAL_LOCAL — preset ASAN con dipendenza FFmpeg dichiarata, configure e compile TU verificati localmente il 2026-12-16; build/ctest ASAN completi non eseguiti
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/actions/runs/49650086169

## Evidenza e impatto
ASan+UBSAN fallisce su apps/chronon3d_cli/commands/video/common/video_export_common.cpp tramite ffmpeg_pipe_encoder.hpp e include/chronon3d/media/video/packet_assembler.hpp:14, libavcodec/avcodec.h non trovato. TSan skipped e baseline status rosso.

## Remediation locale 2026-12-16
- [x] Ispezione: `video_export_common.cpp` include `ffmpeg_pipe_encoder.hpp` che include `packet_assembler.hpp` con `<libavcodec/avcodec.h>`/`<libavformat/avformat.h>`; il target `chronon3d_cli_video_export` e i testi CLI ereditano include/link da `chronon3d_ffmpeg_full`; il preset `linux-asan` non dichiarava `native-ffmpeg` né video/native FFmpeg.
- [x] `cmake/presets/development.json`: preset `linux-asan` con `CHRONON3D_ENABLE_VIDEO=ON`, `CHRONON3D_ENABLE_NATIVE_FFMPEG=ON` e `VCPKG_MANIFEST_FEATURES=cli;blend2d;text;tests;ipc;native-ffmpeg`; allineato anche `linux-asan-native` con `native-ffmpeg` (stessa causa). Nessun include host-specific; feature `native-ffmpeg` già presente in `vcpkg.json` e dipende da `ffmpeg`.
- [x] Configure locale: `cmake -S . --preset linux-asan -B /tmp/velox-audit/chronon-asan-config -DVCPKG_MANIFEST_MODE=OFF -DVCPKG_INSTALLED_DIR="$PWD/vcpkg_installed/linux-video-test"` -> rc 0 (7.2 s).
- [x] Compilazione mirata con preset ASAN (Ninja `-j 2`): `video_export_common.cpp.o` (`chronon3d_cli_video_export`), `source_node_native_image.cpp.o` (`chronon3d_graph_nodes`), `test_gpu_asset_cache_content_addressed.cpp.o` (`chronon3d_core_tests`) -> rc 0.
- [x] Limiti dichiarati: esecuzione con manifest vcpkg CI (install pulito) non riprodotta in locale; build completa `chronon3d_cli chronon3d_tests` e `ctest` ASan/UBSan non eseguiti per evitare OOM; TSan non eseguito; nessun finding sanitizer verificato.

## Definition of done
- [ ] Build sanitizer, test e status verdi; header risolto tramite dipendenza dichiarata e nessun finding nascosto.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
