# Certificare parità e regressione cache rounded image/avcC

Stato: PARTIAL_LOCAL — helper cache rounded + test invalidazione/avcC implementati il 2026-12-16; test binari, GPU e issue GitHub non eseguiti
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/commit/d7c4ff1489684e6c1edd604a74ffc26670612f97

## Evidenza e impatto
Commit auditato introduce cache content-addressed da source digest/crop/radius e riuso avcC muxed, lazy blur surface. Issue esistenti #67 (black frames Vulkan/NVENC) e #69 (Windows pixel parity); non sono nuove regressioni dimostrate.

## Remediation locale 2026-12-16
- [x] `include/chronon3d/runtime/gpu_asset_cache.hpp`: nuova funzione inline `make_rounded_image_cache_key` con identità byte-compatibile (digest 32B + x/y/width/height int32 + radius float bits, `PixelFormat::Rgba32Float`, dimensioni crop); `source_node_native_image.cpp` ora usa l'helper senza duplicare la struct.
- [x] `tests/runtime/test_gpu_asset_cache_content_addressed.cpp`: test stabilità chiave e invalidazione per digest/x/y/width/height/radius; test `GpuAssetCache` con hit su crop identico (stesso handle, 1 upload) e miss/upload a ogni variante (6 varianti, stats hit/miss coerenti). I test esistenti coprono lifecycle/eviction, 1000 chiavi/8 thread, dedup in-flight e clear barrier.
- [x] `tests/video/test_output_contract.cpp`: rafforzato avcC muxed: `mux_video.codec_config_sha256` non vuoto e uguale a `probe_video.codec_config_sha256` (invece di svuotarlo); i test esistenti coprono SPS/PPS diversi (`test_bitstream_target_contract.cpp`), keyframe/segment assembly e splice (`test_packet_assembler_contract.part03.cpp`).
- [x] Compilazione TU: `test_gpu_asset_cache_content_addressed.cpp.o` e `source_node_native_image.cpp.o` con preset ASAN -> rc 0.
- [x] Limiti dichiarati: test runtime `chronon3d_core_tests`/`chronon3d_cli_tests`/`chronon3d_video_tests` non linkati/eseguiti in questa sessione; `test_output_contract.cpp` è nativo-FFmpeg e non compilato in locale; misure cold/warm VRAM, blur half/full, golden RenderingGen, GPU/driver e issue #67/#69 non verificati né aggiornati (nessun accesso GitHub/push).

## Definition of done
- [ ] Parità visiva, cache e codec dimostrati su matrix supportata; issue chiuse solo con evidenza, nessun cambio a soglia senza review.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
