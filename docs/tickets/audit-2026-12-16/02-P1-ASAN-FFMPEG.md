# Correggere header libavcodec nel build sanitizer

Stato: OPEN — remediation non implementata
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/actions/runs/49650086169

## Evidenza e impatto
ASan+UBSAN fallisce su apps/chronon3d_cli/commands/video/common/video_export_common.cpp tramite ffmpeg_pipe_encoder.hpp e include/chronon3d/media/video/packet_assembler.hpp:14, libavcodec/avcodec.h non trovato. TSan skipped e baseline status rosso.

## Procedura
1. Riprodurre cmake --preset linux-asan e cmake --build --preset linux-asan --target chronon3d_cli chronon3d_tests in ambiente pulito; ispezionare compile_commands e manifest vcpkg.
2. Verificare se profilo video richiede FFmpeg development headers e target importato; dichiarare dipendenza nella feature/preset appropriata e propagare include/link tramite target_link_libraries al target che include header pubblico. Se header non deve esporre FFmpeg, isolare implementazione senza cambiare ABI.
3. Non aggiungere include assoluti host-specifici; testare profile con video ON/OFF. Verificare che pacchetti e librerie corrispondano alla versione pin.
4. Eseguire build e ctest ASan/UBSan, poi TSan se previsto, conservare report e correggere veri sanitizer finding separatamente; baseline status deve riflettere esecuzioni effettive.

## Definition of done
- [ ] Build sanitizer, test e status verdi; header risolto tramite dipendenza dichiarata e nessun finding nascosto.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
