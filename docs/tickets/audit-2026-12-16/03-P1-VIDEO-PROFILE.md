# Ripristinare misurazione profilo video

Stato: PARTIAL_LOCAL — feature profilo video, report failure e validator metriche verificati localmente il 2026-12-16; nightly/build video completo non eseguito
Priorità: P1
SHA auditato: `d7c4ff1489684e6c1edd604a74ffc26670612f97`
Fonte: https://github.com/Marcuss-ops/Chronon3d/actions/runs/49650086169

## Evidenza e impatto
Measure profile (video) fallisce configure failed: build/chronon/linux-profile-video/profile-configure.log. Core, extended e motion verdi. Causa finale nel log di configure non acquisito; possibile relazione con bootstrap ma non confermata.

## Remediation locale 2026-12-16
- [x] Causa: preset `linux-profile-video` (e `linux-profile-extended`) con `CHRONON3D_ENABLE_NATIVE_FFMPEG=ON` ma `VCPKG_MANIFEST_FEATURES=cli;blend2d;text;tests` senza `native-ffmpeg`, quindi header FFmpeg non installati in manifest mode.
- [x] `cmake/presets/profiling.json`: aggiunta feature `native-ffmpeg` a `linux-profile-video`; descrizione aggiornata.
- [x] `tools/measure_profile.sh`: emissione JSON/MD anche su configure failure (con `configure_status: failed`, `build_status: skipped`, `build_sec: null`, `binaries: {}` e `git_sha`), `git_sha` e `configure_status: ok` nel percorso di successo, Markdown con SHA; corretto messaggio profilo sconosciuto (`profile`).
- [x] Nuovo `tools/validate_profile_measurement.py`: valida profilo, timestamp UTC, SHA 40 hex (e confronto con `--sha`), metriche finite/non negative, `binaries` coerenti, `--require-build` esige configure/build ok e almeno un binario non vuoto; `tests/tools/test_validate_profile_measurement.py` 5 test PASS.
- [x] `.github/workflows/nightly.yml`: matrice video con `build_args: "--build --parallel 4"` e `require_build: true`; step validator con unit test; artifact upload `if: always()` includendo JSON/MD e `profile-configure.log`/`profile-build.log`.
- [x] Verifiche locali: YAML/JSON validi; fixture configure failure con `cmake` finto (`PATH=/tmp/velox-audit/fake-bin:$PATH bash tools/measure_profile.sh video --report-md ...`) -> rc 3, JSON/MD generati, validator OK senza `--require-build` e rc 1 con `--require-build`; profilo sconosciuto -> rc 2; `bash -n`, `py_compile`, `git diff --check` OK.
- [x] Limiti dichiarati: configure/build video completo in clone clean (con e senza cache) non eseguito in locale per evitare build pesanti/OOM; nightly GitHub Actions non eseguito; confronto envelope con baseline non eseguito.

## Definition of done
- [ ] Profilo video produce misure valide e nightly completo verde; log disponibile anche in caso di failure.
- [ ] Allegare SHA, comandi e log; aggiornare stato soltanto con evidenza.

## Rollback
Revert con nuovo commit in caso di regressione; non riscrivere main né disabilitare gate.
